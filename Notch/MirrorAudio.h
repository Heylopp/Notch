#pragma once
// MirrorAudio.h -- plays the sound that comes with the phone's screen (Notch Video). The audio-only "Notch" speaker
// has its own player (AirPlayReceiver.cpp) and is left exactly as it was: picking "Notch" = sound only, picking
// "Notch Video" = picture AND sound.
//
// Light header (no Windows headers) so Overlay.h can include it; the WASAPI part is in MirrorAudio.cpp.
#include <cstdint>
#include <memory>

class MirrorAudio {
public:
    MirrorAudio();
    ~MirrorAudio();

    void start();                                           // starts the (idle) render thread; the sound device is only opened while sound arrives
    void stop();

    void push(const int16_t* pcm, int frames, int sampleRate);   // interleaved stereo; any thread
    void flush();                                           // drop everything buffered (pause, seek, phone left)
    void setVolumeDb(double db);                            // the phone's own volume: 0 = full, -30 = quiet, <= -100 = mute
    void setMuted(bool muted);

private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};
