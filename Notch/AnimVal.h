#pragma once
#include <algorithm>
#include <chrono>
#include <cmath>

inline double now_seconds() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

inline double ease_out_cubic(double t) {
    double u = 1.0 - t;
    return 1.0 - u * u * u;
}

// Steeper than cubic: nearly all of the motion happens in the first few
// frames, then it settles. Used for the horizontal "goo" burst.
inline double ease_out_quint(double t) {
    double u = 1.0 - t;
    return 1.0 - u * u * u * u * u;
}

// Direct port of Python's AnimVal: eases `value` toward `target` over
// `duration` seconds using ease_out_cubic, re-based every time set() is
// called (so re-targeting mid-animation is smooth, matching the original).
class AnimVal {
public:
    using EaseFn = double (*)(double);

    explicit AnimVal(double value = 0.0)
        : value_(value), target_(value), start_(value),
          t0_(now_seconds()), duration_(0.25) {}

    // Which easing curve this value uses (default ease_out_cubic, as in Python).
    void setEase(EaseFn fn) { ease_ = fn ? fn : ease_out_cubic; }

    // `delay` holds the value still for that many seconds before the move starts.
    void set(double target, double duration = -1.0, double delay = 0.0) {
        start_ = value_;
        target_ = target;
        t0_ = now_seconds();
        delay_ = delay;
        if (duration >= 0.0) duration_ = duration;
    }

    void snap(double value) {
        value_ = target_ = start_ = value;
        t0_ = now_seconds();
    }

    double update() {
        double t = (now_seconds() - t0_ - delay_) / std::max(duration_, 1e-6);
        if (t >= 1.0) {
            value_ = target_;
        } else {
            value_ = start_ + (target_ - start_) * ease_(std::max(0.0, t));
        }
        return value_;
    }

    double value() const { return value_; }
    double target() const { return target_; }

private:
    double value_, target_, start_, t0_, duration_;
    double delay_ = 0.0;
    EaseFn ease_ = ease_out_cubic;
};

// ---------------------------------------------------------------------
// SpringVal: a real damped spring (F = -k x - c v), the same model as
// SwiftUI's .spring(response:dampingFraction:). Unlike a timed ease it keeps
// its VELOCITY when the target changes mid-flight, so interrupting an
// animation (hover in/out, typing growth, open->close->open) bends smoothly
// instead of restarting -- that continuity is most of the "Apple feel".
//   response = period of the undamped oscillation in seconds (bigger = slower;
//              the bulk of the travel takes roughly response/2)
//   damping  = 1.0 no overshoot (critical); ~0.8 one barely-visible overshoot
class SpringVal {
public:
    explicit SpringVal(double value = 0.0)
        : x_(value), target_(value), t_(now_seconds()) {}

    void setSpring(double response, double damping) {
        omega_ = 6.283185307179586 / std::max(response, 0.02);
        zeta_ = damping;
    }
    // Retarget. Position AND velocity carry over.
    void set(double target, double response, double damping) {
        if (settled()) t_ = now_seconds(); // waking from rest: don't integrate the whole idle gap as one frame
        setSpring(response, damping);
        target_ = target;
    }
    void setMin(double lo) { lo_ = lo; }              // e.g. sizes never go negative

    void snap(double value) { x_ = target_ = value; v_ = 0.0; t_ = now_seconds(); }

    double update() {
        double now = now_seconds();
        double dt = std::min(now - t_, 0.05);          // a stalled frame must not explode the integrator
        t_ = now;
        if (dt <= 0.0) return x_;
        int steps = std::max(1, (int)std::ceil(dt / (1.0 / 480.0)));
        double h = dt / steps;
        double k = omega_ * omega_, c = 2.0 * zeta_ * omega_;
        for (int i = 0; i < steps; ++i) {              // semi-implicit Euler: stable for stiff springs
            v_ += (-k * (x_ - target_) - c * v_) * h;
            x_ += v_ * h;
        }
        if (x_ < lo_) { x_ = lo_; if (v_ < 0) v_ = 0; }
        if (std::fabs(x_ - target_) < 0.02 && std::fabs(v_) < 0.25) { x_ = target_; v_ = 0.0; }
        return x_;
    }

    bool settled() const { return x_ == target_ && v_ == 0.0; }
    double value() const { return x_; }
    double target() const { return target_; }

private:
    double x_, target_, v_ = 0.0, t_;
    double omega_ = 6.283185307179586 / 0.35, zeta_ = 0.85;
    double lo_ = -1e300;
};
