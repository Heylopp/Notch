#pragma once
// Handoff.h -- the "AirPlay handoff" animation: you tap AirPlay > Notch on the iPhone (or an NFC tag does it for you, see
// Settings > Handoff) and the music lands on this PC. The whole screen pinches in like a hand closing on it, then springs back
// out while the notch pops open with the player and a soft white glow. Pure maths, no Windows dependency.
// (The old phone-next-to-the-monitor sensor handoff and the Spotify transfer are gone: AirPlay is the only trigger.)
#include <algorithm>
#include <cmath>

namespace handoff {

// Seconds from the start of the pinch to its deepest point; the notch pops open here.
constexpr float PINCH_IN_S = 0.16f;
constexpr float PINCH_DEPTH = 0.085f;          // (only used to normalise screenScale into `depth`)

// A spring in Apple's own terms (SwiftUI / UIKit): `response` = the period of one oscillation in seconds (stiffness = (2*pi/response)^2),
// `dampingFraction` = 1 is critically damped (no bounce), < 1 overshoots. This is the step response from rest, 0 -> 1.
inline float appleSpring(float tau, float response, float dampingFraction) {
    if (tau <= 0.f) return 0.f;
    const float w = 6.2831853f / response, z = dampingFraction;
    if (z >= 1.f) return 1.f - std::exp(-w * tau) * (1.f + w * tau);
    const float wd = w * std::sqrt(1.f - z * z);
    return 1.f - std::exp(-z * w * tau) * (std::cos(wd * tau) + (z * w / wd) * std::sin(wd * tau));
}
// How hard the screen is pressed at t seconds: 0 = untouched, 1 = fully pressed in, < 0 = sprung out past normal.
// Press: a quick critically-damped spring (response 0.22). Release: a bouncy spring (response 0.42, damping 0.82, barely any overshoot) -- tap, let go, pop.
inline float depth(float t) {
    if (t <= 0.f) return 0.f;
    if (t < PINCH_IN_S) return appleSpring(t, 0.14f, 1.0f) / appleSpring(PINCH_IN_S, 0.14f, 1.0f);
    return 1.f - appleSpring(t - PINCH_IN_S, 0.30f, 0.85f);
}
inline float screenScale(float t) { return 1.f - PINCH_DEPTH * depth(t); }
inline bool screenDone(float t) { return t > PINCH_IN_S + 0.8f && std::fabs(depth(t)) < 0.01f; }   // waits for the waves to die away

// the notch's own pop (used by Overlay): glow around the open player, 0..1..0
inline float glow(float t) { return t < .18f ? 0.f : (t < .45f ? (t - .18f) / .27f : std::max(0.f, 1.f - (t - .45f) / 1.1f)); }

}  // namespace handoff

struct HandoffView {                 // what Renderer draws around the player right after a handoff
    float glow = 0;                  // 0..1
};
