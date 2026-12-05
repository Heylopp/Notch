#pragma once
// AirPlayMirror.h -- the notch's own AirPlay *screen mirroring* receiver. An iPhone sees a second AirPlay
// target called "Notch Video" (the existing "Notch" stays the audio-only speaker); choosing it in Control
// Center > Screen Mirroring sends the phone's screen here as an encrypted H.264 stream.
//
// What lives where:
//   AirPlayMirror.cpp   discovery (mDNS), the handshake (info / pair-verify / FairPlay / SETUP), the clock
//                       sync iOS insists on, and the video stream reader + decryption
//   MirrorCrypto.h      SHA-512, X25519, Ed25519, AES-CTR (no libraries)
//   Bplist.h            binary property lists
//   FairPlayBlobs.cpp,  the FairPlay part, taken from UxPlay (GPL-3.0). That is why this feature, and so a
//   playfair/*.c        build that includes it, is GPL-3.0 licensed -- see playfair/LICENSE.md
//
// This header is light (no winsock) so Overlay.h can include it. Frames are handed out through `Events`
// as plain Annex-B H.264, ready for a decoder.
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

class AirPlayMirror {
public:
    struct Config {
        std::string name = "Notch Video";   // what the phone lists
        std::string dataDir;                // identity + log live here; "" = %LOCALAPPDATA%\NotchOverlay
        uint16_t port = 7000;               // control port (falls back to any free port)
        bool advertise = true;              // false: tests, no mDNS
        bool audioAlacOnly = false;         // true: tell the phone we only take ALAC/PCM sound (AAC-ELD is decoded by AacEld.h, so normally false)
    };
    struct Events {   // all called from network threads
        std::function<void(const std::string& phoneName)> onConnected;      // a phone started mirroring
        std::function<void()> onDisconnected;                               // ...and stopped
        std::function<void(const uint8_t* avcc, size_t n)> onConfig;        // H.264 parameter sets ("avcC" record)
        std::function<void(const uint8_t* annexb, size_t n, bool idr, uint64_t ntpTime)> onFrame;
        std::function<void(const std::string& model)> onModel;              // "iPhone12,1": sent before onConnected
        // the phone's sound, already decrypted + decoded: interleaved stereo int16
        std::function<void(const int16_t* pcm, int frames, int sampleRate)> onAudio;
        std::function<void()> onAudioFlush;                                 // pause / seek / stop: drop what is buffered
        std::function<void(double db)> onVolume;                            // the phone's volume: 0 = full, -30 = quiet, <= -100 = mute
    };

    AirPlayMirror();
    ~AirPlayMirror();

    bool start(const Config& cfg, Events ev = {});
    void stop();

    bool active() const;               // a phone is mirroring right now
    uint16_t port() const;             // the control port actually bound (0 = not running)
    std::string phoneName() const;     // "Johns iPhone" while active
    std::string status() const;        // one line for debugging: where the handshake got to

private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};
