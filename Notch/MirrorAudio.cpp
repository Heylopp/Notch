// MirrorAudio.cpp -- see MirrorAudio.h. A ring buffer fed by the network thread and drained by a WASAPI shared-mode
// render thread (same recipe as the audio-only receiver, tuned for LOW delay so the sound stays close to the picture).
#include "MirrorAudio.h"
#include "Constants.h"

#include <windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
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
}

struct MirrorAudio::Impl {
    static constexpr size_t CAP_FRAMES = 48000 * 2;                       // 2 s of ring at the highest rate

    mutable std::mutex mu;
    std::vector<int16_t> ring = std::vector<int16_t>(CAP_FRAMES * 2, 0);
    size_t rd = 0, wr = 0, count = 0;
    bool primed = false;
    int rate = 44100;                                                     // rate of what is in the ring
    std::atomic<int> deviceRate{ 0 };                                     // rate the open device was set up for
    std::atomic<double> lastPush{ -100.0 };
    std::atomic<float> gain{ (float)MIRROR_AUDIO_DEFAULT_GAIN };
    std::atomic<bool> muted{ false };
    std::atomic<bool> running{ false };
    std::thread th;

    size_t primeFrames() const { return (size_t)rate * MIRROR_AUDIO_PRIME_MS / 1000; }
    size_t maxFrames() const { return (size_t)rate * MIRROR_AUDIO_MAX_MS / 1000; }
    bool wantOpen() const { return steadySec() - lastPush.load() < 3.0; }

    void push(const int16_t* pcm, int frames, int sr) {
        if (!pcm || frames <= 0) return;
        std::lock_guard<std::mutex> lk(mu);
        if (sr != rate && sr > 0) { rd = wr = 0; count = 0; primed = false; rate = sr; }   // the phone changed format: start over
        // The phone's clock and the PC's sound card never agree exactly; if the backlog grows past the limit,
        // drop the oldest down to the normal cushion instead of letting the delay creep up.
        if (count + (size_t)frames > maxFrames()) {
            const size_t keep = primeFrames() + primeFrames() / 2;
            const size_t drop = count > keep ? count - keep : count;
            rd = (rd + drop) % CAP_FRAMES; count -= drop;
        }
        for (int i = 0; i < frames; ++i) {
            ring[wr * 2] = pcm[i * 2]; ring[wr * 2 + 1] = pcm[i * 2 + 1];
            wr = (wr + 1) % CAP_FRAMES;
        }
        count += (size_t)frames;
        lastPush = steadySec();
    }
    void clear() { std::lock_guard<std::mutex> lk(mu); rd = wr = 0; count = 0; primed = false; }

    void run() {
        const HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        while (running) {
            if (!wantOpen()) { Sleep(30); continue; }
            ComPtr<IAudioClient> client; ComPtr<IAudioRenderClient> render; UINT32 bufFrames = 0;
            int r; { std::lock_guard<std::mutex> lk(mu); r = rate; }
            if (!open(r, client, render, bufFrames)) { Sleep(500); continue; }
            deviceRate = r;
            client->Start();
            while (running && wantOpen()) {
                { std::lock_guard<std::mutex> lk(mu); if (rate != r) break; }     // format changed: reopen
                UINT32 pad = 0;
                if (FAILED(client->GetCurrentPadding(&pad))) break;               // device went away: reopen
                const UINT32 room = bufFrames > pad ? bufFrames - pad : 0;
                if (room > 0) {
                    BYTE* data = nullptr;
                    if (FAILED(render->GetBuffer(room, &data))) break;
                    fill((int16_t*)data, room);
                    render->ReleaseBuffer(room, 0);
                }
                Sleep(4);
            }
            client->Stop();
        }
        if (SUCCEEDED(co)) CoUninitialize();
    }

    bool open(int sr, ComPtr<IAudioClient>& client, ComPtr<IAudioRenderClient>& render, UINT32& bufFrames) {
        ComPtr<IMMDeviceEnumerator> en;
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en)))) return false;
        ComPtr<IMMDevice> dev;
        if (FAILED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev))) return false;
        if (FAILED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)&client))) return false;
        WAVEFORMATEX fmt{};
        fmt.wFormatTag = WAVE_FORMAT_PCM; fmt.nChannels = 2; fmt.nSamplesPerSec = (DWORD)sr; fmt.wBitsPerSample = 16;
        fmt.nBlockAlign = 4; fmt.nAvgBytesPerSec = (DWORD)sr * 4;
        // shared mode + automatic conversion: Windows resamples to whatever the device runs at. 100 ms buffer = low delay.
        if (FAILED(client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                      AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                                      1000000 /*100 ms*/, 0, &fmt, nullptr))) return false;
        if (FAILED(client->GetBufferSize(&bufFrames))) return false;
        if (FAILED(client->GetService(IID_PPV_ARGS(&render)))) return false;
        return true;
    }

    void fill(int16_t* out, UINT32 frames) {
        std::lock_guard<std::mutex> lk(mu);
        if (!primed && count >= primeFrames()) primed = true;                     // a small cushion so network jitter does not stutter
        const int32_t g = muted.load() ? 0 : (int32_t)(std::clamp(gain.load(), 0.0f, 1.0f) * 32768.0f);
        UINT32 i = 0;
        if (primed) {
            for (; i < frames && count > 0; ++i) {
                out[i * 2]     = (int16_t)(((int32_t)ring[rd * 2] * g) >> 15);
                out[i * 2 + 1] = (int16_t)(((int32_t)ring[rd * 2 + 1] * g) >> 15);
                rd = (rd + 1) % CAP_FRAMES; --count;
            }
            if (count == 0) primed = false;                                       // ran dry: rebuffer
        }
        if (i < frames) std::memset(out + i * 2, 0, (size_t)(frames - i) * 4);
    }
};

MirrorAudio::MirrorAudio() : p_(new Impl) {}
MirrorAudio::~MirrorAudio() { stop(); }

void MirrorAudio::start() {
    if (p_->running.exchange(true)) return;
    p_->th = std::thread([this] { p_->run(); });
}
void MirrorAudio::stop() {
    if (!p_->running.exchange(false)) return;
    if (p_->th.joinable()) p_->th.join();
}
void MirrorAudio::push(const int16_t* pcm, int frames, int sampleRate) { p_->push(pcm, frames, sampleRate); }
void MirrorAudio::flush() { p_->clear(); }
void MirrorAudio::setMuted(bool m) { p_->muted = m; }
void MirrorAudio::setVolumeDb(double db) {
    p_->gain = db <= -100.0 ? 0.0f : (float)std::min(1.0, std::pow(10.0, db / 20.0));
}
