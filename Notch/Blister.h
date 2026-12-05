#pragma once
// Blister.h -- ONE continuous animation from "nothing" to "the full hover notch", driven by how close the
// cursor is to the top-centre of the screen. The blister is not a separate effect that hands over to the
// hover animation: it is the first part of the same shape.
//
//   m = 0     nothing
//   m ~ 0.45  a soft bulge hanging ~7 px from the screen edge, leaning toward the cursor, blurry penumbra
//   m = 1     the full hover notch (HOVER_W x HOVER_H), crisp. The cursor is on the trigger strip.
//
// Like the iOS 27 Siri pill growing out of the Dynamic Island, every stage is a function of one progress value:
// width leads (the bulge spreads sideways first), height follows a beat later, the blur tightens as it fills,
// the lean fades as it becomes symmetric. Overlay feeds `morph()` to the pill's own width/height springs, so
// the motion is spring-smoothed and can reverse at any moment (cursor backs off -> it deflates smoothly).
//
// Arrival is instant: the moment the cursor is on the trigger strip m is 1 and Overlay flips to Hover; there is
// no second opening animation to wait for, because the pill is already (almost) all the way open.
//
// Pure logic, no windows.h (tests/test_blister.cpp).

#include <algorithm>
#include <cmath>

namespace blister {

constexpr float  MAX_DEPTH     = 7.0f;   // px below the screen edge at the bulge stage ("a couple of pixels")
constexpr float  BULGE_W       = 34.0f;  // width of the bulge stage
constexpr float  MAX_LEAN      = 9.0f;   // px the bulb's tip is drawn toward the cursor
constexpr float  COMMIT_P      = 0.40f;  // proximity needed for the hold-still open
constexpr double STILL_SECONDS = 1.0;
constexpr float  STILL_RADIUS  = 5.0f;   // px of hand wobble that still counts as "not moving"
constexpr float  STILL_TARGET  = 0.92f;  // while held still the notch swells toward this (then opens fully)
constexpr float  REARM_P       = 0.08f;
constexpr double OPEN_GRACE    = 2.5;    // after a hold-still open: seconds before hover-exit may close it

inline float smoothstep(float t) { t = std::clamp(t, 0.0f, 1.0f); return t * t * (3.0f - 2.0f * t); }

// The trigger strip (what used to open the notch) plus a margin that the blister reaches across.
struct Zone {
    float stripHalfW;   // half-width of the trigger strip around screen centre
    float stripH;       // height of the trigger strip from the top edge
    float marginX, marginY;
};

// 1 anywhere on the strip (a plateau, so arriving = fully open), falling smoothly to 0 at the margin's edge.
inline float proximity(float dx, float y, const Zone& z) {
    const float ox = std::max(0.0f, std::fabs(dx) - z.stripHalfW) / std::max(1.0f, z.marginX);
    const float oy = std::max(0.0f, y - z.stripH) / std::max(1.0f, z.marginY);
    return smoothstep(1.0f - std::sqrt(ox * ox + oy * oy));
}

struct Size { float w, h; };

// Target size for progress m. Stage 1 (m 0..0.45) grows the bulge; stage 2 spreads it into the notch:
// width leads by a hair so it reads as a drop spreading, but the two stay close: the shape keeps roughly the
// notch's own proportions (~7:1) the whole way instead of turning into a long thin slab.
inline Size sizeFor(float m, float fullW, float fullH) {
    m = std::clamp(m, 0.0f, 1.0f);
    const float a  = smoothstep(m / 0.45f);
    const float wS = smoothstep((m - 0.40f) / 0.55f);
    const float hS = smoothstep((m - 0.43f) / 0.57f);
    Size s;
    s.w = std::max(6.0f, BULGE_W * a + (fullW - BULGE_W) * wS);
    s.h = MAX_DEPTH * a + (fullH - MAX_DEPTH) * hS;
    return s;
}

// How "filled into the notch" the current height is: 0 = bulge, 1 = full notch. Drives corner roundness.
inline float fillOf(float h, float fullH) { return smoothstep((h - MAX_DEPTH) / std::max(1.0f, fullH - MAX_DEPTH)); }
// Blurry penumbra while tiny, crisp by the time it is ~8 px tall.
inline float softOf(float h)  { return 1.0f - smoothstep((h - 1.0f) / (MAX_DEPTH * 0.9f)); }
// Faint while tiny, solid once it has some body.
inline float alphaOf(float h) { return std::clamp(0.35f + 0.65f * smoothstep(h / (MAX_DEPTH * 0.9f)), 0.0f, 1.0f); }

// SwiftUI-style spring (response seconds, damping fraction), small semi-implicit Euler steps.
struct Spring {
    float x = 0.0f, v = 0.0f;
    void step(float target, double dt, float response, float damping) {
        const float w = 6.2831853f / std::max(response, 0.01f);
        int n = (int)std::ceil(dt * 480.0);
        n = std::clamp(n, 1, 60);
        const float h = (float)(dt / n);
        for (int i = 0; i < n; ++i) {
            const float a = w * w * (target - x) - 2.0f * damping * w * v;
            v += a * h;
            x += v * h;
        }
    }
    bool settled(float target, float eps = 0.02f) const { return std::fabs(x - target) < eps && std::fabs(v) < eps * 4.0f; }
};

class Tracker {
public:
    void disarm() { armed_ = false; }                 // e.g. the notch was dismissed with Esc: leave before it can grow again
    void rearm()  { armed_ = true; }                  // e.g. the cursor simply walked away from the open notch
    bool takeCommit() { const bool c = commit_; commit_ = false; return c; }
    void notifyCommitted() { armed_ = false; commit_ = false; stillStart_ = -1.0; }

    // canShow: the notch is idle and nothing else owns the top edge. Screen pixel coordinates.
    void update(bool canShow, float curX, float curY, float centerX, double now, double dt, const Zone& zone) {
        const float dx = curX - centerX;
        p_ = proximity(dx, curY, zone);
        if (!armed_ && p_ < REARM_P) armed_ = true;
        active_ = canShow && armed_ && p_ > 0.001f;
        const float p = active_ ? p_ : 0.0f;

        // hold-still detection (only once it has visibly formed)
        if (active_ && p >= COMMIT_P) {
            if (stillStart_ < 0.0 || std::hypot(curX - anchorX_, curY - anchorY_) > STILL_RADIUS) {
                anchorX_ = curX; anchorY_ = curY; stillStart_ = now;
            } else if (now - stillStart_ >= STILL_SECONDS) {
                commit_ = true;
            }
        } else {
            stillStart_ = -1.0;
        }
        if (!active_) commit_ = false;
        const float q = stillStart_ >= 0.0 ? (float)std::clamp((now - stillStart_) / STILL_SECONDS, 0.0, 1.0) : 0.0f;

        // while held still it "senses" you: swell toward STILL_TARGET, and stop leaning (you are no longer moving)
        m_ = p + (std::max(p, STILL_TARGET) - p) * q * q * (stillStart_ >= 0.0 ? 1.0f : 0.0f);
        const float leanT = std::clamp(dx * 0.30f, -MAX_LEAN, MAX_LEAN) * std::min(1.0f, p * 2.0f) * (1.0f - q);
        lean_.step(leanT, dt, 0.22f, active_ ? 0.50f : 1.0f);   // deliberately under-damped: a little jelly sway
        leanTarget_ = leanT;
    }

    float morph() const { return m_; }                 // progress target 0..1 for sizeFor()
    float lean() const { return lean_.x; }             // px, + = toward the right
    bool  active() const { return active_; }
    float currentProximity() const { return p_; }
    bool  armed() const { return armed_; }
    bool  animating() const { return active_ || !lean_.settled(leanTarget_); }

private:
    Spring lean_;
    float leanTarget_ = 0, p_ = 0, m_ = 0, anchorX_ = 0, anchorY_ = 0;
    bool armed_ = true, commit_ = false, active_ = false;
    double stillStart_ = -1.0;
};

} // namespace blister
