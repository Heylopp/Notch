#pragma once
// Pull.h -- the "pull the notch down" gesture. Pure logic (no Windows, no drawing), unit-tested in test_pull.cpp.
// Overlay feeds it press / move / release; Renderer draws the View it produces.
//
// ONE gesture, TWO possible outcomes, decided "behind the scenes":
//
//   STORAGE   the tray opens under your hand (Overlay: the notch widens and drops). Pull on and it resists like a rubber
//             band (overstretch). Let go past TRAY_AT and it stays open.
//   SELECTOR  the notch itself narrows into a bulb that is drawn OUT of the edge on a liquid neck, lets go, and becomes the
//             selector circle (scroll tiles left/right while holding, release to commit). Let go before the pinch and the
//             bulb retraces into the notch: cancelled.
//
// How it is decided (how Apple's fluid interfaces handle one gesture with several meanings: evaluate every reading in
// PARALLEL from the first movement, treat velocity as evidence, never hard-cut between behaviours, resolve smoothly):
//   * WHERE you pressed on the notch is the main evidence: the middle reads as the selector, the outer edges as storage,
//     in between it is ambiguous (ZONE_CENTER / ZONE_EDGE, as a fraction of the notch's half-width).
//   * HOW FAST you start to pull is the tie-breaker (slow, deliberate = selector; a quick flick = storage), and counts
//     for most in the ambiguous middle zone, little at the extremes -- a press dead centre stays a selector even when flicked.
//   * The evidence gathers continuously over the first LOCK_D px of pull, then LOCKS so the gesture can never flip
//     half-way. The decision drives a smoothed blend `intent` (0 storage .. 1 selector), so nothing ever jumps: until it is
//     sure, the notch simply stays itself and stretches down; the tray only widens by (1 - intent), the bulb only forms by
//     intent. The two outcomes never grow into each other.
//
// DIRECT MANIPULATION: every size / position here is a pure function of the (lightly filtered) pull distance and the intent.
// No spring chases your hand while you hold: stop pulling and it stops, pull back and it retraces the same path (the pinch
// has a little hysteresis). Only after you let go before the pinch does anything spring (it retraces into the notch).

#include <algorithm>
#include <cmath>

namespace pull {

constexpr float DRAG_START   = 6.0f;     // px of travel before a press becomes a drag
constexpr float TRAY_AT      = 46.0f;    // storage: pull distance that arms / opens the tray

// ---- intent -----------------------------------------------------------------------------------------------------------
constexpr float ZONE_CENTER  = 0.28f;    // |press x| (fraction of the notch's half-width) below this: the selector's ground
constexpr float ZONE_EDGE    = 0.62f;    // ... above this: storage's ground; in between: speed decides
constexpr float SLOW_SPEED   = 260.0f;   // px/s: at or below, a pull reads as deliberate (selector)
constexpr float FAST_SPEED   = 900.0f;   // px/s: at or above, a flick (storage)
constexpr float LOCK_D       = 36.0f;    // the decision is final after this much pull

// ---- selector: the notch narrows into a bulb, is drawn out of the edge, lets go -----------------------------------------
constexpr float SHRINK_FROM  = 6.0f;     // the notch starts narrowing / growing into the bulb here ...
constexpr float SHRINK_TO    = 80.0f;    // ... and is circle-sized here. Smaller span = faster.
constexpr float LIFT_FROM    = 52.0f;    // the bulb starts leaving the edge
constexpr float LIFT_SPAN    = 80.0f;    // pull distance over which the body eases from the edge to the cursor
constexpr float FOLLOW_ABOVE = 60.0f;    // the circle's centre rides this far above the cursor once it follows it
constexpr float PRESS_Y      = 15.0f;    // typical height of the press on the notch (px below the edge)
constexpr float L_PINCH      = 46.0f;    // neck length at which it lets go. Smaller = it disconnects sooner / closer
constexpr float L_REATTACH   = 34.0f;    // pulled back to this neck length: it joins again (hysteresis)
constexpr float THREAD_W     = 2.0f;     // half-width of the neck right before it lets go
constexpr float STRETCH_MAX  = 0.14f;    // how much the bulb elongates like a drop while the neck is long

// ---- storage: past the open tray it resists like a rubber band ----------------------------------------------------------
constexpr float OVER_FROM    = 100.0f;   // the tray is open by now; further pull stretches it
constexpr float OVER_MAX     = 26.0f;    // ... by at most this many px
constexpr float OVER_L       = 40.0f;    // ... with a growing resistance (1 - e^(-x/L))

constexpr float HOLD_RESP    = 0.05f;    // s: light, critically damped filter on the pull distance (no overshoot, ever)
constexpr float MAX_D        = 560.0f;   // never carry the body out of the overlay window
constexpr float TILE_STEP    = 84.0f;    // px of horizontal travel per tile
constexpr float ISLAND_R     = 34.0f;    // radius of the selector circle
constexpr int   TILE_COUNT   = 4;

enum class Tile { Settings = 0, Terminal, Apps, Spaces };   // Apps replaced "Split view": the launcher for the programs built into this exe
inline const wchar_t* tileName(int i) {
    switch (i) { case 0: return L"Settings"; case 1: return L"Terminal"; case 2: return L"Apps"; default: return L"Spaces"; }
}

enum class Outcome { None, Click, SpringBack, OpenTray, Commit };

inline float smoothstep01(float t) { t = std::clamp(t, 0.0f, 1.0f); return t * t * (3.0f - 2.0f * t); }

// Damped spring. Either set k / c directly, or tune() it the SwiftUI way (response seconds, damping fraction).
struct Spring {
    float pos = 0, vel = 0, target = 0;
    float k = 380.0f, c = 24.0f;      // stiffness, damping (zeta ~ 0.62)
    void tune(float response, float zeta) {
        const float w = 6.2831853f / std::max(response, 0.03f);
        k = w * w; c = 2.0f * zeta * w;
    }
    void step(float dt) {
        dt = std::min(dt, 1.0f / 30.0f);           // a stalled frame must not blow the integration up
        const int n = 8; const float h = dt / n;
        for (int i = 0; i < n; ++i) { vel += (k * (target - pos) - c * vel) * h; pos += vel * h; }
    }
    bool settled(float eps = 0.05f) const { return std::fabs(pos - target) < eps && std::fabs(vel) < eps * 4; }
    void snap(float v) { pos = target = v; vel = 0; }
};

// What the renderer needs for one frame.
struct View {
    bool  active = false;        // anything to draw / animate
    bool  trayArmed = false;
    bool  holding = false;       // the button is still down
    bool  leaving = false;       // the notch has started turning into the bulb / circle: Renderer draws it itself
    bool  pinched = false;       // the neck has let go
    float intent = 0;            // 0 = storage .. 1 = selector (smoothed; never jumps)
    float shrink = 0;            // 0 = the notch .. 1 = circle-sized (linear in the pull, scaled by intent; bodyOf eases it)
    float lam = 0;               // 0 = hanging at the edge .. 1 = following the cursor
    float cyFollow = 0;          // px below the edge: the circle's centre once it follows the cursor
    float stretch = 0;           // 0..STRETCH_MAX: the bulb elongates like a drop while the neck is long
    float stub = 0;              // px: the bulb the edge keeps after the pinch (springs back into the edge)
    float islandLean = 0;        // px the body leans sideways toward the cursor
    float selF = 1;              // fractional tile index (carousel position)
    int   sel = 1;
};

// Where the body is and how it is shaped right now (fullW/H/R = the notch's size at this moment).
// The width shrinks GEOMETRICALLY (the same ratio per pull px, so it narrows at an even visual rate); the height follows
// more slowly, so the shape passes through a clear ellipse on its way to a circle.
struct Body { float w = 0, h = 0, r = 0, cy = 0; };   // cy = centre, px below the screen edge (top = cy - h/2)
inline float shrinkEase(float e) { return smoothstep01(e); }
inline Body bodyOf(const View& v, float fullW, float fullH, float fullR) {
    const float e  = shrinkEase(std::clamp(v.shrink, 0.0f, 1.0f));
    const float cw = 2.0f * ISLAND_R * (1.0f - 0.5f * v.stretch);   // the circle, stretched like a drop (volume-ish)
    const float ch = 2.0f * ISLAND_R * (1.0f + v.stretch);
    Body b;
    b.w = (fullW > cw + 0.5f) ? fullW * std::pow(cw / fullW, e) : fullW + (cw - fullW) * e;
    b.h = fullH + (ch - fullH) * e;
    b.r = std::min(fullR + (ISLAND_R - fullR) * e, std::min(b.w, b.h) / 2.0f);
    b.cy = b.h * 0.5f + std::max(0.0f, v.cyFollow - b.h * 0.5f) * v.lam;   // never above the edge
    return b;
}

inline float shrinkOf(float df, float intent) { return intent * std::clamp((df - SHRINK_FROM) / (SHRINK_TO - SHRINK_FROM), 0.0f, 1.0f); }
inline float lamOf(float df, float intent)    { return intent * smoothstep01((df - LIFT_FROM) / LIFT_SPAN); }
// Neck length (= the body's top below the edge) for a pull distance, for a circle-sized body. Exact once the shrink is
// done, which it is before the neck gets long.
inline float neckLength(float df, float intent, float pillH) {
    const float e = shrinkEase(shrinkOf(df, intent));
    const float h = pillH + (2.0f * ISLAND_R - pillH) * e;
    return lamOf(df, intent) * std::max(0.0f, df + PRESS_Y - FOLLOW_ABOVE - h * 0.5f);
}
// 0 = the neck is as wide as the body .. 1 = a thread
inline float neckStretch(float bt) { return std::clamp(bt / L_PINCH, 0.0f, 1.0f); }

class Gesture {
public:
    void setPillH(float h) { pillH_ = h; }                // the closed (hover) notch's height

    // x = screen x of the press; centreX / halfW = the notch's centre and half-width right now (where on it you pressed
    // is the main evidence for what you mean).
    void press(float x, float y, float centreX, float halfW) {
        reset();
        pressed_ = true; x0_ = x; y0_ = y; lastX_ = x; lastY_ = y;
        const float u = std::fabs(x - centreX) / std::max(halfW, 1.0f);
        posTerm_ = 1.0f - 2.0f * smoothstep01((u - ZONE_CENTER) / (ZONE_EDGE - ZONE_CENTER));   // +1 centre .. -1 edge
        E_ = posTerm_;
        s_.snap(intentFromEvidence(E_));
    }
    void press(float x, float y) { press(x, y, x, 100.0f); }   // (tests / callers that don't know the notch: dead centre)

    bool pressed() const { return pressed_; }
    bool dragging() const { return dragging_; }
    bool detached() const { return detached_; }
    int  selected() const { return sel_; }
    float distance() const { return (pressed_ && dragging_) ? d_ : 0.0f; }   // px pulled down so far
    float intent() const { return s_.pos; }                                  // 0 storage .. 1 selector, smoothed
    bool  wantsStorage() const { return !(locked_ ? lockedSel_ : E_ >= 0.0f); }
    // storage: how far the open tray is stretched past its size (rubber band), px
    float over() const {
        const float df = std::clamp(df_.pos, 0.0f, MAX_D);
        return OVER_MAX * (1.0f - std::exp(-std::max(0.0f, df - OVER_FROM) / OVER_L)) * (1.0f - s_.pos);
    }

    void move(float x, float y) {
        if (!pressed_) return;
        const float dx = x - x0_, dy = y - y0_;
        lastX_ = x; lastY_ = y;
        if (!dragging_) {
            if (dx * dx + dy * dy < DRAG_START * DRAG_START) return;
            dragging_ = true;
        }
        d_ = std::max(0.0f, dy);                       // only downward travel pulls
        updateSel();
    }

    // Button released. The gesture ends; the view keeps animating (retracing into the notch) until tick() settles it.
    Outcome release() {
        if (!pressed_) return Outcome::None;
        pressed_ = false;
        const bool selMode = locked_ ? lockedSel_ : E_ >= 0.0f;
        Outcome o;
        if (!dragging_)                       o = Outcome::Click;
        else if (detached_)                   o = Outcome::Commit;
        else if (!selMode && d_ >= TRAY_AT)   o = Outcome::OpenTray;
        else                                  o = Outcome::SpringBack;
        finished_ = o;
        dragging_ = false;
        if (o == Outcome::Commit) { df_.target = df_.pos; df_.vel = 0.0f; }          // frozen exactly where you let go
        else { detached_ = false; df_.target = 0.0f; df_.tune(0.30f, 0.82f); }       // retrace into the notch
        d_ = 0;
        return o;
    }

    void cancel() {
        if (!pressed_) return;
        pressed_ = false; dragging_ = false; detached_ = false; d_ = 0;
        df_.target = 0.0f; df_.tune(0.30f, 0.82f);
    }

    // Overlay takes over the pill's size when the tray opens. (Kept for the call sites.)
    void handOff() {}

    void tick(float dt) {
        const bool held = pressed_ && dragging_;
        const float sdt = std::min(dt, 1.0f / 30.0f);

        // ---- intent: gather evidence continuously, lock after LOCK_D, smooth the result ----
        if (pressed_ && !locked_) {
            if (dragging_) dragTime_ += sdt;
            const float dist = std::hypot(lastX_ - x0_, lastY_ - y0_);
            const float moved = std::max(0.0f, dist - DRAG_START);
            const float v = moved / std::max(dragTime_, 0.02f);
            const float conf = dragging_ ? smoothstep01(moved / 12.0f) : 0.0f;               // a speed needs a few px to mean anything
            const float vTerm = 1.0f - 2.0f * std::clamp(std::log(std::max(v, 1.0f) / SLOW_SPEED) / std::log(FAST_SPEED / SLOW_SPEED), 0.0f, 1.0f);
            E_ = posTerm_ + vTerm * conf * (0.25f + 0.9f * (1.0f - std::fabs(posTerm_)));    // speed counts most where position is unsure
            if (dragging_ && dist >= LOCK_D) { locked_ = true; lockedSel_ = E_ >= 0.0f; }
        }
        if (pressed_) {
            s_.target = locked_ ? (lockedSel_ ? 1.0f : 0.0f) : intentFromEvidence(E_);
            s_.tune(locked_ ? 0.07f : 0.10f, 1.0f);        // a touch slower while it is still weighing the evidence
        }
        s_.step(sdt);
        s_.pos = std::clamp(s_.pos, 0.0f, 1.0f);
        if (std::fabs(s_.pos - s_.target) < 0.002f && std::fabs(s_.vel) < 0.05f) s_.snap(s_.target);   // settle to a clean 0 / 1

        // ---- the pull distance, lightly filtered ----
        if (held) { df_.target = std::min(d_, MAX_D); df_.tune(HOLD_RESP, 1.0f); }   // critically damped: it cannot overshoot
        df_.step(dt);
        if (df_.pos < 0.0f) { df_.pos = 0.0f; if (df_.vel < 0.0f) df_.vel = 0.0f; }

        // ---- the neck lets go / joins again -- decided on the neck's length, with hysteresis ----
        if (held) {
            const float bt = neckLength(df_.pos, s_.pos, pillH_);
            if (!detached_ && bt >= L_PINCH) {
                detached_ = true; anchorX_ = lastX_; sel_ = 1; selTarget_ = 1.0f; selF_.snap(1.0f);
                stub_.pos = std::max(8.0f, bt * 0.5f); stub_.vel = 0.0f; stub_.target = 0.0f;
            } else if (detached_ && bt < L_REATTACH) {
                detached_ = false;
            }
            updateSel();
        }

        // sideways lean toward the cursor (a critically damped glide, no wobble)
        const float lam = lamOf(df_.pos, s_.pos);
        lean_.target = held ? std::clamp((lastX_ - x0_) * 0.12f, -22.0f, 22.0f) * lam : 0.0f;
        lean_.tune(0.07f, 1.0f); lean_.step(dt);

        // the edge's bulb after the pinch: springs back into the edge
        stub_.target = 0.0f; stub_.tune(0.22f, 0.62f); stub_.step(dt);
        if (stub_.pos < 0.0f) { stub_.pos = 0.0f; if (stub_.vel < 0.0f) stub_.vel = 0.0f; }
        if (stub_.pos < 0.3f && std::fabs(stub_.vel) < 6.0f) stub_.snap(0.0f);

        selF_.target = detached_ ? selTarget_ : float(sel_);
        selF_.k = 420.0f; selF_.c = 36.0f;
        selF_.step(dt);
    }

    // Overlay calls this once it has consumed a Commit, so the body stops being drawn. (The bulb keeps springing back.)
    void clearFinished() {
        finished_ = Outcome::None; detached_ = false;
        df_.snap(0.0f); lean_.snap(0.0f);
    }

    View view() const {
        View v;
        const float df = std::clamp(df_.pos, 0.0f, MAX_D);
        const bool commit = finished_ == Outcome::Commit;
        v.holding = pressed_ && dragging_;
        v.trayArmed = pressed_ && dragging_ && d_ >= TRAY_AT && wantsStorage();
        v.intent = s_.pos;
        v.shrink = shrinkOf(df, s_.pos);
        v.lam = lamOf(df, s_.pos);
        v.cyFollow = df + PRESS_Y - FOLLOW_ABOVE;
        const float bt = neckLength(df, s_.pos, pillH_);
        v.stretch = STRETCH_MAX * smoothstep01(bt / L_PINCH) * (1.0f - smoothstep01((bt - L_PINCH) / 24.0f));
        v.pinched = detached_ || commit;
        v.islandLean = lean_.pos;
        v.stub = std::max(0.0f, stub_.pos);
        v.selF = selF_.pos; v.sel = sel_;
        v.leaving = v.shrink > 0.002f || v.stub > 0.4f;
        v.active = (pressed_ && dragging_) || !df_.settled() || !lean_.settled() || !stub_.settled() || !s_.settled() || commit || v.leaving;
        return v;
    }

private:
    static float intentFromEvidence(float E) { return smoothstep01(0.5f + 0.5f * std::clamp(E * 1.3f, -1.0f, 1.0f)); }
    void updateSel() {
        if (!detached_) return;
        selTarget_ = std::clamp(1.0f + (lastX_ - anchorX_) / TILE_STEP, 0.0f, float(TILE_COUNT - 1));
        sel_ = std::clamp(int(std::lround(selTarget_)), 0, TILE_COUNT - 1);
    }
    void reset() {
        dragging_ = false; detached_ = false; d_ = 0; sel_ = 1; selTarget_ = 1.0f;
        locked_ = false; lockedSel_ = false; dragTime_ = 0.0f; posTerm_ = 1.0f; E_ = 1.0f;
        finished_ = Outcome::None; selF_.snap(1.0f); df_.snap(0.0f); lean_.snap(0.0f);
    }
    bool pressed_ = false, dragging_ = false, detached_ = false, locked_ = false, lockedSel_ = false;
    float x0_ = 0, y0_ = 0, d_ = 0, anchorX_ = 0, lastX_ = 0, lastY_ = 0, selTarget_ = 1.0f, pillH_ = 30.0f;
    float posTerm_ = 1.0f, E_ = 1.0f, dragTime_ = 0.0f;
    int sel_ = 1;
    Outcome finished_ = Outcome::None;
    Spring df_, lean_, stub_, selF_, s_;  // df_ = the pull distance, lightly filtered; s_ = the intent blend
};

// The popup the circle turns into when you let go on a tile (stub for now: title + glyph).
struct BubbleView {
    float t = 0;          // 0 = the circle .. 1 = full popup
    float cx = 0, cy = 0; // window coords: centre of the circle it grew from
    int   tile = 0;
};
constexpr float BUBBLE_W = 640.0f, BUBBLE_H = 410.0f;

// ---- the balloon: how every popup grows out of the circle you let go of -------------------------------------------------
// Three shapes, all concentric:
//   outer = the whole thing; its edge is a black OUTLINE of constant thickness `wall` (the same at t = 0, mid-flight and when open)
//   face  = outer inset by `wall`: everything inside the outline. At t = 0 it is the tile's picture (the glass lens).
//   core  = the popup's content: born as a point at the centre and inflated like a balloon; it pushes the picture out of the way,
//           so the picture ends up as a thinning ring around the core (`shell` thick) and finally gone: core == face.
// The shape stays a perfect CIRCLE for the first part of the growth, then the long side stretches and the corners tighten into the
// popup's corner radius. t is the spring and may overshoot 1 a little: the balloon swells a hair past its size and settles back.
constexpr float BALLOON_WALL       = 2.0f;     // the black outline (px): constant for the whole transition
constexpr float BALLOON_STRETCH_AT = 0.20f;    // before this the shape is a circle
constexpr float BALLOON_SHELL_END  = 0.60f;    // the core has filled the face by this t
struct BalloonRect { float l = 0, t = 0, r = 0, b = 0, rad = 0; float w() const { return r - l; } float h() const { return b - t; } };
struct Balloon {
    BalloonRect outer, face, core;
    bool hasFace = false, hasCore = false;
    float shell = 0;              // face edge -> core edge (0 once the content has filled the popup)
    float circle = 0;             // diameter of the circle the tile's picture is drawn in (the face's short side)
    float contentScale = 1;
};
inline Balloon balloonOf(float t, float fromX, float fromY, float fromW, float fromH,
                         float toX, float toY, float toW, float toH, float toR, float wall = BALLOON_WALL) {
    const float tc = std::clamp(t, 0.0f, 1.0f);
    const float m  = std::min(toW, toH);                                   // the circle phase grows to the popup's short side
    const float st = smoothstep01((t - BALLOON_STRETCH_AT) / (1.0f - BALLOON_STRETCH_AT));
    const float w = fromW + (m - fromW) * t + (toW - m) * st;
    const float h = fromH + (m - fromH) * t + (toH - m) * st;
    const float cx = fromX + (toX - fromX) * tc, cy = fromY + (toY - fromY) * tc;
    Balloon o;
    o.outer = { cx - w / 2, cy - h / 2, cx + w / 2, cy + h / 2, 0 };
    const float circ = std::min(w, h) / 2.0f;
    o.outer.rad = std::min(circ + (toR - circ) * smoothstep01((t - 0.55f) / 0.45f), circ);
    auto inset = [&](float d) {
        BalloonRect r{ o.outer.l + d, o.outer.t + d, o.outer.r - d, o.outer.b - d, 0 };
        r.rad = std::max(0.0f, std::min(o.outer.rad - d, std::min(r.w(), r.h()) / 2.0f));
        return r;
    };
    o.hasFace = (w - 2 * wall) > 0.5f && (h - 2 * wall) > 0.5f;
    if (o.hasFace) o.face = inset(wall);
    o.circle = std::max(0.0f, std::min(w, h) - 2 * wall);
    const float skin = std::max(std::min(fromW, fromH) / 2.0f, wall);       // t = 0: the core is a point
    o.shell = wall + (skin - wall) * (1.0f - smoothstep01(t / BALLOON_SHELL_END));
    o.hasCore = (w - 2 * o.shell) > 0.5f && (h - 2 * o.shell) > 0.5f;
    if (o.hasCore) o.core = inset(o.shell);
    o.shell -= wall;                                                        // measured from the face, not from the outline
    o.contentScale = 0.88f + 0.12f * smoothstep01(t);                      // the content swells a little with the balloon
    return o;
}

// ---- the Settings popup (tile 0): a sidebar of sections on the left, the open section's page on the right ----------------
// Geometry only, shared by the renderer (drawing) and Overlay (hit-testing) so the two can never disagree.
// (bx, by) = the popup's centre in window coords once it is fully open.
enum class SettingsPage { General = 0, Notch = 1, MissionControl = 2, Tray = 3, Handoff = 4, Developer = 5 };
constexpr int   SETTINGS_PAGES      = 6;        // Developer is only listed while Developer mode is on (settingsPageCount)
inline int settingsPageCount(bool developer) { return developer ? SETTINGS_PAGES : SETTINGS_PAGES - 1; }
enum class McRow { Enable = 0, Hotkey = 1, Windows = 2, Screens = 3 };
constexpr int   MC_ROWS             = 4;
// General page: the "Mac-style windows" master switch, and its two parts (traffic-light buttons, squircle corners)
// ... and "Developer mode", which adds the Developer page to the sidebar.
enum class GenRow { MacWindows = 0, MacButtons = 1, MacSquircle = 2, DevMode = 3 };
constexpr int   GEN_ROWS            = 4;

constexpr float SETTINGS_HEADER_H   = 58.0f;    // title strip: also the obvious place to grab the popup and drag it
constexpr float SETTINGS_PAD        = 18.0f;    // right margin of the page
constexpr float SIDEBAR_PAD         = 12.0f;    // gap between the popup's left edge and the sidebar items
constexpr float SIDEBAR_W           = 160.0f;
constexpr float SIDEBAR_TOP         = 70.0f;    // first sidebar item's top, from the popup's top edge
constexpr float SIDEBAR_ITEM_H      = 40.0f;
constexpr float SIDEBAR_ITEM_GAP    = 4.0f;
constexpr float CONTENT_GAP         = 16.0f;    // between the sidebar and the page
constexpr float PAGE_TITLE_TOP      = 66.0f;    // page title, from the popup's top edge
constexpr float PAGE_CARD_TOP       = 106.0f;   // the grouped card of rows
constexpr float MC_ROW_H            = 62.0f;
constexpr float SWITCH_W = 46.0f, SWITCH_H = 26.0f;
constexpr float HK_BTN_W = 70.0f, HK_PILL_W = 140.0f, HK_CTRL_H = 28.0f;
constexpr float SEG_W = 84.0f;                              // one half of a two-way segmented control

struct Box {
    float l = 0, t = 0, r = 0, b = 0;
    bool contains(float x, float y) const { return x >= l && x < r && y >= t && y < b; }
};
inline Box bubbleBox(float bx, float by) {
    return { bx - BUBBLE_W / 2, by - BUBBLE_H / 2, bx + BUBBLE_W / 2, by + BUBBLE_H / 2 };
}
inline Box sidebarItemBox(float bx, float by, int i) {
    const Box b = bubbleBox(bx, by);
    const float t = b.t + SIDEBAR_TOP + (float)i * (SIDEBAR_ITEM_H + SIDEBAR_ITEM_GAP);
    return { b.l + SIDEBAR_PAD, t, b.l + SIDEBAR_PAD + SIDEBAR_W, t + SIDEBAR_ITEM_H };
}
// The page area to the right of the sidebar.
inline Box pageBox(float bx, float by) {
    const Box b = bubbleBox(bx, by);
    return { b.l + SIDEBAR_PAD + SIDEBAR_W + CONTENT_GAP, b.t + SETTINGS_HEADER_H, b.r - SETTINGS_PAD, b.b - 40.0f };
}
inline Box genCardBox(float bx, float by) {                 // General page: the grouped card of switch rows
    const Box b = bubbleBox(bx, by), p = pageBox(bx, by);
    return { p.l, b.t + PAGE_CARD_TOP, p.r, b.t + PAGE_CARD_TOP + (float)GEN_ROWS * MC_ROW_H };
}
inline Box genRowBox(float bx, float by, int i) {
    const Box c = genCardBox(bx, by);
    return { c.l, c.t + (float)i * MC_ROW_H, c.r, c.t + (float)(i + 1) * MC_ROW_H };
}
inline Box genSwitchBox(float bx, float by, int i) {
    const Box row = genRowBox(bx, by, i);
    const float cy = (row.t + row.b) / 2;
    return { row.r - 14.0f - SWITCH_W, cy - SWITCH_H / 2, row.r - 14.0f, cy + SWITCH_H / 2 };
}
inline Box mcCardBox(float bx, float by) {
    const Box b = bubbleBox(bx, by), p = pageBox(bx, by);
    return { p.l, b.t + PAGE_CARD_TOP, p.r, b.t + PAGE_CARD_TOP + (float)MC_ROWS * MC_ROW_H };
}
inline Box mcRowBox(float bx, float by, int i) {
    const Box c = mcCardBox(bx, by);
    return { c.l, c.t + (float)i * MC_ROW_H, c.r, c.t + (float)(i + 1) * MC_ROW_H };
}
inline Box settingsSwitchBox(float bx, float by) {          // row Enable
    const Box row = mcRowBox(bx, by, (int)McRow::Enable);
    const float cy = (row.t + row.b) / 2;
    return { row.r - 14.0f - SWITCH_W, cy - SWITCH_H / 2, row.r - 14.0f, cy + SWITCH_H / 2 };
}
inline Box hotkeyButtonBox(float bx, float by) {            // row Hotkey: "Change" / "Cancel"
    const Box row = mcRowBox(bx, by, (int)McRow::Hotkey);
    const float cy = (row.t + row.b) / 2;
    return { row.r - 14.0f - HK_BTN_W, cy - HK_CTRL_H / 2, row.r - 14.0f, cy + HK_CTRL_H / 2 };
}
inline Box hotkeyPillBox(float bx, float by) {              // row Hotkey: the key-cap showing the current combination
    const Box btn = hotkeyButtonBox(bx, by);
    return { btn.l - 8.0f - HK_PILL_W, btn.t, btn.l - 8.0f, btn.b };
}
// A two-way segmented control on the right of a row (idx 0 = left half, 1 = right half): "Which windows", "Which screens".
inline Box segmentBox(float bx, float by, int row, int idx) {
    const Box r = mcRowBox(bx, by, row);
    const float cy = (r.t + r.b) / 2;
    const float right = r.r - 14.0f - (float)(1 - idx) * SEG_W;
    return { right - SEG_W, cy - HK_CTRL_H / 2, right, cy + HK_CTRL_H / 2 };
}
// Notch page: row 0 = shape (Notch | Island segmented control = segmentBox row 0), row 1 = width (- | + = segmentBox row 1)
constexpr int   NOTCH_ROWS = 2, NOTCH_W_MIN = 70, NOTCH_W_MAX = 130, NOTCH_W_STEP = 5;
inline Box notchRowBox(float bx, float by, int i) { return mcRowBox(bx, by, i); }
inline Box closeButtonBox(float bx, float by) {             // the red dot at the title strip's left corner (centre = box centre)
    const Box b = bubbleBox(bx, by);
    return { b.l + 20.0f, b.t + 23.0f, b.l + 42.0f, b.t + 45.0f };
}
constexpr float CLOSE_DOT_R = 6.5f;
// The Settings popup lives in a window of its own: the popup plus a margin for its soft shadow.
constexpr float SETTINGS_WIN_MARGIN = 28.0f;
constexpr int   SETTINGS_WIN_W = (int)(BUBBLE_W + 2 * SETTINGS_WIN_MARGIN);
constexpr int   SETTINGS_WIN_H = (int)(BUBBLE_H + 2 * SETTINGS_WIN_MARGIN);
inline const wchar_t* settingsPageName(int i) {
    return i == (int)SettingsPage::General ? L"General" : i == (int)SettingsPage::Notch ? L"Notch" : i == (int)SettingsPage::Tray ? L"Tray" : i == (int)SettingsPage::Handoff ? L"Handoff" :
           i == (int)SettingsPage::Developer ? L"Developer" : L"Mission Control";
}

// ---- the Handoff page: the pinch switch + preview, and the optional NFC-tag guide (3 steps) ---------------------------------
constexpr int   HO_ROWS = 2;                                 // 0 = "Screen pinch" switch, 1 = "Preview" button
constexpr float HO_ROW_H = 54.0f;
constexpr int   HO_STEPS = 3;
constexpr float HO_ART_SIDE = 150.0f;                         // the picture panel on the right of a guide step
inline Box hoCardBox(float bx, float by) {
    const Box b = bubbleBox(bx, by), p = pageBox(bx, by);
    return { p.l, b.t + PAGE_CARD_TOP, p.r, b.t + PAGE_CARD_TOP + (float)HO_ROWS * HO_ROW_H };
}
inline Box hoRowBox(float bx, float by, int i) {
    const Box c = hoCardBox(bx, by);
    return { c.l, c.t + (float)i * HO_ROW_H, c.r, c.t + (float)(i + 1) * HO_ROW_H };
}
inline Box hoSwitchBox(float bx, float by) {
    const Box row = hoRowBox(bx, by, 0); const float cy = (row.t + row.b) / 2;
    return { row.r - 14.0f - SWITCH_W, cy - SWITCH_H / 2, row.r - 14.0f, cy + SWITCH_H / 2 };
}
inline Box hoPreviewBox(float bx, float by) {
    const Box row = hoRowBox(bx, by, 1); const float cy = (row.t + row.b) / 2;
    return { row.r - 14.0f - 84.0f, cy - HK_CTRL_H / 2, row.r - 14.0f, cy + HK_CTRL_H / 2 };
}
inline Box hoPromoBox(float bx, float by) {                  // overview: the "NFC tag" card under the two rows
    const Box c = hoCardBox(bx, by);
    return { c.l, c.b + 12.0f, c.r, c.b + 12.0f + 118.0f };
}
inline Box hoStartBox(float bx, float by) {
    const Box pr = hoPromoBox(bx, by);
    return { pr.r - 14.0f - 104.0f, pr.b - 12.0f - HK_CTRL_H, pr.r - 14.0f, pr.b - 12.0f };
}
inline Box hoWizBox(float bx, float by) {                    // the guide: one tall card
    const Box c = hoCardBox(bx, by);
    return { c.l, c.t, c.r, c.t + 232.0f };
}
inline Box hoArtBox(float bx, float by) {
    const Box w = hoWizBox(bx, by);
    return { w.r - 14.0f - HO_ART_SIDE, w.t + 38.0f, w.r - 14.0f, w.t + 38.0f + HO_ART_SIDE };
}
inline Box hoBackBox(float bx, float by) {
    const Box w = hoWizBox(bx, by);
    return { w.l + 14.0f, w.b - 12.0f - HK_CTRL_H, w.l + 14.0f + 70.0f, w.b - 12.0f };
}
inline Box hoNextBox(float bx, float by) {
    const Box w = hoWizBox(bx, by);
    return { w.r - 14.0f - 84.0f, w.b - 12.0f - HK_CTRL_H, w.r - 14.0f, w.b - 12.0f };
}

// ---- the Tray page: folder, shortcut, share this tray, connect to another tray ------------------------------------------
enum class TrayRow { Folder = 0, Hotkey = 1, Share = 2, Address = 3, Code = 4 };
constexpr int   TRAY_ROWS   = 5;
constexpr float TRAY_ROW_H  = 52.0f;
constexpr float TRAY_BTN_W  = 64.0f;                         // small text buttons (Open / Change / Connect)
constexpr float TRAY_FIELD_W = 150.0f;                       // the address field
constexpr float TRAY_CODE_W  = 92.0f;                        // the code field
inline Box trayCardBox(float bx, float by) {
    const Box b = bubbleBox(bx, by), p = pageBox(bx, by);
    return { p.l, b.t + PAGE_CARD_TOP, p.r, b.t + PAGE_CARD_TOP + (float)TRAY_ROWS * TRAY_ROW_H };
}
inline Box trayRowBox(float bx, float by, int i) {
    const Box c = trayCardBox(bx, by);
    return { c.l, c.t + (float)i * TRAY_ROW_H, c.r, c.t + (float)(i + 1) * TRAY_ROW_H };
}
inline Box trayCtl(float bx, float by, int row, float rightInset, float w) {   // a control w wide, rightInset from the row's right edge
    const Box r = trayRowBox(bx, by, row);
    const float cy = (r.t + r.b) / 2;
    return { r.r - rightInset - w, cy - HK_CTRL_H / 2, r.r - rightInset, cy + HK_CTRL_H / 2 };
}
inline Box trayChangeBox(float bx, float by)   { return trayCtl(bx, by, (int)TrayRow::Folder, 14.0f, TRAY_BTN_W + 8.0f); }          // "Change"
inline Box trayOpenBox(float bx, float by)     { const Box c = trayChangeBox(bx, by); return { c.l - 6.0f - TRAY_BTN_W, c.t, c.l - 6.0f, c.b }; }   // "Open"
inline Box trayHotkeyButtonBox(float bx, float by) { return trayCtl(bx, by, (int)TrayRow::Hotkey, 14.0f, HK_BTN_W); }
inline Box trayHotkeyPillBox(float bx, float by)   { const Box b = trayHotkeyButtonBox(bx, by); return { b.l - 8.0f - HK_PILL_W, b.t, b.l - 8.0f, b.b }; }
inline Box trayShareSwitchBox(float bx, float by) {
    const Box row = trayRowBox(bx, by, (int)TrayRow::Share);
    const float cy = (row.t + row.b) / 2;
    return { row.r - 14.0f - SWITCH_W, cy - SWITCH_H / 2, row.r - 14.0f, cy + SWITCH_H / 2 };
}
inline Box trayAddressFieldBox(float bx, float by) { return trayCtl(bx, by, (int)TrayRow::Address, 14.0f, TRAY_FIELD_W); }
inline Box trayCodeFieldBox(float bx, float by) {
    const Box b = trayCtl(bx, by, (int)TrayRow::Code, 14.0f + HK_BTN_W + 22.0f + 8.0f, TRAY_CODE_W);   // left of the Connect button
    return b;
}
inline Box trayConnectBox(float bx, float by) { return trayCtl(bx, by, (int)TrayRow::Code, 14.0f, HK_BTN_W + 22.0f); }   // "Connect" / "Disconnect"

// ---- the Developer page (only with Developer mode on): the Claude backend ---------------------------------------------------
//   row 0: "Claude backend" switch      row 1: the account (status + Link / Unlink / Cancel)      row 2: "Remember conversation" switch
enum class DevRow { Backend = 0, Account = 1, Remember = 2 };
constexpr int   DEV_ROWS    = 3;
constexpr float DEV_ROW_H   = 58.0f;
constexpr float DEV_BTN_W   = 78.0f;
inline Box devCardBox(float bx, float by) {
    const Box b = bubbleBox(bx, by), p = pageBox(bx, by);
    return { p.l, b.t + PAGE_CARD_TOP, p.r, b.t + PAGE_CARD_TOP + (float)DEV_ROWS * DEV_ROW_H };
}
inline Box devRowBox(float bx, float by, int i) {
    const Box c = devCardBox(bx, by);
    return { c.l, c.t + (float)i * DEV_ROW_H, c.r, c.t + (float)(i + 1) * DEV_ROW_H };
}
inline Box devSwitchBox(float bx, float by, int row) {      // rows Backend / Remember
    const Box r = devRowBox(bx, by, row); const float cy = (r.t + r.b) / 2;
    return { r.r - 14.0f - SWITCH_W, cy - SWITCH_H / 2, r.r - 14.0f, cy + SWITCH_H / 2 };
}
inline Box devButtonBox(float bx, float by) {               // row Account: "Link" / "Unlink" / "Cancel"
    const Box r = devRowBox(bx, by, (int)DevRow::Account); const float cy = (r.t + r.b) / 2;
    return { r.r - 14.0f - DEV_BTN_W, cy - HK_CTRL_H / 2, r.r - 14.0f, cy + HK_CTRL_H / 2 };
}
inline Box devNoteBox(float bx, float by) {                 // the small print under the card
    const Box c = devCardBox(bx, by);
    return { c.l + 4.0f, c.b + 10.0f, c.r - 4.0f, c.b + 58.0f };
}

} // namespace pull
