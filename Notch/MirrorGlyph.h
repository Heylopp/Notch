#pragma once
// MirrorGlyph.h -- the "screen mirroring" mark: a computer monitor (rounded screen outline, short neck, flat foot),
// white on pure black, same format as AirPlayGlyph.h so the renderer treats it the same way (square = true).
// Used for the "Mirroring . Notch Video" popup instead of the AirPlay (Apple TV) mark.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>
#include "ImageData.h"

inline ImageData makeMirrorGlyph(int S = 128) {
    ImageData img; img.w = img.h = S; img.bgra.assign((size_t)S * S * 4, 0);
    img.square = true;

    // all in -1..1 space, y down
    const double SX0 = -0.70, SX1 = 0.70, SY0 = -0.58, SY1 = 0.26;   // the screen's outer box
    const double RC = 0.12, ST = 0.085;                               // corner radius, stroke width
    const double NECK_HW = 0.075, NECK_Y1 = 0.50;                     // stand neck: half width, bottom
    const double FOOT_HW = 0.30, FOOT_Y0 = 0.50, FOOT_Y1 = 0.60;      // foot
    const int N = 4;                                                  // 4x4 supersampling

    auto inRoundBox = [&](double px, double py, double x0, double y0, double x1, double y1, double rc) {
        if (px < x0 || px > x1 || py < y0 || py > y1) return false;
        const double cx = px < x0 + rc ? x0 + rc : (px > x1 - rc ? x1 - rc : px);
        const double cy = py < y0 + rc ? y0 + rc : (py > y1 - rc ? y1 - rc : py);
        const double dx = px - cx, dy = py - cy;
        return dx * dx + dy * dy <= rc * rc;
    };

    for (int y = 0; y < S; ++y) for (int x = 0; x < S; ++x) {
        int hit = 0;
        for (int sy = 0; sy < N; ++sy) for (int sx = 0; sx < N; ++sx) {
            const double px = ((x + (sx + 0.5) / N) / S) * 2.0 - 1.0;
            const double py = ((y + (sy + 0.5) / N) / S) * 2.0 - 1.0;
            bool on = inRoundBox(px, py, SX0, SY0, SX1, SY1, RC) &&
                      !inRoundBox(px, py, SX0 + ST, SY0 + ST, SX1 - ST, SY1 - ST, std::max(0.0, RC - ST));
            if (!on && std::fabs(px) <= NECK_HW && py >= SY1 - 0.01 && py <= NECK_Y1) on = true;
            if (!on && inRoundBox(px, py, -FOOT_HW, FOOT_Y0, FOOT_HW, FOOT_Y1, 0.045)) on = true;
            hit += on;
        }
        const uint8_t v = (uint8_t)std::lround(255.0 * (double)hit / (N * N));
        uint8_t* p = &img.bgra[((size_t)y * S + x) * 4];
        p[0] = p[1] = p[2] = v; p[3] = 255;
    }
    static uint64_t uidCounter = 0x4D495252;                          // "MIRR": any unique id works, the renderer caches by it
    img.uid = ++uidCounter;
    return img;
}

inline std::shared_ptr<const ImageData> mirrorGlyph() {
    static std::shared_ptr<const ImageData> g = std::make_shared<const ImageData>(makeMirrorGlyph(128));
    return g;
}
