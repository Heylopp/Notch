#pragma once
// PullIconTex.h -- the GLYPHS for the four pull tiles (Settings, Terminal, Apps, Spaces). Pure code (no Windows, no Direct2D).
//
// Design (taken from how Apple builds glass controls, WWDC25 "Meet Liquid Glass" / HIG Materials):
//   * the control is the glass; the symbol on it is simple, monochrome and carries no colour, no gradient, no shading.
//     (Apple: colour belongs in the content layer; tint a control only to single out the primary action.)
//   * the resting state is quiet; the selected control "lifts into glass": it lights up from within.
// So the texture holds ONLY the glyph: white, on transparent, with a couple of tonal layers (primary 100%, secondary ~50%) like
// SF Symbols' hierarchical rendering. The glass -- the black disc, its specular rim, the glow from within -- is drawn live by the
// renderer, so it can react to selection and grow with the popup. Shapes are signed-distance fields: exact edges at any size.
//
//   0 Settings  gear                      1 Terminal  ">_"
//   2 Apps      2x2 rounded squares       3 Spaces    three windows, the middle one in front
// (Apple's own icon artwork is not used or copied; the glyphs are drawn here.)

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

namespace pullicon {

constexpr int TEX = 128;       // texture size (px); the glyph lives inside the unit circle of radius TEX/2

namespace detail {

inline float sat(float v) { return v < 0 ? 0.0f : (v > 1 ? 1.0f : v); }
inline float mixf(float a, float b, float t) { return a + (b - a) * t; }

// ---- signed distances (negative inside) ----
inline float sdRBox(float x, float y, float cx, float cy, float hx, float hy, float r) {
    const float qx = std::fabs(x - cx) - (hx - r), qy = std::fabs(y - cy) - (hy - r);
    return std::hypot(std::max(qx, 0.0f), std::max(qy, 0.0f)) + std::min(std::max(qx, qy), 0.0f) - r;
}
inline float sdCapsule(float x, float y, float ax, float ay, float bx, float by, float r) {
    const float px = x - ax, py = y - ay, dx = bx - ax, dy = by - ay;
    const float h = sat((px * dx + py * dy) / (dx * dx + dy * dy));
    return std::hypot(px - dx * h, py - dy * h) - r;
}
inline float smin(float a, float b, float k) { const float h = sat(0.5f + 0.5f * (b - a) / k); return mixf(b, a, h) - k * h * (1.0f - h); }
inline float smax(float a, float b, float k) { return -smin(-a, -b, k); }

inline float sdGear(float x, float y) {                    // 8 rounded teeth on a round body, filleted, with a round hub hole
    const float PI = 3.14159265f, step = 2.0f * PI / 8.0f;
    const float s = std::round(std::atan2(y, x) / step) * step;       // the tooth this point is nearest to
    const float lx = std::cos(-s) * x - std::sin(-s) * y, ly = std::sin(-s) * x + std::cos(-s) * y;
    const float body  = std::hypot(x, y) - 0.440f;
    const float tooth = sdRBox(lx, ly, 0.485f, 0.0f, 0.125f, 0.108f, 0.055f);
    const float hole  = 0.200f - std::hypot(x, y);
    return smax(smin(body, tooth, 0.07f), hole, 0.02f);
}

// One glyph as a few (distance field, opacity) layers: later layers sit in front of earlier ones.
struct Layer { float (*sd)(float, float); float alpha; };
inline float sdTermChevron(float x, float y) {
    return std::min(sdCapsule(x, y, -0.315f, -0.215f, -0.080f, 0.0f, 0.070f), sdCapsule(x, y, -0.080f, 0.0f, -0.315f, 0.215f, 0.070f));
}
inline float sdTermCursor(float x, float y) { return sdCapsule(x, y, 0.065f, 0.225f, 0.355f, 0.225f, 0.070f); }
inline float sdAppTL(float x, float y) { return sdRBox(x, y, -0.255f, -0.255f, 0.225f, 0.225f, 0.100f); }
inline float sdAppTR(float x, float y) { return sdRBox(x, y,  0.255f, -0.255f, 0.225f, 0.225f, 0.100f); }
inline float sdAppBL(float x, float y) { return sdRBox(x, y, -0.255f,  0.255f, 0.225f, 0.225f, 0.100f); }
inline float sdAppBR(float x, float y) { return sdRBox(x, y,  0.255f,  0.255f, 0.225f, 0.225f, 0.100f); }
inline float sdWinL(float x, float y) { return sdRBox(x, y, -0.515f, 0.0f, 0.155f, 0.215f, 0.065f); }
inline float sdWinR(float x, float y) { return sdRBox(x, y,  0.515f, 0.0f, 0.155f, 0.215f, 0.065f); }
inline float sdWinC(float x, float y) { return sdRBox(x, y,  0.0f,   0.0f, 0.275f, 0.290f, 0.085f); }

inline std::vector<Layer> layersOf(int tile) {
    switch (tile) {
        case 0:  return { { sdGear, 1.0f } };
        case 1:  return { { sdTermCursor, 0.50f }, { sdTermChevron, 1.0f } };
        case 2:  return { { sdAppBR, 0.50f }, { sdAppTL, 1.0f }, { sdAppTR, 1.0f }, { sdAppBL, 1.0f } };
        default: return { { sdWinL, 0.45f }, { sdWinR, 0.45f }, { sdWinC, 1.0f } };
    }
}

} // namespace detail

// Premultiplied BGRA (white glyph on transparent), TEX x TEX, for tile 0..3. Made once, on first use.
inline const std::vector<uint32_t>& tilePixels(int tileIndex) {
    using namespace detail;
    static const std::array<std::vector<uint32_t>, 4> all = [] {
        std::array<std::vector<uint32_t>, 4> out;
        const float pw = 2.0f / TEX;                                   // one pixel, in the unit-circle coordinates
        for (int ti = 0; ti < 4; ++ti) {
            const std::vector<Layer> layers = layersOf(ti);
            std::vector<uint32_t> px((size_t)TEX * TEX);
            for (int j = 0; j < TEX; ++j) for (int i = 0; i < TEX; ++i) {
                const float x = ((i + 0.5f) / TEX) * 2.0f - 1.0f, y = ((j + 0.5f) / TEX) * 2.0f - 1.0f;
                float a = 0.0f;                                         // accumulated coverage (premultiplied white: colour == alpha)
                for (const Layer& L : layers) {
                    const float m = sat(0.5f - L.sd(x, y) / pw) * L.alpha;
                    a = m + a * (1.0f - m);                              // "over"
                }
                const uint32_t q = (uint32_t)std::lround(sat(a) * 255.0f);
                px[(size_t)j * TEX + i] = (q << 24) | (q << 16) | (q << 8) | q;
            }
            out[(size_t)ti] = std::move(px);
        }
        return out;
    }();
    return all[(size_t)std::clamp(tileIndex, 0, 3)];
}

// The face colour the content pushes out as the popup inflates: black glass, a touch lighter at the top.
struct GlassColors { float tr, tg, tb, br, bg, bb; };
inline GlassColors glassColors(int /*tileIndex*/) { return { 0.085f, 0.085f, 0.095f, 0.020f, 0.020f, 0.026f }; }

} // namespace pullicon
