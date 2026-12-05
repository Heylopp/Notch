// MediaMonitor.cpp -- MSVC + Windows SDK C++/WinRT only. See the note at
// the top of MediaMonitor.h. Excluded from the mingw sanity-compile target.
#include "MediaMonitor.h"

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Media.Control.h>
#include <winrt/Windows.Storage.Streams.h>
#include <wincodec.h>
#include <shcore.h> // CreateStreamOverRandomAccessStream
#include <algorithm>
#include <chrono>
#include <cstdio>

using namespace winrt;
using namespace winrt::Windows::Media::Control;
using namespace winrt::Windows::Storage::Streams;

namespace {
double nowSec() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

void debugLog(const std::wstring& msg) {
    // TEMPORARY: writes to a plain text log so we can see what the WinRT
    // SMTC calls are actually returning. Remove this whole function (and
    // its call sites below) once real media detection is confirmed working.
    // Off by default: it appended to a file forever (hundreds of MB) while the notch was just sitting there.
    // Define NOTCH_DEBUG_LOGS to bring it back.
#ifdef NOTCH_DEBUG_LOGS
    FILE* f = nullptr;
    _wfopen_s(&f, L"media_debug.log", L"a");
    if (f) {
        fwprintf(f, L"[%.2f] %s\n", nowSec(), msg.c_str());
        fclose(f);
    }
#else
    (void)msg;
#endif
}

// Very small dominant-color extractor: downsamples the thumbnail via WIC
// and averages pixels, then pushes saturation/value into a punchy-but-
// readable range -- mirrors the Python build's PIL-based approach closely
// enough for a bar-tint accent color (this isn't meant to be exact).
RGB extractAccentColor(IWICBitmapSource* bmp) {
    RGB fallback{210, 210, 215};
    if (!bmp) return fallback;
    Microsoft::WRL::ComPtr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))))
        return fallback;
    Microsoft::WRL::ComPtr<IWICBitmapScaler> scaler;
    if (FAILED(wic->CreateBitmapScaler(&scaler))) return fallback;
    if (FAILED(scaler->Initialize(bmp, 16, 16, WICBitmapInterpolationModeFant))) return fallback;
    Microsoft::WRL::ComPtr<IWICFormatConverter> conv;
    wic->CreateFormatConverter(&conv);
    conv->Initialize(scaler.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom);
    WICRect rc{0, 0, 16, 16};
    BYTE buf[16 * 16 * 4];
    if (FAILED(conv->CopyPixels(&rc, 16 * 4, sizeof(buf), buf))) return fallback;

    long sr = 0, sg = 0, sb = 0, n = 0;
    for (int i = 0; i < 16 * 16; ++i) {
        sr += buf[i * 4 + 0]; sg += buf[i * 4 + 1]; sb += buf[i * 4 + 2]; ++n;
    }
    if (!n) return fallback;
    float r = sr / (float)n / 255.0f, g = sg / (float)n / 255.0f, b = sb / (float)n / 255.0f;
    float mx = (std::max)({r, g, b}), mn = (std::min)({r, g, b});
    float v = mx, s = mx <= 0 ? 0 : (mx - mn) / mx;
    // push into a punchier, still-readable range
    s = (std::min)(1.0f, s * 1.4f + 0.25f);
    v = (std::min)(1.0f, v * 0.7f + 0.35f);
    float h = 0;
    if (mx != mn) {
        if (mx == r) h = fmodf((g - b) / (mx - mn), 6.0f);
        else if (mx == g) h = (b - r) / (mx - mn) + 2.0f;
        else h = (r - g) / (mx - mn) + 4.0f;
        h *= 60.0f; if (h < 0) h += 360.0f;
    }
    float c = v * s, x = c * (1 - fabsf(fmodf(h / 60.0f, 2.0f) - 1)), m = v - c;
    float rr, gg, bb;
    if (h < 60) { rr = c; gg = x; bb = 0; }
    else if (h < 120) { rr = x; gg = c; bb = 0; }
    else if (h < 180) { rr = 0; gg = c; bb = x; }
    else if (h < 240) { rr = 0; gg = x; bb = c; }
    else if (h < 300) { rr = x; gg = 0; bb = c; }
    else { rr = c; gg = 0; bb = x; }
    return { (uint8_t)((rr + m) * 255), (uint8_t)((gg + m) * 255), (uint8_t)((bb + m) * 255) };
}
}

bool MediaMonitor::start() {
    running_ = true;
    thread_ = std::thread([this] { threadMain(); });
    return true;
}

void MediaMonitor::stop() {
    running_ = false;
    if (thread_.joinable()) thread_.join();
}

NowPlayingSnapshot MediaMonitor::snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return snap_;
}

void MediaMonitor::togglePlayPause() { pendingAction_ = 1; }
void MediaMonitor::skipNext() { pendingAction_ = 2; }
void MediaMonitor::skipPrevious() { pendingAction_ = 3; }
void MediaMonitor::seek(double seconds) { pendingSeek_ = seconds; }

void MediaMonitor::threadMain() {
    // MTA, not STA: this thread has no Windows message pump (no GetMessage
    // loop), and some WinRT async completions (thumbRef.OpenReadAsync in
    // particular) require the STA's message queue to be serviced to
    // complete. Without a pump, .get() on those calls deadlocks forever --
    // confirmed by media_debug.log never logging past the first poll cycle
    // and never hitting the catch block's "thumbnail decode failed" log.
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    debugLog(L"threadMain started");

    // Cache of the last decoded thumbnail, keyed by title+artist. Re-decoding
    // WIC art + re-running the accent-color extraction on *every* 1.5s poll
    // -- even when the track hasn't changed -- was needlessly lengthening
    // every single loop iteration, which stacked with the sleep below to
    // make button presses feel slow. Persists across iterations since this
    // is function scope outside the while loop, not re-entered.
    std::wstring lastArtKey;
    Microsoft::WRL::ComPtr<IWICFormatConverter> cachedThumb;
    RGB cachedColor{210, 210, 215};
    bool haveCachedArt = false;

    while (running_) {
        bool actionJustHandled = false;
        try {
            auto manager = GlobalSystemMediaTransportControlsSessionManager::RequestAsync().get();

            // List every session the system currently knows about, not just
            // "the current one" -- GetCurrentSession() picks whichever app
            // Windows considers most-recently-active, which is NOT
            // necessarily whichever app is actually playing audio right
            // now. If Spotify is playing but some other app (browser tab,
            // Media Player, a call app) was touched more recently, that
            // other (possibly paused) app can "win" and we'd wrongly report
            // nothing playing.
            auto allSessions = manager.GetSessions();
            std::wstring sessionList = L"all sessions (" + std::to_wstring(allSessions.Size()) + L"): ";
            for (auto const& sess : allSessions) {
                auto info = sess.GetPlaybackInfo();
                bool playing = info.PlaybackStatus() == GlobalSystemMediaTransportControlsSessionPlaybackStatus::Playing;
                sessionList += std::wstring(sess.SourceAppUserModelId()) + L"(playing=" + std::to_wstring(playing) + L") ";
            }
            debugLog(sessionList);

            auto session = manager.GetCurrentSession();
            debugLog(session ? (L"current session: " + std::wstring(session.SourceAppUserModelId())) : L"current session: NULL");

            int action = pendingAction_.exchange(0);
            if (session) {
                if (action == 1) { session.TryTogglePlayPauseAsync().get(); actionJustHandled = true; }
                else if (action == 2) { session.TrySkipNextAsync().get(); actionJustHandled = true; }
                else if (action == 3) {
                    // SMTC convention: a bare "previous" restarts the current
                    // track first; force an actual previous-track jump every
                    // press, same rationale as the Python build.
                    try { session.TryChangePlaybackPositionAsync(0).get(); } catch (...) {}
                    session.TrySkipPreviousAsync().get();
                    actionJustHandled = true;
                }
                double seek = pendingSeek_.exchange(-1.0);
                if (seek >= 0.0) {
                    int64_t ticks = (int64_t)(seek * 10'000'000.0);
                    try { session.TryChangePlaybackPositionAsync(ticks).get(); } catch (...) {}
                    actionJustHandled = true;
                }
            }

            // Prefer any session that's actually playing over whichever one
            // GetCurrentSession() happens to pick, so a paused-but-recently-
            // touched app can't hide a track that's genuinely playing
            // elsewhere.
            auto chosen = session;
            bool chosenPlaying = chosen && chosen.GetPlaybackInfo().PlaybackStatus() == GlobalSystemMediaTransportControlsSessionPlaybackStatus::Playing;
            if (!chosenPlaying) {
                for (auto const& sess : allSessions) {
                    auto info = sess.GetPlaybackInfo();
                    if (info.PlaybackStatus() == GlobalSystemMediaTransportControlsSessionPlaybackStatus::Playing) {
                        chosen = sess;
                        chosenPlaying = true;
                        break;
                    }
                }
            }

            NowPlayingSnapshot s;
            if (chosen) {
                auto info = chosen.GetPlaybackInfo();
                s.playing = info.PlaybackStatus() == GlobalSystemMediaTransportControlsSessionPlaybackStatus::Playing;
                auto props = chosen.TryGetMediaPropertiesAsync().get();
                s.title = std::wstring(props.Title());
                s.artist = std::wstring(props.Artist());
                s.appId  = std::wstring(chosen.SourceAppUserModelId());
                auto timeline = chosen.GetTimelineProperties();
                s.position = timeline.Position().count() / 10'000'000.0;
                s.duration = timeline.EndTime().count() / 10'000'000.0;
                s.position_ts = nowSec();
                debugLog(L"chosen: playing=" + std::to_wstring(s.playing) + L" title=\"" + s.title + L"\" artist=\"" + s.artist + L"\"");

                // Publish the core state RIGHT NOW, before attempting album
                // art. The thumbnail decode below (OpenReadAsync().get() +
                // WIC) has been observed to hang indefinitely on some
                // tracks/sessions -- if snap_ were only written after that
                // block, a single hang would freeze playing/title/position
                // forever, which is exactly the bug we were chasing.
                { std::lock_guard<std::mutex> lock(mutex_); snap_ = s; }

                auto thumbRef = props.Thumbnail();
                std::wstring artKey = s.title + L"\x1f" + s.artist;
                if (haveCachedArt && artKey == lastArtKey) {
                    // same track as last poll -- reuse the already-decoded
                    // art/color instead of paying for a full WIC decode +
                    // accent-color extraction again this cycle
                    s.thumb = cachedThumb;
                    s.color = cachedColor;
                    std::lock_guard<std::mutex> lock(mutex_); snap_ = s;
                } else if (thumbRef) {
                  try {
                    auto stream = thumbRef.OpenReadAsync().get();
                    Microsoft::WRL::ComPtr<IWICImagingFactory> wic;
                    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic));
                    if (wic) {
                        Microsoft::WRL::ComPtr<IStream> istream;
                        // IRandomAccessStream -> IStream bridge for WIC decode.
                        CreateStreamOverRandomAccessStream(reinterpret_cast<::IUnknown*>(winrt::get_abi(stream)),
                                                            IID_PPV_ARGS(&istream));
                        Microsoft::WRL::ComPtr<IWICBitmapDecoder> decoder;
                        if (istream && SUCCEEDED(wic->CreateDecoderFromStream(istream.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &decoder))) {
                            Microsoft::WRL::ComPtr<IWICBitmapFrameDecode> frame;
                            if (SUCCEEDED(decoder->GetFrame(0, &frame))) {
                                Microsoft::WRL::ComPtr<IWICFormatConverter> conv;
                                wic->CreateFormatConverter(&conv);
                                conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA,
                                                  WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom);
                                s.thumb = conv;
                                s.color = extractAccentColor(frame.Get());
                                cachedThumb = conv;
                                cachedColor = s.color;
                                lastArtKey = artKey;
                                haveCachedArt = true;
                                // re-publish now that album art is ready too
                                std::lock_guard<std::mutex> lock(mutex_); snap_ = s;
                            }
                        }
                    }
                  } catch (...) {
                    debugLog(L"thumbnail decode failed/threw -- continuing without album art");
                  }
                }
            } else {
                debugLog(L"chosen: NULL (no sessions at all)");
            }
            { std::lock_guard<std::mutex> lock(mutex_); snap_ = s; }
        } catch (const winrt::hresult_error& ex) {
            debugLog(L"EXCEPTION (hresult_error): " + std::wstring(ex.message().c_str()));
            NowPlayingSnapshot s;
            std::lock_guard<std::mutex> lock(mutex_);
            snap_ = s;
        } catch (...) {
            debugLog(L"EXCEPTION (unknown, non-hresult)");
            NowPlayingSnapshot s;
            std::lock_guard<std::mutex> lock(mutex_);
            snap_ = s;
        }
        if (actionJustHandled) {
            // We just issued a command (toggle/skip/seek). The underlying
            // app (Spotify etc) applies it to actual playback right away,
            // but takes a bit to publish the updated PlaybackInfo/Timeline
            // back to SMTC -- re-reading it in this same iteration can
            // still show the pre-command state. Re-poll quickly a few
            // times right after acting, instead of relaxing straight back
            // to the full idle interval, so the UI picks up the real state
            // the moment SMTC actually reflects it rather than waiting up
            // to another full poll cycle.
            for (int i = 0; i < 10 && running_; ++i) {
                if (pendingAction_.load() != 0 || pendingSeek_.load() >= 0.0) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(150));
            }
        } else {
            // Sleep in short slices instead of one flat 1.5s block, so a
            // pending control action (play/pause/skip) or seek gets
            // noticed and acted on almost immediately instead of sitting
            // queued for up to a full poll interval.
            for (int i = 0; i < 30 && running_; ++i) {
                if (pendingAction_.load() != 0 || pendingSeek_.load() >= 0.0) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
        }
    }
}
