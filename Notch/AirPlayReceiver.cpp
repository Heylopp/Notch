// AirPlayReceiver.cpp -- Windows side of the AirPlay receiver: WASAPI output, WIC cover-art decode, now-playing
// state, and the glue between RaopServer (protocol), MdnsResponder (discovery) and the Overlay.
#include "NetCompat.h"          // winsock first, before anything pulls in windows.h
#include "AirPlayReceiver.h"
#include "AirPlayGlyph.h"
#include "RaopServer.h"
#include "Mdns.h"

#include <audioclient.h>
#include <endpointvolume.h>
#include <mmdeviceapi.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <atomic>
#include <chrono>
#include <cmath>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

#ifndef AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY
#define AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY 0x08000000
#endif
#ifndef AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM
#define AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM 0x80000000
#endif

using Microsoft::WRL::ComPtr;

namespace {
double steadySec() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}
std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w((size_t)std::max(n, 0), L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
    return w;
}

// ============================================================================================================
// Audio output: a ring buffer fed by the network thread, drained by a WASAPI shared-mode render thread.
// The device is only held open while audio is actually arriving.
class WasapiSink {
public:
    ~WasapiSink() { stop(); }
    void start() {
        if (running_) return;
        running_ = true;
        th_ = std::thread([this] { run(); });
    }
    void stop() {
        if (!running_.exchange(false)) return;
        if (th_.joinable()) th_.join();
    }
    void push(const int16_t* pcm, int frames) {
        std::lock_guard<std::mutex> lk(mu_);
        const size_t cap = CAP_FRAMES;
        if (count_ + (size_t)frames > cap) {                       // way ahead of the speakers: drop the oldest down to ~1 s
            const size_t keep = RATE;
            const size_t drop = count_ > keep ? count_ - keep : count_;
            rd_ = (rd_ + drop) % cap; count_ -= drop;
        }
        for (int i = 0; i < frames; ++i) {
            ring_[wr_ * 2] = pcm[i * 2]; ring_[wr_ * 2 + 1] = pcm[i * 2 + 1];
            wr_ = (wr_ + 1) % cap;
        }
        count_ += (size_t)frames;
        lastPush_ = steadySec();
    }
    void clear() { std::lock_guard<std::mutex> lk(mu_); rd_ = wr_ = 0; count_ = 0; primed_ = false; }
    void setGain(float g) { gain_ = g; }
    void setHold(bool h) { hold_ = h; }           // true = output silence (used until the phone's first volume arrives)
    double bufferedSeconds() const {
        std::lock_guard<std::mutex> lk(mu_);
        return (double)count_ / RATE + deviceLatencySec_;
    }

private:
    static constexpr size_t RATE = 44100, CAP_FRAMES = RATE * 4, PRIME_FRAMES = RATE * 35 / 100;

    bool wantOpen() const { return steadySec() - lastPush_.load() < 3.0; }

    void run() {
        const HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        while (running_) {
            if (!wantOpen()) { Sleep(30); continue; }
            ComPtr<IAudioClient> client; ComPtr<IAudioRenderClient> render; UINT32 bufFrames = 0;
            if (!open(client, render, bufFrames)) { Sleep(500); continue; }
            client->Start();
            while (running_ && wantOpen()) {
                UINT32 pad = 0;
                if (FAILED(client->GetCurrentPadding(&pad))) break;      // device went away (unplugged / default changed): reopen
                const UINT32 room = bufFrames > pad ? bufFrames - pad : 0;
                if (room > 0) {
                    BYTE* data = nullptr;
                    if (FAILED(render->GetBuffer(room, &data))) break;
                    fill((int16_t*)data, room);
                    render->ReleaseBuffer(room, 0);
                }
                Sleep(6);
            }
            client->Stop();
            { std::lock_guard<std::mutex> lk(mu_); deviceLatencySec_ = 0.0; }
        }
        if (SUCCEEDED(co)) CoUninitialize();
    }

    bool open(ComPtr<IAudioClient>& client, ComPtr<IAudioRenderClient>& render, UINT32& bufFrames) {
        ComPtr<IMMDeviceEnumerator> en;
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en)))) return false;
        ComPtr<IMMDevice> dev;
        if (FAILED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev))) return false;
        if (FAILED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)&client))) return false;
        WAVEFORMATEX fmt{};
        fmt.wFormatTag = WAVE_FORMAT_PCM; fmt.nChannels = 2; fmt.nSamplesPerSec = (DWORD)RATE; fmt.wBitsPerSample = 16;
        fmt.nBlockAlign = 4; fmt.nAvgBytesPerSec = (DWORD)RATE * 4;
        // shared mode + automatic conversion: Windows resamples 44.1k/16-bit to whatever the device runs at
        if (FAILED(client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                      AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                                      2000000 /*200 ms*/, 0, &fmt, nullptr))) return false;
        if (FAILED(client->GetBufferSize(&bufFrames))) return false;
        if (FAILED(client->GetService(IID_PPV_ARGS(&render)))) return false;
        { std::lock_guard<std::mutex> lk(mu_); deviceLatencySec_ = (double)bufFrames / RATE * 0.5; }
        return true;
    }

    void fill(int16_t* out, UINT32 frames) {
        std::lock_guard<std::mutex> lk(mu_);
        if (!primed_ && count_ >= PRIME_FRAMES) primed_ = true;       // let a little audio build up so jitter doesn't stutter
        const int32_t g = hold_.load() ? 0 : (int32_t)(std::clamp(gain_.load(), 0.0f, 1.0f) * 32768.0f);
        UINT32 i = 0;
        if (primed_) {
            for (; i < frames && count_ > 0; ++i) {
                out[i * 2]     = (int16_t)(((int32_t)ring_[rd_ * 2] * g) >> 15);
                out[i * 2 + 1] = (int16_t)(((int32_t)ring_[rd_ * 2 + 1] * g) >> 15);
                rd_ = (rd_ + 1) % CAP_FRAMES; --count_;
            }
            if (count_ == 0) primed_ = false;                         // ran dry: rebuffer
        }
        if (i < frames) std::memset(out + i * 2, 0, (size_t)(frames - i) * 4);
    }

    mutable std::mutex mu_;
    std::vector<int16_t> ring_ = std::vector<int16_t>(CAP_FRAMES * 2, 0);
    size_t rd_ = 0, wr_ = 0, count_ = 0;
    bool primed_ = false;
    double deviceLatencySec_ = 0.0;
    std::atomic<double> lastPush_{-100.0};
    std::atomic<float> gain_{1.0f};
    std::atomic<bool> hold_{false};
    std::atomic<bool> running_{false};
    std::thread th_;
};

// ============================================================================================================
// While a phone is connected the PC's master volume is pinned to 100% so the phone's own volume control is the
// only volume that matters (the phone's level is applied to the stream in WasapiSink::fill). The previous
// level / mute state is put back when the phone leaves. If the user moves the PC volume by hand in the
// meantime, that choice is respected and nothing is restored over it.
class SystemVolumePin {
public:
    void pin() {
        std::lock_guard<std::mutex> lk(mu_);
        if (pinned_) return;
        ComScope com; ComPtr<IAudioEndpointVolume> ev; if (!endpoint(ev)) return;
        float cur = 1.0f; BOOL muted = FALSE;
        if (FAILED(ev->GetMasterVolumeLevelScalar(&cur))) return;
        ev->GetMute(&muted);
        prevVol_ = cur; prevMute_ = muted != FALSE;
        ev->SetMute(FALSE, nullptr);
        ev->SetMasterVolumeLevelScalar(1.0f, nullptr);
        pinned_ = true;
    }
    void restore() {
        std::lock_guard<std::mutex> lk(mu_);
        if (!pinned_) return;
        pinned_ = false;
        ComScope com; ComPtr<IAudioEndpointVolume> ev; if (!endpoint(ev)) return;
        float cur = 1.0f;
        if (SUCCEEDED(ev->GetMasterVolumeLevelScalar(&cur)) && cur < 0.99f) return;   // user changed it themselves: leave it
        ev->SetMasterVolumeLevelScalar(prevVol_, nullptr);
        ev->SetMute(prevMute_ ? TRUE : FALSE, nullptr);
    }
private:
    struct ComScope {                                   // COM must stay initialised while the endpoint is in use
        HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        ~ComScope() { if (SUCCEEDED(hr)) CoUninitialize(); }
    };
    static bool endpoint(ComPtr<IAudioEndpointVolume>& out) {
        ComPtr<IMMDeviceEnumerator> en; ComPtr<IMMDevice> dev;
        return SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en)))
            && SUCCEEDED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev))
            && SUCCEEDED(dev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, (void**)out.GetAddressOf()));
    }
    std::mutex mu_;
    bool pinned_ = false, prevMute_ = false;
    float prevVol_ = 1.0f;
};

// ============================================================================================================
// Cover art: JPEG/PNG bytes -> self-contained WIC bitmap (+ an accent colour for the visualizer).
struct Art { ComPtr<IWICBitmapSource> bmp; RGB accent{210, 210, 215}; };

RGB accentFrom(const std::vector<uint8_t>& bgra, int w, int h) {
    RGB fallback{210, 210, 215};
    long sr = 0, sg = 0, sb = 0, n = 0;
    const int step = std::max(1, std::min(w, h) / 24);
    for (int y = 0; y < h; y += step) for (int x = 0; x < w; x += step) {
        const uint8_t* p = &bgra[((size_t)y * w + x) * 4];
        sb += p[0]; sg += p[1]; sr += p[2]; ++n;
    }
    if (!n) return fallback;
    float r = sr / (float)n / 255.0f, g = sg / (float)n / 255.0f, b = sb / (float)n / 255.0f;
    float mx = std::max({r, g, b}), mn = std::min({r, g, b});
    float v = mx, s = mx <= 0 ? 0 : (mx - mn) / mx;
    s = std::min(1.0f, s * 1.4f + 0.25f);                              // same punchy-but-readable push MediaMonitor uses
    v = std::min(1.0f, v * 0.7f + 0.35f);
    float hh = 0;
    if (mx != mn) {
        if (mx == r) hh = std::fmod((g - b) / (mx - mn), 6.0f);
        else if (mx == g) hh = (b - r) / (mx - mn) + 2.0f;
        else hh = (r - g) / (mx - mn) + 4.0f;
        hh *= 60.0f; if (hh < 0) hh += 360.0f;
    }
    float c = v * s, x = c * (1 - std::fabs(std::fmod(hh / 60.0f, 2.0f) - 1)), m = v - c, rr, gg, bb;
    if (hh < 60) { rr = c; gg = x; bb = 0; } else if (hh < 120) { rr = x; gg = c; bb = 0; }
    else if (hh < 180) { rr = 0; gg = c; bb = x; } else if (hh < 240) { rr = 0; gg = x; bb = c; }
    else if (hh < 300) { rr = x; gg = 0; bb = c; } else { rr = c; gg = 0; bb = x; }
    return { (uint8_t)((rr + m) * 255), (uint8_t)((gg + m) * 255), (uint8_t)((bb + m) * 255) };
}

bool decodeArt(const uint8_t* data, size_t n, Art& out) {
    const HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool ok = false;
    {
        ComPtr<IWICImagingFactory> wic;
        if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) {
            ComPtr<IWICStream> stream; ComPtr<IWICBitmapDecoder> dec; ComPtr<IWICBitmapFrameDecode> frame;
            if (SUCCEEDED(wic->CreateStream(&stream)) && SUCCEEDED(stream->InitializeFromMemory((BYTE*)data, (DWORD)n)) &&
                SUCCEEDED(wic->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &dec)) &&
                SUCCEEDED(dec->GetFrame(0, &frame))) {
                UINT w = 0, h = 0; frame->GetSize(&w, &h);
                ComPtr<IWICBitmapSource> src = frame;
                if (w > 640 || h > 640) {                              // cover art can be 3000 px: the card shows ~100
                    const double k = 640.0 / std::max(w, h);
                    ComPtr<IWICBitmapScaler> sc;
                    if (SUCCEEDED(wic->CreateBitmapScaler(&sc)) &&
                        SUCCEEDED(sc->Initialize(frame.Get(), (UINT)std::max(1.0, w * k), (UINT)std::max(1.0, h * k), WICBitmapInterpolationModeFant)))
                        src = sc;
                }
                ComPtr<IWICFormatConverter> conv;
                if (SUCCEEDED(wic->CreateFormatConverter(&conv)) &&
                    SUCCEEDED(conv->Initialize(src.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom))) {
                    conv->GetSize(&w, &h);
                    std::vector<uint8_t> px((size_t)w * h * 4);
                    ComPtr<IWICBitmap> bm;
                    if (w > 0 && h > 0 && SUCCEEDED(conv->CopyPixels(nullptr, w * 4, (UINT)px.size(), px.data())) &&
                        SUCCEEDED(wic->CreateBitmapFromMemory(w, h, GUID_WICPixelFormat32bppPBGRA, w * 4, (UINT)px.size(), px.data(), &bm))) {
                        out.bmp = bm; out.accent = accentFrom(px, (int)w, (int)h); ok = true;   // CreateBitmapFromMemory copies the pixels
                    }
                }
            }
        }
    }
    if (SUCCEEDED(co)) CoUninitialize();
    return ok;
}

// Reverse-resolve the phone's address to a friendly name ("Johns-iPhone.local" -> "Johns iPhone"), best effort.
std::wstring friendlyName(const std::string& ip) {
    sockaddr_in a{}; a.sin_family = AF_INET; inet_pton(AF_INET, ip.c_str(), &a.sin_addr);
    char host[NI_MAXHOST] = {};
    if (getnameinfo((sockaddr*)&a, sizeof(a), host, sizeof(host), nullptr, 0, NI_NAMEREQD) != 0) return L"iPhone";
    std::string h = host;
    const size_t dot = h.find('.'); if (dot != std::string::npos) h.resize(dot);
    for (auto& c : h) if (c == '-' || c == '_') c = ' ';
    if (h.empty() || (std::isdigit((unsigned char)h[0]) && h.find_first_not_of("0123456789 ") == std::string::npos)) return L"iPhone";
    return widen(h);
}
} // namespace

// ================================================================================================================
struct AirPlayReceiver::Impl {
    RaopServer raop;
    MdnsResponder mdns;
    WasapiSink sink;
    SystemVolumePin sysVol;
    std::atomic<bool> holding{false};         // silent until the phone's first volume arrives (never blast at 100%)
    std::atomic<double> holdSince{0.0};
    std::shared_ptr<const ImageData> glyphImg;

    mutable std::mutex mu;
    bool active = false, paused = false, announced = false;
    double lastPcmAt = 0.0;
    std::wstring title, artist, album, device = L"iPhone";
    double position = 0.0, duration = 0.0, positionTs = 0.0;
    Art art;
    std::deque<AirPlayEvent> events;
    double connectedDueAt = 0.0;          // emit "Connected" once the phone's name resolved or this time passes
    bool connectedPending = false;
    std::shared_ptr<std::pair<std::mutex, std::wstring>> nameBox;   // filled by the lookup thread
    std::wstring nameSeen;

    double currentPos() const {                                      // caller holds mu
        return position + ((active && !paused) ? (steadySec() - positionTs) : 0.0);
    }
    void releaseHold() {                                             // phone's volume known: un-mute, pin PC volume to 100%
        if (!holding.exchange(false)) return;
        sysVol.pin();
        sink.setHold(false);
    }
    static float dbToGain(double db) {
        if (db <= -100.0) return 0.0f;
        return (float)std::min(1.0, std::pow(10.0, db / 20.0));
    }
};

AirPlayReceiver::AirPlayReceiver() : p_(new Impl) {}
AirPlayReceiver::~AirPlayReceiver() { stop(); }

std::shared_ptr<const ImageData> AirPlayReceiver::glyph() {
    static std::shared_ptr<const ImageData> g = std::make_shared<const ImageData>(makeAirPlayGlyph(128));
    return g;
}

bool AirPlayReceiver::start(const std::wstring& name) {
    Impl* d = p_.get();
    // stable per-PC device id: locally administered "MAC" derived from the computer name
    wchar_t cn[MAX_COMPUTERNAME_LENGTH + 1] = L"NOTCH"; DWORD cl = (DWORD)(sizeof(cn) / sizeof(cn[0]));
    GetComputerNameW(cn, &cl);
    uint64_t hsh = 1469598103934665603ULL;
    for (DWORD i = 0; i < cl; ++i) { hsh ^= (uint64_t)cn[i]; hsh *= 1099511628211ULL; }
    uint8_t id[6]; for (int i = 0; i < 6; ++i) id[i] = (uint8_t)(hsh >> (8 * i));
    id[0] = (uint8_t)((id[0] | 0x02) & 0xFE);

    RaopHandler h;
    h.onSessionStart = [d] {
        d->sink.clear();
        d->sink.setGain(0.3f); d->sink.setHold(true);       // silent until the phone tells us its volume (or ~1.5 s passes)
        d->holdSince = steadySec(); d->holding = true;
        std::lock_guard<std::mutex> lk(d->mu);
        d->active = true; d->paused = false; d->announced = false;
        d->title.clear(); d->artist.clear(); d->album.clear(); d->art = Art{};
        d->position = 0; d->duration = 0; d->positionTs = steadySec(); d->lastPcmAt = 0.0;
        d->connectedPending = true; d->connectedDueAt = steadySec();   // announce at once: the handoff animation must not wait for the name lookup
    };
    h.onSessionEnd = [d] {
        d->sink.clear();
        d->holding = false; d->sink.setHold(false);
        d->sysVol.restore();                                // give the PC its own volume back
        std::lock_guard<std::mutex> lk(d->mu);
        if (!d->active) return;
        d->active = false; d->paused = false;
        if (d->announced || d->connectedPending) {
            AirPlayEvent e; e.type = AirPlayEvent::Disconnected; e.device = d->nameBox ? d->nameSeen : d->device;
            d->events.push_back(e);
        }
        d->connectedPending = false; d->announced = false;
    };
    h.onFlush = [d] {                                       // pause / seek / skip: the phone stops sending
        d->sink.clear();
        std::lock_guard<std::mutex> lk(d->mu);
        d->position = d->currentPos(); d->positionTs = steadySec();
        d->paused = true;
    };
    h.onPcm = [d](const int16_t* pcm, int frames) {
        if (d->holding && steadySec() - d->holdSince > 1.5) d->releaseHold();   // sender never sent a volume: carry on at the safe default
        d->sink.push(pcm, frames);
        std::lock_guard<std::mutex> lk(d->mu);
        if (d->paused) { d->paused = false; d->positionTs = steadySec(); }
        d->lastPcmAt = steadySec();
    };
    h.onMetadata = [d](const std::string& t, const std::string& a, const std::string& al) {
        std::lock_guard<std::mutex> lk(d->mu);
        const std::wstring wt = widen(t), wa = widen(a);
        const bool changed = wt != d->title || wa != d->artist;
        d->title = wt; d->artist = wa; d->album = widen(al);
        if (changed && !wt.empty()) {
            d->art = Art{}; d->position = 0; d->duration = 0; d->positionTs = steadySec();
            AirPlayEvent e; e.type = AirPlayEvent::TrackChanged; e.device = d->device; e.title = wt; e.artist = wa;
            d->events.push_back(e);
        }
    };
    h.onArtwork = [d](const uint8_t* data, size_t n) {
        Art a;
        if (!decodeArt(data, n, a)) return;
        std::lock_guard<std::mutex> lk(d->mu);
        d->art = std::move(a);
    };
    h.onProgress = [d](double pos, double dur, double) {
        std::lock_guard<std::mutex> lk(d->mu);
        d->position = std::max(0.0, pos - d->sink.bufferedSeconds());   // the phone is ahead of what you hear by what's buffered
        d->duration = dur; d->positionTs = steadySec();
    };
    h.onVolume = [d](double db) { d->sink.setGain(Impl::dbToGain(db)); d->releaseHold(); };
    h.onPeer = [d](const std::string& ip) {
        auto box = std::make_shared<std::pair<std::mutex, std::wstring>>();
        { std::lock_guard<std::mutex> lk(d->mu); d->nameBox = box; d->nameSeen = L"iPhone"; d->device = L"iPhone"; }
        std::thread([d, box, ip] {                          // reverse DNS can take seconds; never on the network thread
            std::wstring n = friendlyName(ip);
            std::lock_guard<std::mutex> lk(box->first); box->second = n;
        }).detach();
    };

    d->sink.start();
    if (!d->raop.start(id, 5000, std::move(h))) { d->sink.stop(); return false; }

    char idHex[16]; std::snprintf(idHex, sizeof(idHex), "%02X%02X%02X%02X%02X%02X", id[0], id[1], id[2], id[3], id[4], id[5]);
    int len = WideCharToMultiByte(CP_UTF8, 0, name.c_str(), (int)name.size(), nullptr, 0, nullptr, nullptr);
    std::string nm((size_t)std::max(len, 0), '\0');
    if (len > 0) WideCharToMultiByte(CP_UTF8, 0, name.c_str(), (int)name.size(), &nm[0], len, nullptr, nullptr);
    MdnsResponder::Service s;
    s.instance = std::string(idHex) + "@" + nm;
    s.host = "Notch-AirPlay";
    s.port = (uint16_t)d->raop.port();
    s.txt = { "txtvers=1", "ch=2", "cn=0,1", "da=true", "et=0,1", "md=0,1,2", "pw=false", "sv=false", "sr=44100",
              "ss=16", "tp=UDP", "vn=65537", "vs=105.1", "am=Notch1,1", "sf=0x4" };
    d->mdns.start(s);
    return true;
}

void AirPlayReceiver::stop() {
    if (!p_) return;
    p_->mdns.stop();          // sends the "goodbye" so the phone drops us from its list at once
    p_->raop.stop();
    p_->sink.stop();
    p_->sysVol.restore();     // app closing mid-session: don't leave the PC stuck at 100%
}

bool AirPlayReceiver::active() const {
    std::lock_guard<std::mutex> lk(p_->mu);
    return p_->active;
}

NowPlayingSnapshot AirPlayReceiver::snapshot() const {
    Impl* d = p_.get();
    std::lock_guard<std::mutex> lk(d->mu);
    NowPlayingSnapshot s;
    const double now = steadySec();
    s.playing = d->active && !d->paused && d->lastPcmAt > 0.0 && now - d->lastPcmAt < 3.0;
    s.title = d->title.empty() && d->active ? L"AirPlay" : d->title;
    s.artist = d->artist;
    s.appId = L"AirPlay";
    s.duration = d->duration;
    s.position = d->position; s.position_ts = d->positionTs;
    s.thumb = d->art.bmp;
    s.color = d->art.bmp ? d->art.accent : RGB{10, 132, 255};
    return s;
}

bool AirPlayReceiver::pop(AirPlayEvent& out) {
    Impl* d = p_.get();
    std::lock_guard<std::mutex> lk(d->mu);
    if (d->connectedPending) {                              // name resolved (or we waited long enough)? announce the connection
        std::wstring n = d->device;
        bool ready = steadySec() >= d->connectedDueAt;
        if (d->nameBox) {
            std::lock_guard<std::mutex> nk(d->nameBox->first);
            if (!d->nameBox->second.empty()) { n = d->nameBox->second; ready = true; }
        }
        if (ready && d->active) {
            d->connectedPending = false; d->announced = true; d->device = d->nameSeen = n;
            AirPlayEvent e; e.type = AirPlayEvent::Connected; e.device = n;
            d->events.push_front(e);
        } else if (!d->active) d->connectedPending = false;
        else return false;                                  // hold every event until "Connected" has gone out first
    }
    if (d->events.empty()) return false;
    out = std::move(d->events.front()); d->events.pop_front();
    return true;
}
