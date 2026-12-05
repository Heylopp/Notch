// g++ -std=c++20 -Wall -Wextra test_chrome_geom.cpp -o test_chrome_geom && ./test_chrome_geom
#include "ChromeGeom.h"
#include <cstdio>
using namespace chromegeom;
static int fails = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++fails; } } while (0)

static float area(const std::vector<Pt>& p) {            // shoelace; positive = clockwise on a y-down screen
    float a = 0;
    for (size_t i = 0; i < p.size(); ++i) { const Pt& u = p[i]; const Pt& v = p[(i + 1) % p.size()]; a += u.x * v.y - v.x * u.y; }
    return a / 2.0f;
}

int main() {
    const float L = 10, T = 20, R = 810, B = 620;         // an 800 x 600 window
    for (float radius : { 8.0f, 12.0f, 24.0f }) {
        const auto p = squirclePolygon(L, T, R, B, radius);
        CHECK(p.size() > 40);
        float minx = 1e9f, miny = 1e9f, maxx = -1e9f, maxy = -1e9f;
        for (const Pt& q : p) { minx = std::min(minx, q.x); miny = std::min(miny, q.y); maxx = std::max(maxx, q.x); maxy = std::max(maxy, q.y); }
        CHECK(std::fabs(minx - L) < 0.01f && std::fabs(maxx - R) < 0.01f && std::fabs(miny - T) < 0.01f && std::fabs(maxy - B) < 0.01f);   // fills the rect exactly
        const float full = (R - L) * (B - T), a = area(p);
        CHECK(a > 0);                                     // clockwise
        const float cut = full - a;                       // what the four corners removed
        CHECK(cut > 0 && cut < 4.0f * (1.6f * radius) * (1.6f * radius));   // a corner never removes more than its (1+smoothing)*r square
        // a squircle corner cuts away MORE than a plain circular corner of the same radius (4 * (1 - pi/4) * r^2)
        CHECK(cut > 4.0f * (1.0f - 3.14159265f / 4.0f) * radius * radius);
        // the four corners are mirror images of each other
        float cx = 0, cy = 0; for (const Pt& q : p) { cx += q.x; cy += q.y; }
        cx /= (float)p.size(); cy /= (float)p.size();
        CHECK(std::fabs(cx - (L + R) / 2) < 3.0f && std::fabs(cy - (T + B) / 2) < 3.0f);
        // no corner point is left sticking out: the very corner of the rect is NOT inside the outline
        bool tip = false; for (const Pt& q : p) if (std::fabs(q.x - L) < 0.5f && std::fabs(q.y - T) < 0.5f) tip = true;
        CHECK(!tip);
        // consecutive points are never far apart on the curves (no skipped arc)
        for (size_t i = 0; i < p.size(); ++i) {
            const Pt& u = p[i]; const Pt& v = p[(i + 1) % p.size()];
            const bool onEdge = (std::fabs(u.x - v.x) < 0.01f || std::fabs(u.y - v.y) < 0.01f);
            if (!onEdge) CHECK(std::hypot(u.x - v.x, u.y - v.y) < radius);
        }
    }
    { const auto p = squirclePolygon(0, 0, 100, 4, 30);   // tiny: radius is clamped, still a sane polygon
      CHECK(p.size() >= 4); for (const Pt& q : p) CHECK(q.x >= -0.01f && q.x <= 100.01f && q.y >= -0.01f && q.y <= 4.01f); }
    { const auto p = squirclePolygon(0, 0, 100, 100, 0);  // radius 0 = plain rect
      CHECK(p.size() == 4); CHECK(std::fabs(area(p) - 10000.0f) < 0.01f); }

    // ---- dots ----
    for (float sc : { 1.0f, 1.5f, 2.0f }) {
        const int w = (int)(138 * sc), h = (int)(32 * sc);
        const DotLayout d = dotLayout(w, h, sc);
        CHECK(d.cx[0] < d.cx[1] && d.cx[1] < d.cx[2]);
        CHECK(std::fabs((d.cx[1] - d.cx[0]) - (d.cx[2] - d.cx[1])) < 0.01f);
        CHECK(d.cx[0] - d.radius >= 0 && d.cx[2] + d.radius <= (float)w);                 // fits in the patch
        CHECK(d.cy - d.radius >= 0 && d.cy + d.radius <= (float)h);
        CHECK(std::fabs(d.pitch - d.radius * 2.0f - 8.0f * sc) < 0.01f);                  // 8px gap at 1x
        for (int i = 0; i < 3; ++i) CHECK(dotAt(d, d.cx[i], d.cy) == i);
        CHECK(dotAt(d, d.cx[0] - d.pitch, d.cy) == -1);                                   // left of the cluster
        CHECK(dotAt(d, d.cx[2] + d.pitch, d.cy) == -1);
        CHECK(dotAt(d, d.cx[1], -1.0f) == -1 && dotAt(d, d.cx[1], (float)h + 1.0f) == -1);
    }

    // ---- left-aligned lights (the real layout) ----
    for (float sc : { 1.0f, 1.25f, 1.5f, 2.0f }) {
        const int bh = (int)(32 * sc);
        const DotLayout d = lightsLayout(bh, sc);
        CHECK(d.cx[0] < d.cx[1] && d.cx[1] < d.cx[2]);
        CHECK(std::fabs((d.cx[1] - d.cx[0]) - (d.cx[2] - d.cx[1])) < 0.01f);
        CHECK(std::fabs(d.cx[0] - 20.0f * sc) < 0.01f);                                  // first light 20 px from the left edge
        CHECK(std::fabs(d.radius - 7.0f * sc) < 0.01f && std::fabs(d.pitch - d.radius * 2.0f - 8.0f * sc) < 0.01f);   // 14 px dots, 8 px apart
        CHECK(d.cx[2] + d.radius < lightsWidth(sc));                                     // the whole group fits in its pill
        CHECK(d.cy - d.radius >= 0 && d.cy + d.radius <= (float)bh);
        for (int i = 0; i < 3; ++i) CHECK(dotAt(d, d.cx[i], d.cy) == i);
        CHECK(dotAt(d, 1.0f, d.cy) == -1);                                               // the pill's left margin is not a dot
        CHECK(dotAt(d, lightsWidth(sc) - 1.0f, d.cy) == -1);                             // nor is its right margin
    }
    // ---- title bar kind ----
    CHECK(isStandardCaption(31, 1.0f) && isStandardCaption(39, 1.25f) && isStandardCaption(62, 2.0f));
    CHECK(!isStandardCaption(0, 1.0f) && !isStandardCaption(8, 1.0f));                   // app-drawn: client reaches the top (+ resize border)
    CHECK(!isStandardCaption(200, 1.0f));
    // ---- native button assumptions ----
    CHECK(clusterButtons(false, true, true) == 0);
    CHECK(clusterButtons(true, true, true) == 3 && clusterButtons(true, false, false) == 1 && clusterButtons(true, true, false) == 2);
    // ---- bar colour out of samples ----
    CHECK(modeColor({ 5, 7, 7, 9, 7, 5 }) == 7u);
    CHECK(modeColor({ 3 }) == 3u);
    CHECK(modeColor({ 1, 2 }) == 1u);                                                    // tie: first seen
    CHECK(modeColor({}) == 0u);
    CHECK(luminance(255, 255, 255) > 0.99f && luminance(0, 0, 0) < 0.01f);
    // ---- the gutter ----
    for (float sc : { 1.0f, 1.25f, 1.5f, 2.0f }) {
        const int nat = (int)std::lround(3.0f * nativeButtonWidth(sc));                    // 3 native buttons
        CHECK(gutterWidth(sc, nat) == nat);                                                // hides all of them ...
        CHECK((float)gutterWidth(sc, nat) >= lightsWidth(sc));                             // ... and has room for the lights
        CHECK((float)gutterWidth(sc, 0) == lightsWidth(sc));                               // no buttons: just the lights
        CHECK(gutterWidth(sc, -5) == gutterWidth(sc, 0));
        CHECK((float)gutterWidth(sc, 10) == lightsWidth(sc));                              // a tiny cluster never shrinks it below the lights
        const int ph = plateHeight(true, (int)std::lround(31 * sc), 0, sc);
        const DotLayout d = lightsLayout(ph, sc);
        CHECK(d.cy - d.radius >= 2.0f * sc && d.cy + d.radius <= (float)ph - 2.0f * sc);   // the dots have air above and below
    }
    CHECK(nativeButtonWidth(1.0f) * 3.0f == 138.0f);
    CHECK(plateHeight(true, 31, 0, 1.0f) == 31 && plateHeight(true, 0, 0, 1.0f) == 32 && plateHeight(false, 0, 40, 1.0f) == 40);
    CHECK(plateHeight(false, 0, 0, 1.0f) == 32 && plateHeight(true, 5, 0, 1.0f) == 28 && plateHeight(false, 0, 500, 1.0f) == 56);
    CHECK(plateOverlap(1.0f) == 3 && plateOverlap(2.0f) == 6 && plateOverlap(0.5f) == 3);
    {   // gutterNudge: work area 0..1920 (wide), gutter 138, tol 2
        CHECK(gutterNudge(0, 1920, 0, 1920, 138, 2) == 138);                               // maximised: frame moves right by the gutter
        CHECK(gutterNudge(0, 960, 0, 1920, 138, 2) == 138);                                // snapped left half
        CHECK(gutterNudge(960, 1920, 0, 1920, 138, 2) == 138);                             // snapped right half: overhangs by the gutter
        CHECK(gutterNudge(100, 900, 0, 1920, 138, 2) == 38);                               // gutter would stick out left by 38
        CHECK(gutterNudge(138, 900, 0, 1920, 138, 2) == 0);                                // exactly enough room: stays
        CHECK(gutterNudge(500, 1300, 0, 1920, 138, 2) == 0);                               // free window in the middle: never moved
        CHECK(gutterNudge(138, 2058, 0, 1920, 138, 2) == 0);                               // already shifted maximised window: stable (no drift)
        CHECK(gutterNudge(1000, 1922, 0, 1920, 138, 2) == 136);                            // touches the right edge (within tol)
        CHECK(gutterNudge(1000, 1930, 0, 1920, 138, 2) == 0);                              // 10 px past the edge: left alone
        CHECK(gutterNudge(0, 1920, 0, 1920, 0, 2) == 0);                                   // no gutter: nothing to do
        CHECK(gutterNudge(1920 + 200, 2500, 1920, 3840, 138, 2) == 0);                     // second monitor, gutter fits
        CHECK(gutterNudge(1920, 3840, 1920, 3840, 138, 2) == 138);                         // second monitor, maximised
        int l = 0, r = 1920; const int dx = gutterNudge(l, r, 0, 1920, 138, 2); l += dx; r += dx;
        CHECK(gutterNudge(l, r, 0, 1920, 138, 2) == 0);                                    // one nudge is enough (no ping-pong)
    }
    {   // lShapePolygon: plate 138 x 32 on the left of a window body
        const float l = 10, t = 20, r = 810, b = 620, pw = 138, ph = 32;
        for (float radius : { 0.0f, 8.0f, 16.0f }) {
            const auto p = lShapePolygon(l, t, r, b, pw, ph, radius);
            CHECK(p.size() >= 6);
            float minx = 1e9f, miny = 1e9f, maxx = -1e9f, maxy = -1e9f;
            for (const Pt& q : p) { minx = std::min(minx, q.x); miny = std::min(miny, q.y); maxx = std::max(maxx, q.x); maxy = std::max(maxy, q.y); }
            CHECK(std::fabs(minx - l) < 0.01f && std::fabs(maxx - r) < 0.01f && std::fabs(miny - t) < 0.01f && std::fabs(maxy - b) < 0.01f);
            const float a = area(p);
            const float upper = pw * ph + (r - l - pw) * (b - t);                          // plate + body, no corners cut
            CHECK(a > 0);                                                                  // clockwise
            CHECK(a <= upper + 0.5f);
            if (radius == 0.0f) CHECK(std::fabs(a - upper) < 0.5f);
            else CHECK(a < upper - 4.0f);                                                  // corners removed something
            // the sharp inner corner is a vertex
            bool inner = false; for (const Pt& q : p) if (std::fabs(q.x - (l + pw)) < 0.01f && std::fabs(q.y - (t + ph)) < 0.01f) inner = true;
            CHECK(inner);
            // consecutive points never jump (no skipped arc); straight runs are axis-aligned
            for (size_t i = 0; i < p.size(); ++i) {
                const Pt& u = p[i]; const Pt& v = p[(i + 1) % p.size()];
                const bool onEdge = (std::fabs(u.x - v.x) < 0.01f || std::fabs(u.y - v.y) < 0.01f);
                if (!onEdge) CHECK(std::hypot(u.x - v.x, u.y - v.y) < 40.0f);
            }
            // nothing sticks out below the plate on the left: every point with x < l + pw is within the plate's rows
            for (const Pt& q : p) if (q.x < l + pw - 0.01f) CHECK(q.y <= t + ph + 0.01f);
            if (radius > 0.0f) {                                                           // outer corners are cut, the body's top-left junction is not
                bool tl = false, tr = false, bl = false;
                for (const Pt& q : p) { if (std::fabs(q.x - l) < 0.5f && std::fabs(q.y - t) < 0.5f) tl = true;
                                        if (std::fabs(q.x - r) < 0.5f && std::fabs(q.y - t) < 0.5f) tr = true;
                                        if (std::fabs(q.x - (l + pw)) < 0.5f && std::fabs(q.y - b) < 0.5f) bl = true; }
                CHECK(!tl && !tr && !bl);
            }
        }
        // degenerate input falls back to a plain squircle rect
        CHECK(lShapePolygon(l, t, r, b, 0, ph, 16).size() == squirclePolygon(l, t, r, b, 16).size());
        CHECK(lShapePolygon(l, t, r, b, pw, 5000, 16).size() == squirclePolygon(l, t, r, b, 16).size());
        // a plate nearly as tall as its radius still gives a sane outline (radius clamps)
        const auto q = lShapePolygon(0, 0, 400, 300, 138, 20, 16);
        CHECK(q.size() >= 6 && area(q) > 0);
        for (const Pt& z : q) CHECK(z.x >= -0.01f && z.x <= 400.01f && z.y >= -0.01f && z.y <= 300.01f);
    }
    {   // median: a lone odd pixel disappears, a real edge stays
        std::vector<uint32_t> r(40, 0x00202020u); r[10] = 0x00FF00FFu;
        const auto m = medianRow(r);
        CHECK((m[10] & 0xFFFFFFu) == 0x202020u && (m[9] & 0xFFFFFFu) == 0x202020u && (m[11] & 0xFFFFFFu) == 0x202020u);
        std::vector<uint32_t> e(40, 0x00202020u); for (int i = 20; i < 40; ++i) e[(size_t)i] = 0x00F0F0F0u;
        const auto me = medianRow(e);
        CHECK((me[19] & 0xFFFFFFu) == 0x202020u && (me[20] & 0xFFFFFFu) == 0xF0F0F0u && (me[0] & 0xFFFFFFu) == 0x202020u);
        CHECK(me[0] >> 24 == 0xFFu);
        CHECK(medianRow({}).empty());
    }
    {   // frameless apps (Discord ...): the cluster is assumed, so the gutter never shrinks to the lights' 80 px and leaves a button showing
        CHECK(assumedButtons(false, false, false, false) == 3);                            // no WS_CAPTION at all -> three buttons
        CHECK(assumedButtons(false, true, true, true) == 3);
        CHECK(assumedButtons(true, false, false, false) == 0);                             // captioned, no system menu: really no buttons
        CHECK(assumedButtons(true, true, true, true) == 3 && assumedButtons(true, true, false, false) == 1);
        // 100 %: 3 x 46 = 138 cut + the slack
        const int span100 = (int)(3 * nativeButtonWidth(1.0f));
        CHECK(hideMargin(1.0f) >= 4 && hideMargin(1.0f) <= 8);
        CHECK(hideSpanWithMargin(span100, 1.0f) == span100 + hideMargin(1.0f));
        CHECK(hideSpanWithMargin(0, 1.0f) == 0);                                           // nothing to hide: no slack either
        CHECK(gutterWidth(1.0f, hideSpanWithMargin(span100, 1.0f)) > span100);             // the cut is strictly wider than the cluster
        CHECK(gutterWidth(1.0f, hideSpanWithMargin(0, 1.0f)) == (int)lightsWidth(1.0f));   // a window with no buttons still gets the lights' width
        // the bug from the photo: Discord's own ~108 px cluster used to get a gutter of only 80 px (button half visible)
        const int discordCluster = 108;
        CHECK(gutterWidth(1.0f, 0) < discordCluster);                                      // (the old result for an unmeasured frameless window)
        CHECK(gutterWidth(1.0f, hideSpanWithMargin(span100, 1.0f)) >= discordCluster);     // (the new one covers it)
        // 150 % scaling scales everything together
        CHECK(hideSpanWithMargin((int)(3 * nativeButtonWidth(1.5f)), 1.5f) == (int)(3 * nativeButtonWidth(1.5f)) + hideMargin(1.5f));
    }
    {   // the layout without a cut: the window is narrowed from the left, the footprint (plate + window) stays what it was
        CHECK(plateFit(500, 0, 138, 2) == 0);                                              // plenty of room: untouched
        CHECK(plateFit(0, 0, 138, 2) == 138);                                              // maximised / snapped left: narrowed by the gutter
        CHECK(plateFit(100, 0, 138, 2) == 38);                                             // sticks out 38 px
        CHECK(plateFit(137, 0, 138, 2) == 0);                                              // within tolerance
        CHECK(plateFit(1920, 1920, 138, 2) == 138);                                        // second monitor
        CHECK(plateFit(0, 0, 0, 2) == 0);                                                  // no gutter: nothing to do
        const auto r = narrowFromLeft(100, 50, 800, 600, 138);
        CHECK(r.x == 238 && r.y == 50 && r.w == 662 && r.h == 600 && r.x + r.w == 100 + 800);   // right edge stays
        const auto back = narrowFromLeft(r.x, r.y, r.w, r.h, -138);
        CHECK(back.x == 100 && back.w == 800);                                             // giving it back restores the window exactly
        const int gut = 138; int l = 0, rr = 1920;                                         // maximised: one narrowing is enough (no ping-pong)
        const int need = plateFit(l, 0, gut, 2); l += need;
        CHECK(plateFit(l, 0, gut, 2) == 0 && rr - l == 1920 - gut);
        CHECK(canNarrow(800, 138, 1.0f) && !canNarrow(300, 138, 1.0f) && !canNarrow(800, -1, 1.0f));
    }
    {   // title bar height from a column of pixels (an app-drawn bar: where the bar's colour ends)
        std::vector<uint32_t> col(60, 0x001E1F22u);                                        // Discord-like: dark bar, lighter content from row 22
        for (int i = 22; i < 60; ++i) col[(size_t)i] = 0x00313338u;
        CHECK(titleBarHeight(col, 1.0f) == 22);
        for (int i = 22; i < 60; ++i) col[(size_t)i] = 0x001E1F22u;                        // no edge at all
        CHECK(titleBarHeight(col, 1.0f) == 0);
        col[30] = 0x00FFFFFFu;                                                             // one stray pixel is not an edge
        CHECK(titleBarHeight(col, 1.0f) == 0);
        std::vector<uint32_t> tiny(20, 0x00101010u); for (int i = 8; i < 20; ++i) tiny[(size_t)i] = 0x00F0F0F0u;
        CHECK(titleBarHeight(tiny, 1.0f) == 0);                                            // an "edge" 8 px down is noise, not a title bar
        CHECK(titleBarHeight({}, 1.0f) == 0);
        std::vector<uint32_t> hi(120, 0x00202020u); for (int i = 44; i < 120; ++i) hi[(size_t)i] = 0x00808080u;
        CHECK(titleBarHeight(hi, 1.5f) == 44);                                             // 150 %: 22 px -> 33; 44 is fine too
    }
    {   // measuring a title bar / the button block from the window's own WM_NCHITTEST answers (fake windows)
        struct FakeWin {                                                                   // a frameless app: draggable bar, HTML buttons = HTCLIENT
            int left, top, right, barH, clW;                                               // frame; bar height; no-drag block width at the right end
            int hit(int x, int y) const {
                if (y < top + 2) return 12;                                                // HTTOP (resize border) in the first rows
                if (y >= top + barH) return HT_CLIENT;
                if (x >= right - clW) return HT_CLIENT;                                    // min / max / close: HTML, answer HTCLIENT
                if (x >= right - clW - 70 && x < right - clW - 60) return HT_CLIENT;       // an icon in the bar (no-drag) ...
                if (x >= right - clW - 40 && x < right - clW - 20) return HT_CLIENT;       // ... and another one
                return HT_CAPTION;
            }
        };
        for (float sc : { 1.0f, 1.25f, 1.5f, 2.0f }) {
            const int barH = (int)std::lround(30 * sc), clW = (int)std::lround(3 * 46 * sc);   // 3 buttons of 46 px, scaled
            const FakeWin w{ 100, 50, 1100, barH, clW };
            auto hit = [&](int x, int y) { return w.hit(x, y); };
            const int step = std::max(1, (int)std::lround(2 * sc)), skip = (int)std::lround(8 * sc);
            const int xm = 600;
            CHECK(dragBarHeight(hit, xm, 50, skip, (int)(96 * sc), step) == barH);        // exact for every scale: nothing is a constant
            CHECK(dragBarHeight(hit, 1100 - clW + 5, 50, skip, (int)(96 * sc), step) == 0);   // a column over the buttons is not in the bar
            CHECK(noDragWidthAtRight(hit, 1100, 50 + barH / 2, (int)(300 * sc), step, (int)std::lround(4 * sc)) == clW);   // the real width, not 138
            CHECK(plausibleBarH(barH, sc) && plausibleClusterW(clW, sc));
        }
        {   // a cluster WIDER than the usual 3 x 46 (the Discord case: a hint of the minimise button was left)
            const FakeWin w{ 0, 0, 1000, 28, 162 };
            auto hit = [&](int x, int y) { return w.hit(x, y); };
            CHECK(noDragWidthAtRight(hit, 1000, 14, 300, 2, 4) == 162);
            CHECK(noDragWidthAtRight(hit, 1000, 14, 300, 2, 4) > 3 * 46 + hideMargin(1.0f));
        }
        {   // the whole top is draggable: no bar, no cluster
            auto hit = [](int, int y) { return y < 2 ? 12 : HT_CAPTION; };
            CHECK(dragBarHeight(hit, 500, 0, 8, 96, 2) == 0);
            CHECK(noDragWidthAtRight(hit, 1000, 14, 300, 2, 4) == 0);
        }
        {   // a window that does not answer
            auto hit = [](int, int) { return HT_FAILED; };
            CHECK(dragBarHeight(hit, 500, 0, 8, 96, 2) == -1);
            CHECK(noDragWidthAtRight(hit, 1000, 14, 300, 2, 4) == -1);
        }
        {   // a bar made of tabs (Brave): HTCLIENT over a tab, HTCAPTION in the gaps; one column inside a tab says 0, another gives the height
            auto hit = [](int x, int y) { if (y < 1) return 12; if (y >= 41) return HT_CLIENT; return (x >= 300 && x < 500) ? HT_CLIENT : HT_CAPTION; };
            CHECK(dragBarHeight(hit, 400, 0, 8, 96, 2) == 0);
            CHECK(dragBarHeight(hit, 700, 0, 8, 96, 2) == 41);                             // 41 px, not the 29 px of the caption buttons
        }
        {   // buttons separated by no gap from icons: the block is capped by the plausibility check, never trusted blindly
            auto hit = [](int x, int) { return x >= 400 ? HT_CLIENT : HT_CAPTION; };
            CHECK(!plausibleClusterW(noDragWidthAtRight(hit, 1000, 14, 700, 2, 4), 1.0f));  // 600 px / not found within the scan window
        }
    }
    {   // frameless apps are never cut narrower than 3 buttons; a click on the picture maps `gut` px left, same row
        CHECK(frameCutFloor(false, 1.0f) == 138 && frameCutFloor(true, 1.0f) == 0);
        CHECK(cutSpan(108, false, 1.0f) >= 138 + hideMargin(1.0f));
        CHECK(cutSpan(100, true, 1.0f) == 100 + hideMargin(1.0f) && cutSpan(0, true, 1.0f) == 0);
        const Pt2i r = pictureToReal(1000, 200, 300, 12, 138);
        CHECK(r.x == 1162 && r.y == 212);
        CHECK(onPlate(137, 138) && !onPlate(138, 138));
    }
    {   // right-aligned lights on the cover
        const DotLayout d = lightsLayoutRight(138, 32, 1.0f);
        CHECK(std::fabs(d.cx[2] - (138.0f - 14.0f - 7.0f)) < 0.01f);
        CHECK(std::fabs((d.cx[1] - d.cx[0]) - 22.0f) < 0.01f && std::fabs((d.cx[2] - d.cx[1]) - 22.0f) < 0.01f);
        CHECK(d.cx[0] - 7.0f >= 12.0f);                                         // the left dot is clear of the cover's left edge (>= the 12 px pad)
        CHECK(dotAt(d, d.cx[0], 16.0f) == 0 && dotAt(d, d.cx[1], 16.0f) == 1 && dotAt(d, d.cx[2], 16.0f) == 2 && dotAt(d, 3.0f, 16.0f) == -1);
        CHECK(lightsClusterWidth(1.0f) == 84 && lightsClusterWidth(2.0f) == 168);
        CHECK(lightsClusterWidth(1.0f) <= cutSpan(0, false, 1.0f));              // the usual cover always has room for the lights
        CHECK(coverHeight(true, 32, 41, 1.0f) == 34 && coverHeight(true, 400, 41, 1.0f) == 41 && coverHeight(false, 0, 41, 1.0f) == 41);
    }
    CHECK(premul(0x00FF8040u, 255) == 0xFFFF8040u && premul(0x00FF8040u, 0) == 0u);
    CHECK(((premul(0x00FFFFFFu, 128) >> 24) == 128u) && ((premul(0x00FFFFFFu, 128) & 0xFFu) == 128u));
    if (!fails) std::printf("all chrome geometry tests passed\n");
    return fails;
}
