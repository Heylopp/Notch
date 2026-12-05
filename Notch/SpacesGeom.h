#pragma once
// SpacesGeom.h -- the "Spaces" tile (Pull.h Tile::Spaces): pure geometry + selection logic. No Windows, no drawing; unit-tested
// in test_spaces.cpp. Spaces.cpp owns the real windows and feeds these functions; everything it draws or hit-tests comes from here
// so the picture and the clicks can never disagree.
//
// What a Space is
//   A floating black container that GROUPS real windows. Two shapes:
//     COMPACT   a small stack. The members are shown as live thumbnails on a carousel; scroll the wheel (or sweep the cursor
//               across it) to choose one, click it and the container GROWS around that window, which then runs for real.
//     EXPANDED  the container wraps one real window (a tab strip on top to switch). Click off and it shrinks back to the stack.
//   Windows are dragged IN by dropping them on a container and OUT by pulling a card (compact) or the window itself (expanded)
//   past the container's edge.
//
// Coordinates: everything here is in screen pixels unless a name says "client" (relative to the container's top-left).
// `s` is the DPI scale (1.0 = 96 dpi); every constant below is in logical px and multiplied by s.

#include <algorithm>
#include <cmath>

namespace spaces {

struct Rect {
    float l = 0, t = 0, r = 0, b = 0;
    float w() const { return r - l; }
    float h() const { return b - t; }
    float cx() const { return (l + r) * 0.5f; }
    float cy() const { return (t + b) * 0.5f; }
    bool  empty() const { return r <= l || b <= t; }
    bool  contains(float x, float y) const { return x >= l && x < r && y >= t && y < b; }
};
inline Rect makeRect(float l, float t, float w, float h) { return { l, t, l + w, t + h }; }
inline Rect offset(const Rect& a, float dx, float dy) { return { a.l + dx, a.t + dy, a.r + dx, a.b + dy }; }
inline Rect inflate(const Rect& a, float d) { return { a.l - d, a.t - d, a.r + d, a.b + d }; }
inline Rect around(float cx, float cy, float w, float h) { return { cx - w / 2, cy - h / 2, cx + w / 2, cy + h / 2 }; }
inline float lerpf(float a, float b, float t) { return a + (b - a) * t; }
inline Rect lerp(const Rect& a, const Rect& b, float t) { return { lerpf(a.l, b.l, t), lerpf(a.t, b.t, t), lerpf(a.r, b.r, t), lerpf(a.b, b.b, t) }; }
inline Rect intersect(const Rect& a, const Rect& b) {
    Rect o{ std::max(a.l, b.l), std::max(a.t, b.t), std::min(a.r, b.r), std::min(a.b, b.b) };
    if (o.r < o.l) o.r = o.l;
    if (o.b < o.t) o.b = o.t;
    return o;
}
inline float clamp01(float v) { return std::clamp(v, 0.0f, 1.0f); }
inline float smoothstep(float t) { t = clamp01(t); return t * t * (3.0f - 2.0f * t); }

// ---- sizes (logical px) -----------------------------------------------------------------------------------------------
constexpr float COMPACT_W   = 320.0f, COMPACT_H = 226.0f;
constexpr float HDR_C       = 38.0f;     // compact: title strip
constexpr float FOOT_C      = 32.0f;     // compact: dots + hint
constexpr float HDR_E       = 40.0f;     // expanded: tab strip above the window
constexpr float PAD_E       = 8.0f;      // expanded: black margin left / right / below the window
constexpr float RADIUS_C    = 26.0f, RADIUS_E = 18.0f;
constexpr float SIDE_MARGIN = 44.0f;     // compact: the selected card keeps this much black on each side (neighbours peek into it)
constexpr float CARD_GAP    = 10.0f;
constexpr float NEIGH_SCALE = 0.62f;     // a card one step away is this big
constexpr float NEIGH_ALPHA = 0.45f;
constexpr float MIN_INNER_W = 360.0f, MIN_INNER_H = 240.0f;   // an expanded window is never smaller than this
constexpr float WORK_MARGIN = 16.0f;                           // ... nor does the container touch the screen edge
constexpr int   MAX_MEMBERS = 8;
constexpr float SCRUB_LOCK  = 16.0f;     // px of sideways cursor travel before hovering starts choosing again (after a wheel step / entering)

// ---- the chrome (title strip, buttons, tabs, dots) ----------------------------------------------------------------------
struct Chrome {
    Rect header, body, footer;     // client coords
    Rect closeDot;                 // the red dot (hit box, centre = dot centre)
    Rect addBtn;                   // compact: "+" (add the window that was in front)
    Rect collapseBtn;              // expanded: "shrink back to the stack"
};
inline Chrome compactChrome(float W, float H, float s) {
    Chrome c;
    c.header   = { 0, 0, W, HDR_C * s };
    c.body     = { 0, HDR_C * s, W, H - FOOT_C * s };
    c.footer   = { 0, H - FOOT_C * s, W, H };
    c.closeDot = around(22.0f * s, HDR_C * s / 2, 22.0f * s, 22.0f * s);
    c.addBtn   = around(W - 24.0f * s, HDR_C * s / 2, 24.0f * s, 24.0f * s);
    c.collapseBtn = {};
    return c;
}
inline Chrome expandedChrome(float W, float H, float s) {
    Chrome c;
    c.header   = { 0, 0, W, HDR_E * s };
    c.body     = { PAD_E * s, HDR_E * s, W - PAD_E * s, H - PAD_E * s };
    c.footer   = {};
    c.closeDot = around(22.0f * s, HDR_E * s / 2, 22.0f * s, 22.0f * s);
    c.addBtn   = {};
    c.collapseBtn = around(W - 26.0f * s, HDR_E * s / 2, 26.0f * s, 26.0f * s);
    return c;
}
// Tab strip of an expanded container: n equal tabs between the red dot and the collapse button.
inline Rect tabRect(int i, int n, float W, float s) {
    const float l = 44.0f * s, r = W - 46.0f * s;
    const float gap = 4.0f * s, avail = std::max(1.0f, r - l);
    const float tw = std::clamp((avail - gap * (n - 1)) / std::max(1, n), 30.0f * s, 190.0f * s);
    const float total = tw * n + gap * (n - 1);
    const float x0 = l + std::max(0.0f, (avail - total) * 0.5f);      // centred when they do not fill the strip
    return { x0 + i * (tw + gap), 5.0f * s, x0 + i * (tw + gap) + tw, (HDR_E - 5.0f) * s };
}

// ---- fitting a window's picture into a box ------------------------------------------------------------------------------
// Largest rectangle with the source's aspect that fits in `box`, centred.
inline Rect fitAspect(const Rect& box, float srcW, float srcH) {
    if (srcW < 1 || srcH < 1 || box.empty()) return box;
    const float k = std::min(box.w() / srcW, box.h() / srcH);
    return around(box.cx(), box.cy(), srcW * k, srcH * k);
}

// What a thumbnail needs: where to draw (client coords), which part of the source (fractions 0..1), how opaque.
struct Plan {
    bool  visible = false;
    Rect  dest;                    // client coords, already cut to the bounds
    Rect  src;                     // fractions of the source picture (l,t,r,b in 0..1) matching `dest`
    float opacity = 1.0f;
};
// Cut `dest` to `bounds` and return the matching part of the source. Thumbnails are never allowed to rely on the OS to clip.
inline Plan cropToBounds(const Rect& dest, const Rect& bounds, float opacity) {
    Plan p;
    p.opacity = opacity;
    if (dest.empty()) return p;
    const Rect v = intersect(dest, bounds);
    if (v.w() < 3.0f || v.h() < 3.0f) return p;
    p.visible = true;
    p.dest = v;
    p.src = { (v.l - dest.l) / dest.w(), (v.t - dest.t) / dest.h(), (v.r - dest.l) / dest.w(), (v.b - dest.t) / dest.h() };
    return p;
}

// ---- the carousel -----------------------------------------------------------------------------------------------------------
inline float cardScale(float dist)   { return lerpf(1.0f, NEIGH_SCALE, clamp01(dist)); }
inline float cardOpacity(float dist) { return lerpf(1.0f, NEIGH_ALPHA, clamp01(dist)); }

// The box card `i` sits in (before fitting the window's aspect into it), for carousel position `selF` (fractional: it glides).
inline Rect cardBox(int i, float selF, const Rect& body, float s) {
    const float boxW = std::max(40.0f, body.w() - 2.0f * SIDE_MARGIN * s);
    const float boxH = std::max(30.0f, body.h() - 10.0f * s);
    const float d = (float)i - selF, ad = std::fabs(d);
    const float k = cardScale(ad);
    const float step = boxW * 0.5f * (1.0f + NEIGH_SCALE) + CARD_GAP * s;     // centre-to-centre of a card and the one next to it
    return around(body.cx() + d * step, body.cy(), boxW * k, boxH * k);
}

// Plan card `i` of a COMPACT container. `compactBody` = the stack's body area (screen), `client` = the container's rectangle right
// now (screen), ex = 0 (stack) .. 1 (expanded), `inner` = where the selected window sits when expanded (screen).
inline Plan planCard(int i, int sel, float selF, const Rect& compactBody, float srcW, float srcH, float ex,
                     const Rect& inner, const Rect& client, float s) {
    const Rect fitted = fitAspect(cardBox(i, selF, compactBody, s), srcW, srcH);
    const bool isSel = (i == sel);
    const Rect dest = isSel ? lerp(fitted, inner, clamp01(ex)) : fitted;
    const float d = std::fabs((float)i - selF);
    const float op = isSel ? 1.0f : cardOpacity(d) * (1.0f - clamp01(ex));
    const Rect bounds = intersect(lerp(compactBody, client, clamp01(ex)), client);
    Plan p = cropToBounds(dest, bounds, op);
    if (op <= 0.01f) p.visible = false;
    if (p.visible) p.dest = offset(p.dest, -client.l, -client.t);   // to client coords
    return p;
}

// ---- choosing: the wheel and sweeping the cursor ------------------------------------------------------------------------------
// Wheel steps one window at a time. Sweeping the cursor across the stack chooses too, but only once the cursor has really moved
// (SCRUB_LOCK px) since the last wheel step / click / the moment it entered, so a stray touch never throws the choice away.
struct Scrubber {
    int  n = 0, sel = 0;
    bool locked = false;
    float lockX = 0;
    void setCount(int count) { n = count; sel = std::clamp(sel, 0, std::max(0, n - 1)); }
    void lockAt(float x) { locked = true; lockX = x; }
    // dir: +1 = next (wheel down / towards the right), -1 = previous
    bool wheel(int dir, float cursorX) {
        lockAt(cursorX);
        const int ns = std::clamp(sel + dir, 0, std::max(0, n - 1));
        const bool ch = ns != sel; sel = ns; return ch;
    }
    bool hover(float x, float left, float width) {
        if (n <= 1 || width <= 1) return false;
        if (locked) { if (std::fabs(x - lockX) < SCRUB_LOCK) return false; locked = false; }
        const int k = std::clamp((int)std::floor((x - left) / width * (float)n), 0, n - 1);
        const bool ch = k != sel; sel = k; return ch;
    }
};

// ---- expanded size ---------------------------------------------------------------------------------------------------------------
struct Expanded { Rect container, inner; };
// The container that wraps a window whose visible rectangle is `inner` (screen).
inline Expanded wrapInner(const Rect& inner, float s) {
    return { { inner.l - PAD_E * s, inner.t - HDR_E * s, inner.r + PAD_E * s, inner.b + PAD_E * s }, inner };
}
// Where the container goes when the window is opened: the window keeps its own size when it fits the screen (else it is scaled down
// with its aspect kept), is never tiny, and the container is centred on `anchor` (the stack it grew from) and pushed back inside `work`.
inline Expanded expandedFor(float winW, float winH, const Rect& work, float anchorX, float anchorY, float s) {
    const float extraW = 2.0f * PAD_E * s + 2.0f * WORK_MARGIN * s;
    const float extraH = (HDR_E + PAD_E) * s + 2.0f * WORK_MARGIN * s;
    const float maxW = std::max(MIN_INNER_W * s, work.w() - extraW), maxH = std::max(MIN_INNER_H * s, work.h() - extraH);
    float w = std::max(winW, MIN_INNER_W * s), h = std::max(winH, MIN_INNER_H * s);
    const float k = std::min(1.0f, std::min(maxW / w, maxH / h));
    w *= k; h *= k;
    const float cw = w + 2.0f * PAD_E * s, ch = h + (HDR_E + PAD_E) * s;
    float l = anchorX - cw / 2, t = anchorY - ch / 2;
    l = std::clamp(l, work.l + WORK_MARGIN * s, std::max(work.l + WORK_MARGIN * s, work.r - WORK_MARGIN * s - cw));
    t = std::clamp(t, work.t + WORK_MARGIN * s, std::max(work.t + WORK_MARGIN * s, work.b - WORK_MARGIN * s - ch));
    Expanded e;
    e.container = { l, t, l + cw, t + ch };
    e.inner = { l + PAD_E * s, t + HDR_E * s, l + PAD_E * s + w, t + HDR_E * s + h };
    return e;
}
// The stack: centred on (cx, cy), kept inside the work area.
inline Rect compactFor(float cx, float cy, const Rect& work, float s) {
    const float w = COMPACT_W * s, h = COMPACT_H * s;
    float l = cx - w / 2, t = cy - h / 2;
    l = std::clamp(l, work.l + 8.0f * s, std::max(work.l + 8.0f * s, work.r - 8.0f * s - w));
    t = std::clamp(t, work.t + 8.0f * s, std::max(work.t + 8.0f * s, work.b - 8.0f * s - h));
    return { l, t, l + w, t + h };
}

// The container's corner radius while it grows out of a circle (g 0..1) and expands (ex 0..1).
inline float radiusFor(float g, float ex, float circleR, float s) {
    const float full = lerpf(RADIUS_C, RADIUS_E, clamp01(ex)) * s;
    return lerpf(circleR, full, clamp01(g));
}

} // namespace spaces
