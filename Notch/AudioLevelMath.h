#pragma once
// AudioLevelMath.h -- the platform-independent half of the call pill's live levels (AudioMeter.h reads Windows, this shapes the numbers).
// Tested by test_audiolevel.cpp anywhere.
#include <algorithm>
#include <cmath>

namespace audiolevel {

// Peak (0..1, linear) -> what the eye should see. Speech sits low in a linear peak, so a square root lifts it.
inline float shape(float peak) { return std::clamp(std::sqrt(std::max(peak, 0.0f)) * 1.15f, 0.0f, 1.0f); }

// One-pole smoother: rises fast (attack), falls slowly (decay), so bars jump on a word and settle gently.
struct Smoother {
    float v = 0.0f;
    float step(float target, float dt, float attackS = 0.04f, float decayS = 0.20f) {
        if (dt <= 0.0f) return v;
        const float k = target > v ? attackS : decayS;
        v += (target - v) * (1.0f - std::exp(-dt / k));
        return v;
    }
    void reset() { v = 0.0f; }
};

// "Is Claude talking?" from the output level. Switches on above onT, off only after the level stayed under offT for holdS seconds,
// so the gaps between words do not flip the label.
struct Gate {
    bool on = false;
    double quietSince = -1.0;
    bool step(float level, double now, float onT = 0.030f, float offT = 0.012f, double holdS = 0.6) {
        if (level > onT) { on = true; quietSince = -1.0; }
        else if (on) {
            if (level < offT) { if (quietSince < 0.0) quietSince = now; if (now - quietSince >= holdS) { on = false; quietSince = -1.0; } }
            else quietSince = -1.0;
        }
        return on;
    }
    void reset() { on = false; quietSince = -1.0; }
};

} // namespace audiolevel
