// MediaMonitorStub.cpp -- no-op stand-in for MediaMonitor.cpp, compiled only
// by the mingw/clang "sanity" CMake target (see CMakeLists.txt and the
// build note at the top of MediaMonitor.h). C++/WinRT
// (winrt/Windows.Media.Control.h etc.) isn't available under mingw-w64's
// headers, so this build always reports "nothing playing" and no-ops every
// transport control instead of doing real Windows Media Session
// integration. It exists purely so the rest of the codebase -- state
// machine, renderer, tray, drag/drop -- can be compiled and linked
// into a real, runnable exe quickly outside Visual Studio. Use the MSVC
// target for the real now-playing feature.

#include "MediaMonitor.h"

bool MediaMonitor::start() { running_ = true; return true; }
void MediaMonitor::stop() { running_ = false; }

NowPlayingSnapshot MediaMonitor::snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return snap_; // always default-constructed: playing == false
}

void MediaMonitor::togglePlayPause() {}
void MediaMonitor::skipNext() {}
void MediaMonitor::skipPrevious() {}
void MediaMonitor::seek(double) {}
void MediaMonitor::threadMain() {} // never spawned, defined only to satisfy the linker
