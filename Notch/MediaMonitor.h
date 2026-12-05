#pragma once
// MediaMonitor.h -- polls Windows' GlobalSystemMediaTransportControlsSession
// Manager (the same registry backing the volume flyout's media controls)
// for whatever's playing system-wide, mirroring NowPlayingMonitor in the
// Python build. Runs on its own background thread with its own apartment.
//
// BUILD NOTE: this file uses C++/WinRT (winrt/Windows.Media.Control.h,
// winrt/Windows.Storage.Streams.h) which ships with the Windows 10/11 SDK
// under <winrt/...> once the "C++/WinRT" workload/NuGet package is enabled
// in Visual Studio. It is NOT available under the mingw-w64 headers used
// to sanity-compile the rest of this project, so MediaMonitor.cpp is
// excluded from the mingw sanity-build target in CMakeLists.txt. Build and
// test this one file specifically under MSVC.

#include <windows.h>
#include <wrl/client.h>
#include <wincodec.h>
#include <string>
#include <mutex>
#include <thread>
#include <atomic>
#include "Constants.h"

struct NowPlayingSnapshot {
    bool playing = false;
    std::wstring title, artist;
    std::wstring appId;       // SourceAppUserModelId of the playing session ("Spotify.exe", a Store AUMID ...)
    double position = 0.0, duration = 0.0;
    double position_ts = 0.0; // steady-clock seconds when position was captured
    RGB color{210, 210, 215};
    Microsoft::WRL::ComPtr<IWICBitmapSource> thumb; // decoded album art, may be null
};

class MediaMonitor {
public:
    bool start();  // spawns the background WinRT polling thread
    void stop();

    NowPlayingSnapshot snapshot() const;

    // playback controls -- fire-and-forget, safe to call from the UI thread
    void togglePlayPause();
    void skipNext();
    void skipPrevious();
    void seek(double seconds);

private:
    void threadMain();

    std::atomic<bool> running_{false};
    std::thread thread_;
    mutable std::mutex mutex_;
    NowPlayingSnapshot snap_;

    std::atomic<int> pendingAction_{0}; // 0=none 1=toggle 2=next 3=prev
    std::atomic<double> pendingSeek_{-1.0};
};
