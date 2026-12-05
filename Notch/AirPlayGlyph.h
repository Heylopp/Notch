#pragma once
// AirPlayGlyph.h -- draws the AirPlay audio mark (two concentric arcs, centre dot, triangle) in white on pure
// black, square and sharp: flat-cut arc ends, a crisp triangle, no rounding anywhere. Pure C++ so it is easy to
// test; used as the connect-popup picture and the hover-pill icon. `square = true` tells the renderer to draw
// the picture as a plain square instead of clipping it to a circle / squircle.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>
#include "ImageData.h"

inline ImageData makeAirPlayGlyph(int S = 128) {
    ImageData img; img.w = img.h = S; img.bgra.assign((size_t)S * S * 4, 0);
    img.square = true;

    const double R_OUT = 0.66, R_IN = 0.40, HW = 0.072;           // arc radii and half stroke width
    const double GAP = 0.64;                                        // half-angle of the opening at the bottom (rad)
    const double DOT = 0.115;                                       // centre dot radius
    const double T_TOP = 0.17, T_BASE = 0.75, T_HALF = 0.36;        // triangle: apex y, base y, half-width at the base
    const int N = 4;                                                // 4x4 supersampling -> clean edges

    for (int y = 0; y < S; ++y) for (int x = 0; x < S; ++x) {
        int hit = 0;
        for (int sy = 0; sy < N; ++sy) for (int sx = 0; sx < N; ++sx) {
            const double px = ((x + (sx + 0.5) / N) / S) * 2.0 - 1.0;
            const double py = ((y + (sy + 0.5) / N) / S) * 2.0 - 1.0;
            const double r = std::sqrt(px * px + py * py);
            const double ang = std::atan2(px, py);                  // 0 = straight down
            bool on = false;
            if (std::fabs(ang) >= GAP) {                            // arcs: everything except the bottom opening,
                on = std::fabs(r - R_OUT) <= HW || std::fabs(r - R_IN) <= HW;   // ends are cut flat along the radius
            }
            if (!on && r <= DOT) on = true;
            if (!on && py >= T_TOP && py <= T_BASE) {               // triangle, sharp corners
                const double hw = T_HALF * (py - T_TOP) / (T_BASE - T_TOP);
                on = std::fabs(px) <= hw;
            }
            hit += on;
        }
        const double white = (double)hit / (N * N);
        const uint8_t v = (uint8_t)std::lround(255.0 * white);      // black (0) -> white (255)
        uint8_t* p = &img.bgra[((size_t)y * S + x) * 4];
        p[0] = p[1] = p[2] = v; p[3] = 255;
    }
    static uint64_t uidCounter = 0x41495250;                        // "AIRP": any unique id works, the renderer caches by it
    img.uid = ++uidCounter;
    return img;
}
