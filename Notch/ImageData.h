#pragma once
// ImageData.h -- a decoded picture as plain premultiplied-BGRA pixels. Deliberately not a COM
// object: it is produced on the notification thread and consumed by the renderer on the UI
// thread, and a byte vector has no apartment rules to trip over.
#include <cstdint>
#include <vector>

struct ImageData {
    uint64_t uid = 0;              // unique per decoded image; the renderer caches its GPU bitmap by this
    int w = 0, h = 0;
    std::vector<uint8_t> bgra;     // w*h*4, premultiplied alpha
    bool square = false;           // draw as a plain sharp-cornered square (no circle / squircle clipping)
};
