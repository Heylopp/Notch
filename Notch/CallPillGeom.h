#pragma once
// CallPillGeom.h -- where things sit in the voice-call pill. One place, so Renderer.cpp (drawing) and Overlay.cpp (clicks) agree.
// No Windows types: tested by test_callpill.cpp anywhere.
//
//   expanded (hover):   [orb]  Claude / 00:42   ||||||   (mute)  (hang up)
//   compact (resting):  [orb]                     ||||
#include <cmath>

namespace callpill {

constexpr float W = 380.0f, H = 62.0f, R = 28.0f;                 // expanded
constexpr float COMPACT_W = 190.0f, COMPACT_H = 34.0f, COMPACT_R = 17.0f;
constexpr float EXPANDED_MIN_W = 300.0f;                          // wider than this = the buttons are there (and clickable)

struct Circle { float x = 0, y = 0, r = 0; bool contains(float px, float py) const { const float dx = px - x, dy = py - y; return dx * dx + dy * dy <= r * r; } };
struct Geom {
    bool expanded = false;
    Circle orb;                    // the assistant's orb
    Circle hang, mute;             // buttons (expanded only; r = 0 when compact)
    float textX = 0, textRight = 0;           // status / timer column (expanded only)
    float waveRight = 0, waveCy = 0;          // the waveform's right edge and vertical centre (it is 6 bars wide expanded, 4 compact)
    int bars = 4;
};

// x0..x1 / y0..y1 = the pill's current rectangle in window coordinates.
inline Geom geom(float x0, float x1, float y0, float y1, bool expanded) {
    Geom g; g.expanded = expanded;
    const float cy = (y0 + y1) / 2.0f;
    if (expanded) {
        g.orb = { x0 + 18.0f + 15.0f, cy, 15.0f };
        g.hang = { x1 - 16.0f - 17.0f, cy, 17.0f };
        g.mute = { g.hang.x - 17.0f - 10.0f - 17.0f, cy, 17.0f };
        g.textX = g.orb.x + g.orb.r + 12.0f;
        g.waveRight = g.mute.x - g.mute.r - 14.0f;
        g.textRight = g.waveRight - 6 * 6.0f - 8.0f;
        g.bars = 6;
    } else {
        g.orb = { x0 + 14.0f + 10.0f, cy, 10.0f };
        g.waveRight = x1 - 16.0f;
        g.bars = 4;
    }
    g.waveCy = cy;
    return g;
}

// The bars' heights (0..1) for one frame. level = how loud (0..1); the shape rolls with time so it looks alive even at a steady level.
inline float bar(int i, int n, double t, float level) {
    const float ph = (float)i / (float)(n > 1 ? n - 1 : 1);
    const float wob = 0.5f + 0.5f * std::sin((float)t * 7.0f + ph * 5.0f + (float)i * 1.7f);
    const float v = 0.12f + level * (0.35f + 0.65f * wob);
    return v > 1.0f ? 1.0f : v;
}

} // namespace callpill
