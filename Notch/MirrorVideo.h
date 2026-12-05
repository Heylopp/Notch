#pragma once
// MirrorVideo.h -- part 2 of "Notch Video": turns the H.264 that AirPlayMirror hands out into BGRA pictures.
//
//   AirPlayMirror (network threads) --onConfig/onFrame--> MirrorVideo::config()/frame()   (never blocks)
//                                                              |  bounded queue, own decoder thread
//                                                              v  Media Foundation H.264 decoder (graphics card via Direct3D 11 / DXVA when it works, otherwise software)
//   Overlay (UI thread)  <------ MirrorVideo::latest() ------  newest decoded picture, BGRA, top-down
//
// No external libraries: the decoder is the one that ships with Windows (CLSID_CMSH264DecoderMFT). MIRROR_VIDEO_HW in Constants.h switches GPU decoding on/off.
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

class MirrorVideo {
public:
    // One decoded picture. The pixels are shared and never modified after publishing, so copying a Picture (what
    // latest() does) costs a pointer copy, not megabytes.
    struct Picture {
        int width = 0, height = 0;          // pixels, after cropping and optional downscale
        uint64_t seq = 0;                   // grows with every new picture; 0 = nothing yet
        std::shared_ptr<const std::vector<uint8_t>> px;   // width * height * 4, BGRA, rows top to bottom, alpha = 255
        const uint8_t* data() const { return px ? px->data() : nullptr; }
        bool empty() const { return !px || px->empty(); }
    };

    // maxDim: the longer side of the delivered picture is limited to this (0 = keep the phone's size).
    // Converting pixels is the expensive part, so the Overlay keeps this matched to the size the picture is actually
    // shown at (setMaxDim); a small window gets a small, cheap picture.
    explicit MirrorVideo(int maxDim = 960);
    ~MirrorVideo();

    // Called on the decoder thread right after each new picture is ready (set before start()). Keep it tiny: it is meant
    // to post a message that wakes the UI, so a new frame is shown immediately instead of at the next timer tick.
    void setOnPicture(std::function<void()> cb);
    void setMaxDim(int maxDim);                             // any thread; takes effect on the next frame

    bool start();                                           // spins up the decoder thread
    void stop();

    // Feed from AirPlayMirror::Events. Safe from any thread, return immediately.
    void config(const uint8_t* avcc, size_t n);             // onConfig
    void frame(const uint8_t* annexb, size_t n, bool idr, uint64_t ntpTime);   // onFrame
    void reset();                                           // phone disconnected: drop everything, forget the picture

    // UI thread. Copies the newest picture into `out` if it is newer than `haveSeq`. Cheap when nothing changed.
    bool latest(Picture& out, uint64_t haveSeq) const;

    bool running() const;
    uint64_t decoded() const;                               // pictures produced so far (debug)
    uint64_t dropped() const;                               // frames thrown away (queue full / decoder error)

private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};
