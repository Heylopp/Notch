#pragma once
// Squircle.h -- "continuous corner" rounded rectangles (the iOS / Figma kind).
//
// A normal rounded rectangle joins a straight edge to a circular arc: the curvature jumps from 0 to
// 1/r at the join, and the eye reads that as a slightly "stuck on" corner. A squircle eases the
// curvature in over a longer run (the corner starts up to (1+smoothing)*r before the corner point),
// so the edge flows into the corner. That is the whole difference, and it is very visible on
// small shapes like icons and buttons.
//
// Math: the corner recipe used by Figma's "corner smoothing" (0.6 = Apple's look). Each corner is
// bezier -> circular arc -> bezier. Written against a tiny Sink interface so this header has no
// Windows / Direct2D dependency and tests/test_squircle.cpp can check it on any machine:
//
//   struct Sink {
//     void begin(float x, float y);
//     void line(float x, float y);
//     void bezier(float x1, float y1, float x2, float y2, float x3, float y3);
//     void arc(float x, float y, float radius);   // clockwise (screen space, y down), small arc
//     void close();
//   };

#include <algorithm>
#include <cmath>

namespace squircle {

struct CornerParams { float a, b, c, d, p, arcLen, radius; };

// radius / smoothing already clamped by the caller. `budget` = the longest run a corner may use
// along one edge (half the shorter side).
inline CornerParams cornerParams(float radius, float smoothing, float budget) {
    constexpr float kPi = 3.14159265358979f;
    auto rad = [](float deg) { return deg * kPi / 180.0f; };
    float p = (1.0f + smoothing) * radius;
    if (p > budget) {                                   // not enough room: reduce the smoothing, not the size
        smoothing = std::max(0.0f, budget / radius - 1.0f);
        p = std::min(p, budget);
    }
    const float arcMeasure = 90.0f * (1.0f - smoothing);
    const float arcLen     = std::sin(rad(arcMeasure / 2.0f)) * radius * std::sqrt(2.0f);
    const float alpha      = (90.0f - arcMeasure) / 2.0f;
    const float p3p4       = radius * std::tan(rad(alpha / 2.0f));
    const float beta       = 45.0f * smoothing;
    const float c          = p3p4 * std::cos(rad(beta));
    const float d          = c * std::tan(rad(beta));
    const float b          = (p - arcLen - c - d) / 3.0f;
    const float a          = 2.0f * b;
    return { a, b, c, d, p, arcLen, radius };
}

// Traces the outline of the rect [l,t,r,b] clockwise. radius <= 0 gives a plain rectangle.
template <class Sink>
void trace(Sink& s, float l, float t, float r, float b, float radius, float smoothing = 0.6f) {
    const float w = r - l, h = b - t;
    if (w <= 0.0f || h <= 0.0f) return;
    const float budget = std::min(w, h) / 2.0f;
    radius = std::clamp(radius, 0.0f, budget);
    if (radius < 0.01f) {
        s.begin(l, t); s.line(r, t); s.line(r, b); s.line(l, b); s.close();
        return;
    }
    smoothing = std::clamp(smoothing, 0.0f, 1.0f);
    const CornerParams cp = cornerParams(radius, smoothing, budget);

    // One corner at point C. ex = direction we arrive travelling along the first edge, ey = the
    // direction we leave along the second edge (a 90-degree clockwise turn, so the arc is always
    // clockwise). Local (u,v) -> C - ex*p + ex*u + ey*v.
    auto corner = [&](float cx, float cy, float exx, float exy, float eyx, float eyy) {
        const float sx = cx - exx * cp.p, sy = cy - exy * cp.p;
        auto P = [&](float u, float v, float& X, float& Y) { X = sx + exx * u + eyx * v; Y = sy + exy * u + eyy * v; };
        float x1, y1, x2, y2, x3, y3;
        s.line(sx, sy);
        // edge -> arc
        P(cp.a, 0, x1, y1); P(cp.a + cp.b, 0, x2, y2); P(cp.a + cp.b + cp.c, cp.d, x3, y3);
        s.bezier(x1, y1, x2, y2, x3, y3);
        // circular part
        const float ux = cp.a + cp.b + cp.c, uy = cp.d;
        float ax, ay;
        P(ux + cp.arcLen, uy + cp.arcLen, ax, ay);
        s.arc(ax, ay, cp.radius);
        // arc -> next edge
        const float ex0 = ux + cp.arcLen, ey0 = uy + cp.arcLen;
        P(ex0 + cp.d, ey0 + cp.c, x1, y1);
        P(ex0 + cp.d, ey0 + cp.b + cp.c, x2, y2);
        P(ex0 + cp.d, ey0 + cp.a + cp.b + cp.c, x3, y3);
        s.bezier(x1, y1, x2, y2, x3, y3);
    };

    s.begin(l + cp.p, t);                    // end of the top-left corner = start of the top edge
    corner(r, t,  1, 0,  0, 1);              // top-right
    corner(r, b,  0, 1, -1, 0);              // bottom-right
    corner(l, b, -1, 0,  0, -1);             // bottom-left
    corner(l, t,  0, -1, 1, 0);              // top-left (ends back at the start)
    s.close();
}

} // namespace squircle
