#pragma once
// ChromeGeom.h -- the platform-free maths behind WindowChrome (the "Mac-style windows" skin).
// No Windows / Direct2D / GDI+ in here, so test_chrome_geom.cpp can check it on any machine.
//
//   * squirclePolygon(): the outline of a rectangle with continuous (squircle) corners, flattened to a polygon.
//     WindowChrome turns it into a window region, so a foreign window is clipped to a squircle.
//   * lightsLayout() / dotAt(): where the three traffic-light dots sit (LEFT-aligned, macOS style) inside the plate overlay,
//     and which one a click lands on. (dotLayout() = the old centred layout, kept for the tests.)
//   * gutterWidth() / plateHeight() / gutterNudge() / lShapePolygon(): the "gutter" layout. The window's own frame is shifted right
//     by the gutter; the lights sit on a plate in the freed space left of the title bar; the window's right-hand `gutter` pixels
//     (which hold the native min / max / close buttons) are cut off, i.e. pushed out of the picture.
//   * isStandardCaption(): does the window have a system-drawn title bar or an app-drawn one (Chrome, Electron, Office ...)?
//     (decides how tall the plate under the lights is)
//   * clusterButtons() / modeColor(): how many native caption buttons to assume, and the bar's colour out of a few samples.

#include "Squircle.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <vector>

namespace chromegeom {

struct Pt { float x, y; };

// A squircle::Sink that flattens the curves into straight segments.
struct PolySink {
    std::vector<Pt> pts;
    int curveSteps = 10;                                  // segments per bezier
    float arcStepRad = 0.12f;                             // max angle per arc segment

    void begin(float x, float y) { pts.clear(); pts.push_back({ x, y }); }
    void line(float x, float y) { pts.push_back({ x, y }); }
    void bezier(float x1, float y1, float x2, float y2, float x3, float y3) {
        if (pts.empty()) return;
        const Pt p0 = pts.back();
        for (int i = 1; i <= curveSteps; ++i) {
            const float t = (float)i / (float)curveSteps, u = 1.0f - t;
            const float a = u * u * u, b = 3 * u * u * t, c = 3 * u * t * t, d = t * t * t;
            pts.push_back({ a * p0.x + b * x1 + c * x2 + d * x3, a * p0.y + b * y1 + c * y2 + d * y3 });
        }
    }
    // Clockwise (screen space, y down) circular arc of `radius` from the current point to (x, y); always the short way round.
    void arc(float x, float y, float radius) {
        if (pts.empty()) return;
        const Pt p0 = pts.back();
        const float dx = x - p0.x, dy = y - p0.y, chord = std::sqrt(dx * dx + dy * dy);
        if (chord < 1e-4f || radius < 1e-4f) { pts.push_back({ x, y }); return; }
        const float half = chord / 2.0f;
        const float d = std::sqrt(std::max(0.0f, radius * radius - half * half));
        const float vx = dx / chord, vy = dy / chord;
        const float cx = (p0.x + x) / 2.0f + d * (-vy), cy = (p0.y + y) / 2.0f + d * vx;   // the centre lies to the right of the travel direction
        const float a0 = std::atan2(p0.y - cy, p0.x - cx);
        float sweep = std::atan2(y - cy, x - cx) - a0;
        if (sweep < 0.0f) sweep += 6.28318530718f;
        const int n = std::max(1, (int)std::ceil(sweep / arcStepRad));
        for (int i = 1; i <= n; ++i) {
            const float a = a0 + sweep * (float)i / (float)n;
            pts.push_back({ cx + radius * std::cos(a), cy + radius * std::sin(a) });
        }
    }
    void close() {}
};

// The rect [l,t,r,b] with squircle corners, clockwise, as a polygon (the last point is not repeated).
inline std::vector<Pt> squirclePolygon(float l, float t, float r, float b, float radius, float smoothing = 0.6f) {
    PolySink s;
    squircle::trace(s, l, t, r, b, radius, smoothing);
    if (s.pts.size() > 1) {                              // trace() ends back on its start point
        const Pt a = s.pts.front(), z = s.pts.back();
        if (std::fabs(a.x - z.x) < 0.01f && std::fabs(a.y - z.y) < 0.01f) s.pts.pop_back();
    }
    return s.pts;
}

// ---- the three dots ---------------------------------------------------------------------------------------------------
// Dot 0 = close (red), 1 = minimise (yellow), 2 = maximise / restore (green). The cluster is centred in a w x h box.
struct DotLayout {
    float cx[3] = { 0, 0, 0 };
    float cy = 0;
    float radius = 6.0f;
    float pitch = 20.0f;      // centre to centre
};

inline DotLayout dotLayout(int w, int h, float scale) {
    DotLayout d;
    d.radius = 6.0f * scale;
    d.pitch = 20.0f * scale;                              // 12px dots, 8px apart (macOS)
    const float mid = (float)w / 2.0f;
    d.cx[0] = mid - d.pitch; d.cx[1] = mid; d.cx[2] = mid + d.pitch;
    d.cy = (float)h / 2.0f;
    return d;
}

// Which dot a point lands on (-1 = none). The hit zones touch, so there is no dead gap between two dots.
inline int dotAt(const DotLayout& d, float x, float y) {
    if (y < 0.0f || y > d.cy * 2.0f) return -1;
    for (int i = 0; i < 3; ++i)
        if (std::fabs(x - d.cx[i]) <= d.pitch / 2.0f) return i;
    return -1;
}


// ---- left-aligned traffic lights (the real layout) -----------------------------------------------------------------------
// Centres at 20 / 42 / 64 px (14 px dots, 8 px apart) from the window's left edge, vertically centred in a bar `barH` tall.
inline DotLayout lightsLayout(int barH, float scale) {
    DotLayout d;
    d.radius = 7.0f * scale;                              // 14 px dots (the old 12 px ones read as too small)
    d.pitch = 22.0f * scale;                              // 8 px apart
    d.cx[0] = 20.0f * scale; d.cx[1] = d.cx[0] + d.pitch; d.cx[2] = d.cx[1] + d.pitch;
    d.cy = (float)barH / 2.0f;
    return d;
}
// The interactive pill that holds the lights (everything in it belongs to the plate overlay and swallows clicks).
inline float lightsWidth(float scale) { return 80.0f * scale; }

// ---- which kind of title bar -----------------------------------------------------------------------------------------------
// capH = (top of the client area / menu bar) - (top of the visible frame). A system-drawn caption is ~30 px at 100 %;
// an app that draws its own title bar extends its client area to the top, so capH is ~0.
inline bool isStandardCaption(int capH, float scale) {
    return (float)capH >= 18.0f * scale && (float)capH <= 96.0f * scale;
}

// How many native caption buttons to assume when nothing better is known (style bits): close always, + minimise + maximise.
inline int clusterButtons(bool sysMenu, bool minBox, bool maxBox) {
    if (!sysMenu) return 0;
    return 1 + (minBox ? 1 : 0) + (maxBox ? 1 : 0);
}
inline float nativeButtonWidth(float scale) { return 46.0f * scale; }   // Windows 10 / 11 caption button

// A window with NO caption style bits (Discord, Slack, VS Code, Spotify, Chrome in app mode ... = frameless, the app draws its own
// min / max / close in HTML or XAML) says nothing about its buttons through the style bits, and often answers WM_NCHITTEST with
// HTCLIENT over them too, so they cannot be measured. They must still be hidden: assume the usual three-button cluster.
// (A captioned window without WS_SYSMENU really has no buttons: 0.)
inline int assumedButtons(bool captioned, bool sysMenu, bool minBox, bool maxBox) {
    if (!captioned) return 3;
    return clusterButtons(sysMenu, minBox, maxBox);
}

// Slack added to the width that is cut off: the cluster's left edge is only known to a pixel or two, and the hover background of
// the left-most button reaches a little further than its glyph. Without it a sliver of the minimise button stays visible.
inline int hideMargin(float scale) { return std::max(4, (int)std::lround(6.0f * scale)); }

// The width to cut for a cluster whose left edge is `hideSpan` px from the frame's right edge (0 = nothing to hide).
inline int hideSpanWithMargin(int hideSpan, float scale) { return hideSpan > 0 ? hideSpan + hideMargin(scale) : 0; }

// The cut at the right end of a FRAMELESS app (no WS_CAPTION: Discord, Slack, VS Code ...) is never narrower than three standard buttons,
// whatever was measured (its buttons are HTML; a measurement can come out a few px short and leave a piece of the minimise button).
inline int frameCutFloor(bool captioned, float scale) { return captioned ? 0 : (int)std::lround(3.0f * 46.0f * scale); }
inline int cutSpan(int measured, bool captioned, float scale) {
    int m = std::max(std::max(0, measured), frameCutFloor(captioned, scale));
    if (m <= 0) return 0;
    return m + hideMargin(scale) + (captioned ? 0 : std::max(4, (int)std::lround(8.0f * scale)));
}
// Click mapping: the picture of the title bar is drawn `gut` px right of the real pixels, so a point on the picture is the real
// window's point `gut` px further left. `barX/barY` = client coordinates in the bar overlay, `barLeft/barTop` = its screen position.
struct Pt2i { int x, y; };
inline Pt2i pictureToReal(int barLeft, int barTop, int barX, int barY, int gut) { return { barLeft + barX - gut, barTop + barY }; }
inline bool onPlate(int x, int gut) { return x < gut; }

// ---- right-aligned lights on the cover over the native buttons --------------------------------------------------------------
// The cover hides the native min / max / close buttons; the three lights (red, yellow, green, left to right as on a Mac) sit on it,
// right-aligned with a 14 px margin, vertically centred in `barH`. dotAt() works on this layout unchanged.
inline DotLayout lightsLayoutRight(int capW, int barH, float scale) {
    DotLayout d;
    d.radius = 7.0f * scale;
    d.pitch = 22.0f * scale;
    d.cx[2] = (float)capW - 14.0f * scale - d.radius;
    d.cx[1] = d.cx[2] - d.pitch; d.cx[0] = d.cx[1] - d.pitch;
    d.cy = (float)barH / 2.0f;
    return d;
}
// The least width the cover needs for the three lights: 12 px left pad + 3 x 14 px dots + 2 x 8 px gaps + 14 px right margin.
inline int lightsClusterWidth(float scale) { return (int)std::lround((12.0f + 42.0f + 16.0f + 14.0f) * scale); }
// How tall the cover is: exactly as tall as the native buttons (their bottom edge relative to the frame's top, + 2 px of slack so no
// hover background peeks out under it) when that is a believable button height; else the title bar's height.
inline int coverHeight(bool haveCluster, int clusterBottomRel, int fallback, float scale) {
    if (haveCluster && (float)clusterBottomRel >= 16.0f * scale && (float)clusterBottomRel <= 80.0f * scale)
        return clusterBottomRel + std::max(1, (int)std::lround(2.0f * scale));
    return fallback;
}

// The colour that occurs most often among the samples (0x00BBGGRR as GetPixel returns it). Ties: the first one seen.
inline uint32_t modeColor(const std::vector<uint32_t>& c) {
    uint32_t best = 0; int bestN = 0;
    for (size_t i = 0; i < c.size(); ++i) {
        int n = 0;
        for (size_t j = 0; j < c.size(); ++j) if (c[j] == c[i]) ++n;
        if (n > bestN) { bestN = n; best = c[i]; }
    }
    return best;
}

inline float luminance(uint8_t r, uint8_t g, uint8_t b) { return (0.299f * r + 0.587f * g + 0.114f * b) / 255.0f; }


// ---- the gutter -------------------------------------------------------------------------------------------------------------
// How far the window is pushed to the right of the lights' plate (= how much of its right-hand side is cut off). It has to cover
// the lights (lightsWidth) AND hide every native caption button: `hideSpan` = frame right edge - left edge of the native cluster.
inline int gutterWidth(float scale, int hideSpan) {
    return (int)std::lround(std::max(lightsWidth(scale), (float)std::max(0, hideSpan)));
}

// How far the plate reaches to the RIGHT over the window's own left-most pixel column(s): hides the 1 px DWM border / anti-aliased
// edge that would otherwise show as a seam between the plate and the title bar.
inline int plateOverlap(float scale) { return std::max(3, (int)std::lround(3.0f * scale)); }

// Height of the plate that carries the lights: the title bar's height (a system caption: its measured height; an app-drawn bar:
// the bottom of the native buttons; else 32 px), kept between 28 and 56 px at 100 %.
inline int plateHeight(bool standard, int capH, int clusterBottomRel, float scale) {
    float h = 32.0f * scale;
    if (standard && capH > 0) h = (float)capH;
    else if (!standard && clusterBottomRel > 0) h = (float)clusterBottomRel;
    return (int)std::lround(std::clamp(h, 28.0f * scale, 56.0f * scale));
}

// How far a window has to move to the right so that its gutter is on screen and its cut-off right-hand side hangs past the edge
// of the work area (0 = fine where it is). Two cases:
//   * the gutter (frame left - gutter) would be left of the work area: move so that frame left = work left + gutter;
//   * the frame's right edge TOUCHES the work area's right edge (maximised, snapped right): move so that it overhangs by `gutter`,
//     so what is cut off really is "past the edge" and the visible part ends exactly at the edge.
// A window sitting somewhere in the middle of the screen is never moved. `tol` = slack in px (edge detection only).
inline int gutterNudge(int frLeft, int frRight, int workLeft, int workRight, int gutter, int tol) {
    if (gutter <= 0) return 0;
    int dx = 0;
    if (frLeft < workLeft + gutter - tol) dx = workLeft + gutter - frLeft;
    const int rightAfter = frRight + dx;
    if (std::abs(rightAfter - workRight) <= tol) dx = std::max(dx, workRight + gutter - frRight);
    return dx;
}

// ---- the layout without a cut --------------------------------------------------------------------------------------------
// The window is NOT cut (SetWindowRgn on Chromium / Electron / DirectComposition windows leaves a ghost strip, a shadow and half
// the native buttons behind). Instead the footprint the window had stays the same: the plate (`gutter` px wide) takes the left
// part of it, the window's frame is made `gutter` px narrower FROM THE LEFT (its right edge stays), and a cover in the title
// bar's colour sits over the native caption buttons at the frame's top-right corner.

// How far the window's LEFT edge must move right so that the plate (frame left - gutter) lies inside the work area (0 = it does).
inline int plateFit(int frLeft, int workLeft, int gutter, int tol) {
    if (gutter <= 0) return 0;
    const int need = workLeft + gutter - frLeft;
    return need > tol ? need : 0;
}

// Is a window `visibleW` px wide still usable after losing `take` px from its left edge? (else it is moved instead of narrowed)
inline bool canNarrow(int visibleW, int take, float scale) { return take >= 0 && (float)(visibleW - take) >= 240.0f * scale; }

// The new window rectangle (x, y, w, h) when its left edge moves right by `dx` (dx < 0: it grows to the left). Right edge, top and
// height stay.
struct WinRect { int x, y, w, h; };
inline WinRect narrowFromLeft(int x, int y, int w, int h, int dx) { return { x + dx, y, w - dx, h }; }

// The height of an app-drawn title bar, from one column of pixels (0xRRGGBB, row 0 = the frame's top row) read just left of the
// native buttons: the row where the colour stops being the bar's colour. 0 = no clear edge (use a default).
inline int titleBarHeight(const std::vector<uint32_t>& col, float scale) {
    const int n = (int)col.size();
    if (n < 12) return 0;
    const uint32_t ref = col[2];
    auto differs = [&](uint32_t c) {
        const int dr = std::abs((int)((c >> 16) & 0xFF) - (int)((ref >> 16) & 0xFF));
        const int dg = std::abs((int)((c >> 8) & 0xFF) - (int)((ref >> 8) & 0xFF));
        const int db = std::abs((int)(c & 0xFF) - (int)(ref & 0xFF));
        return std::max(dr, std::max(dg, db)) > 10;
    };
    for (int i = 6; i + 1 < n; ++i)
        if (differs(col[(size_t)i]) && differs(col[(size_t)i + 1])) return (float)i >= 16.0f * scale ? i : 0;
    return 0;
}

// ---- measuring an app-drawn title bar from the window's OWN hit-test answers --------------------------------------------------
// A frameless / custom-drawn window (Discord, Brave, VS Code, Slack ...) tells WM_NCHITTEST which part is its draggable title bar
// (HTCAPTION). That is a structural answer, so unlike the old pixel-colour guess it does not change with the theme, with hover, or
// with whether the window is active, and it is exact for THIS window at THIS DPI (nothing is a constant). `hit(x, y)` returns the
// window's answer for a screen point (any value <= HT_FAILED = the window did not answer). All distances are in pixels.
constexpr int HT_CLIENT = 1, HT_CAPTION = 2, HT_FAILED = -1000;

// The height of the draggable bar at column x, measured down from `top` (the frame's top row): the first caption answer must come
// within `skipMax` px (the resize border answers HTTOP first), then the bar runs until the answer changes. The edge is refined to
// one pixel. 0 = this column is not in the bar / the bar never ended within maxH (= not a title bar); -1 = the window did not answer.
template <class HitFn>
inline int dragBarHeight(HitFn hit, int x, int top, int skipMax, int maxH, int step) {
    step = std::max(1, step);
    int first = -1;
    for (int dy = 0; dy <= skipMax; ++dy) {
        const int h = hit(x, top + dy);
        if (h <= HT_FAILED) return -1;
        if (h == HT_CAPTION) { first = dy; break; }
    }
    if (first < 0) return 0;
    int lastCap = first, y = first, firstNon = -1;
    while (y < maxH) {
        y = std::min(maxH, y + step);
        const int h = hit(x, top + y);
        if (h <= HT_FAILED) return -1;
        if (h == HT_CAPTION) lastCap = y; else { firstNon = y; break; }
    }
    if (firstNon < 0) return 0;                                        // still caption at maxH: the whole top is "draggable", so it says nothing about a bar
    int lo = lastCap, hi = firstNon;
    while (hi - lo > 1) {
        const int mid = (lo + hi) / 2;
        const int h = hit(x, top + mid);
        if (h <= HT_FAILED) return -1;
        if (h == HT_CAPTION) lo = mid; else hi = mid;
    }
    return lo + 1;
}

// The width of the no-drag block at the right end of the bar (= the min / max / close buttons that are HTML, so the window
// answers HTCLIENT over them), measured on row y from `right` (one past the frame's last column) inwards. The block ends where a
// draggable gap of at least `minRun` px begins. 0 = there is no such block (the right end is draggable), or the scan ran out of
// room (maxW) = unusable; -1 = the window did not answer.
template <class HitFn>
inline int noDragWidthAtRight(HitFn hit, int right, int y, int maxW, int step, int minRun) {
    step = std::max(1, step); minRun = std::max(1, minRun);
    int first = hit(right - 1, y);
    if (first <= HT_FAILED) return -1;
    if (first == HT_CAPTION) return 0;
    for (int k = step; k <= maxW; k += step) {
        const int x = right - 1 - k;
        const int h = hit(x, y);
        if (h <= HT_FAILED) return -1;
        if (h != HT_CAPTION) continue;
        const int h2 = hit(x - minRun, y);                              // a real gap, not a one-pixel hole between two buttons
        if (h2 <= HT_FAILED) return -1;
        if (h2 != HT_CAPTION) continue;
        int lo = x, hi = x + step;                                       // caption at lo, not at hi: find the edge
        while (hi - lo > 1) {
            const int mid = (lo + hi) / 2;
            const int hm = hit(mid, y);
            if (hm <= HT_FAILED) return -1;
            if (hm == HT_CAPTION) lo = mid; else hi = mid;
        }
        return right - hi;                                               // hi = first column of the block
    }
    return 0;
}

// Is a measured title-bar height believable? (kept between 20 and 64 px at 100 %)
inline bool plausibleBarH(int h, float scale) { return (float)h >= 20.0f * scale && (float)h <= 64.0f * scale; }
// Is a measured button-block width believable? (one button's worth up to a bit more than three)
inline bool plausibleClusterW(int w, float scale) { return (float)w >= 40.0f * scale && (float)w <= 220.0f * scale; }

// The outline (clockwise, last point not repeated) of the whole thing: a plate [l, t, l+plateW, t+plateH] stuck to the left of a
// window body [l+plateW, t, r, b]. Every convex corner is a squircle corner; the inner corner where the plate meets the body's
// left edge is sharp, and the body's top-left corner is not a corner at all (the plate runs into it).
inline std::vector<Pt> lShapePolygon(float l, float t, float r, float b, float plateW, float plateH, float radius, float smoothing = 0.6f) {
    if (plateW < 1.0f || plateH < 1.0f || plateH >= b - t - 1.0f || r - (l + plateW) < 1.0f) return squirclePolygon(l, t, r, b, radius, smoothing);
    PolySink s;
    smoothing = std::clamp(smoothing, 0.0f, 1.0f);
    // one convex corner at (cx, cy): ex = direction of arrival, ey = direction of departure (a clockwise turn); budget = the longest
    // run the corner may take along an edge (half the shorter of the two edges)
    auto corner = [&](float cx, float cy, float exx, float exy, float eyx, float eyy, float budget) {
        const float rad = std::clamp(radius, 0.0f, budget);
        if (rad < 0.01f) { s.line(cx, cy); return; }
        const squircle::CornerParams cp = squircle::cornerParams(rad, smoothing, budget);
        const float sx = cx - exx * cp.p, sy = cy - exy * cp.p;
        auto P = [&](float u, float v, float& X, float& Y) { X = sx + exx * u + eyx * v; Y = sy + exy * u + eyy * v; };
        float x1, y1, x2, y2, x3, y3;
        s.line(sx, sy);
        P(cp.a, 0, x1, y1); P(cp.a + cp.b, 0, x2, y2); P(cp.a + cp.b + cp.c, cp.d, x3, y3);
        s.bezier(x1, y1, x2, y2, x3, y3);
        const float ux = cp.a + cp.b + cp.c, uy = cp.d;
        float ax, ay;
        P(ux + cp.arcLen, uy + cp.arcLen, ax, ay);
        s.arc(ax, ay, cp.radius);
        const float ex0 = ux + cp.arcLen, ey0 = uy + cp.arcLen;
        P(ex0 + cp.d, ey0 + cp.c, x1, y1);
        P(ex0 + cp.d, ey0 + cp.b + cp.c, x2, y2);
        P(ex0 + cp.d, ey0 + cp.a + cp.b + cp.c, x3, y3);
        s.bezier(x1, y1, x2, y2, x3, y3);
    };
    const float bx = l + plateW, W = r - l, H = b - t, bodyW = r - bx, lowH = b - (t + plateH);
    s.begin((l + r) / 2.0f, t);
    corner(r,  t,           1,  0,  0,  1, std::min(W, H) / 2.0f);                 // body, top right
    corner(r,  b,           0,  1, -1,  0, std::min(H, bodyW) / 2.0f);             // body, bottom right
    corner(bx, b,          -1,  0,  0, -1, std::min(bodyW, lowH) / 2.0f);          // body, bottom left
    s.line(bx, t + plateH);                                                         // the inner corner: sharp
    corner(l,  t + plateH, -1,  0,  0, -1, std::min(plateW, plateH) / 2.0f);       // plate, bottom left
    corner(l,  t,           0, -1,  1,  0, std::min(plateH, W) / 2.0f);            // plate, top left
    return s.pts;
}

// 5-tap median per colour channel over a row of 0x??RRGGBB pixels. Removes the odd pixel (an icon edge, a speck of text) from a
// colour row that is meant to be flat, but keeps every real edge. Output alpha byte = 0xFF.
inline std::vector<uint32_t> medianRow(const std::vector<uint32_t>& in) {
    const int n = (int)in.size();
    std::vector<uint32_t> out(in.size());
    for (int i = 0; i < n; ++i) {
        uint32_t res = 0;
        for (int sh = 0; sh <= 16; sh += 8) {
            uint8_t v[5]; int k = 0;
            for (int d = -2; d <= 2; ++d) v[k++] = (uint8_t)((in[(size_t)std::clamp(i + d, 0, n - 1)] >> sh) & 0xFFu);
            std::sort(v, v + 5);
            res |= (uint32_t)v[2] << sh;
        }
        out[(size_t)i] = res | 0xFF000000u;
    }
    return out;
}

// Premultiplied-alpha blend of an opaque colour (0x??RRGGBB) by coverage a (0..255): 0xAARRGGBB, premultiplied.
inline uint32_t premul(uint32_t rgb, uint32_t a) {
    if (a >= 255) return 0xFF000000u | (rgb & 0xFFFFFFu);
    const uint32_t r = ((rgb >> 16) & 0xFF) * a / 255, g = ((rgb >> 8) & 0xFF) * a / 255, b = (rgb & 0xFF) * a / 255;
    return (a << 24) | (r << 16) | (g << 8) | b;
}

} // namespace chromegeom
