#pragma once
// AirPlayReceiver.h -- the notch's AirPlay (AirPlay 1 / RAOP) audio receiver. An iPhone sees an AirPlay speaker
// called "Notch"; audio is decoded (Alac.h), played through the default Windows output (WASAPI), and the track
// info / cover art / progress the phone sends show up as a now-playing snapshot the Overlay treats like any other
// player. Protocol code lives in RaopServer.h / Mdns.h / AirCrypto.h / Alac.h (no Windows code in those).
//
// This header is deliberately light (no winsock) so Overlay.h can include it; everything heavy is in the .cpp.

#include <windows.h>
#include <memory>
#include <string>
#include "ImageData.h"
#include "MediaMonitor.h"      // NowPlayingSnapshot

struct AirPlayEvent {
    enum Type { Connected, TrackChanged, Disconnected } type = Connected;
    std::wstring device;       // the phone, e.g. "Johns iPhone" (or "iPhone")
    std::wstring title, artist;
};

class AirPlayReceiver {
public:
    AirPlayReceiver();
    ~AirPlayReceiver();

    bool start(const std::wstring& name);   // advertise as `name`; false if nothing could be started
    void stop();

    bool active() const;                    // a phone is connected (even if paused)
    NowPlayingSnapshot snapshot() const;    // title/artist/art/position/playing of the phone's stream
    bool pop(AirPlayEvent& out);            // next connect / new-track / disconnect event, if any

    static std::shared_ptr<const ImageData> glyph();   // the AirPlay badge (popup picture, hover-pill icon)

private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};
