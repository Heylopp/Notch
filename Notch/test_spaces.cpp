// Spaces geometry / selection checks: g++ -std=c++20 -Wall -Wextra test_spaces.cpp -o test_spaces && ./test_spaces
#include "SpacesGeom.h"
#include <cstdio>
using namespace spaces;
static int fails = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++fails; } } while (0)
static bool near(float a, float b, float e = 0.01f) { return std::fabs(a - b) <= e; }
static bool inside(const Rect& a, const Rect& o, float e = 0.01f) { return a.l >= o.l - e && a.t >= o.t - e && a.r <= o.r + e && a.b <= o.b + e; }

int main() {
    const float s = 1.0f;
    const Rect work{ 0, 0, 1920, 1040 };

    // ---- fitting ----
    { const Rect f = fitAspect({ 0, 0, 200, 100 }, 1600, 1600); CHECK(near(f.w(), 100)); CHECK(near(f.h(), 100)); CHECK(near(f.cx(), 100)); }
    { const Rect f = fitAspect({ 0, 0, 200, 100 }, 400, 100); CHECK(near(f.w(), 200)); CHECK(near(f.h(), 50)); CHECK(near(f.cy(), 50)); }
    { const Rect f = fitAspect({ 0, 0, 200, 100 }, 0, 0); CHECK(near(f.w(), 200)); }                     // unknown source size: leave the box alone

    // ---- cropping: never rely on the OS to clip ----
    { const Plan p = cropToBounds({ -50, 0, 50, 100 }, { 0, 0, 200, 200 }, 1); CHECK(p.visible); CHECK(near(p.dest.l, 0)); CHECK(near(p.src.l, 0.5f)); CHECK(near(p.src.r, 1.0f)); CHECK(near(p.src.t, 0)); CHECK(near(p.src.b, 1)); }
    { const Plan p = cropToBounds({ 150, 0, 250, 100 }, { 0, 0, 200, 200 }, 1); CHECK(p.visible); CHECK(near(p.dest.r, 200)); CHECK(near(p.src.l, 0)); CHECK(near(p.src.r, 0.5f)); }
    { const Plan p = cropToBounds({ 300, 0, 400, 100 }, { 0, 0, 200, 200 }, 1); CHECK(!p.visible); }
    { const Plan p = cropToBounds({ 199, 0, 300, 100 }, { 0, 0, 200, 200 }, 1); CHECK(!p.visible); }          // a 1px sliver is not worth a thumbnail

    // ---- chrome ----
    { const Chrome c = compactChrome(320, 226, 1); CHECK(near(c.body.t, HDR_C)); CHECK(near(c.body.b, 226 - FOOT_C)); CHECK(c.closeDot.contains(22, 19)); CHECK(c.addBtn.contains(296, 19)); CHECK(!c.addBtn.contains(22, 19)); }
    { const Chrome c = compactChrome(640, 452, 2); CHECK(near(c.header.b, HDR_C * 2)); CHECK(near(c.closeDot.cx(), 44)); }
    for (int n = 1; n <= MAX_MEMBERS; ++n) {                         // tabs: inside the strip, between the dot and the collapse button, never overlapping
        const float W = 560;
        const Chrome c = expandedChrome(W, 400, s);
        for (int i = 0; i < n; ++i) {
            const Rect t = tabRect(i, n, W, s);
            CHECK(t.l >= c.closeDot.r - 0.01f); CHECK(t.r <= c.collapseBtn.l + 0.01f); CHECK(t.w() >= 30);
            if (i) CHECK(t.l >= tabRect(i - 1, n, W, s).r);
        }
    }

    // ---- carousel layout ----
    const Rect cont = compactFor(960, 400, work, s);
    CHECK(near(cont.w(), COMPACT_W)); CHECK(near(cont.h(), COMPACT_H));
    const Chrome ch = compactChrome(cont.w(), cont.h(), s);
    const Rect body = offset(ch.body, cont.l, cont.t);
    const Rect inner = expandedFor(900, 600, work, cont.cx(), cont.cy(), s).inner;
    {
        for (int sel = 0; sel < 4; ++sel) {                                       // at rest: the chosen card is centred and biggest, nothing overlaps it
            const Plan ps = planCard(sel, sel, (float)sel, body, 1600, 1000, 0, inner, cont, s);
            CHECK(ps.visible); CHECK(near(ps.opacity, 1.0f)); CHECK(near(ps.dest.cx() + cont.l, cont.cx(), 0.5f));
            CHECK(inside(offset(ps.dest, cont.l, cont.t), body));
            for (int j = 0; j < 4; ++j) {
                if (j == sel) continue;
                const Plan pj = planCard(j, sel, (float)sel, body, 1600, 1000, 0, inner, cont, s);
                if (!pj.visible) continue;
                CHECK(pj.opacity < 1.0f);
                CHECK(inside(offset(pj.dest, cont.l, cont.t), body));
                const Rect a = ps.dest, b = pj.dest;
                CHECK(intersect(a, b).empty());
            }
        }
        // mid-glide (selF fractional): neighbours never overlap each other either
        for (float f = 0; f <= 3.0f; f += 0.1f) {
            Plan prev; bool have = false;
            for (int j = 0; j < 4; ++j) {
                const Plan p = planCard(j, (int)std::lround(f), f, body, 1600, 1000, 0, inner, cont, s);
                if (!p.visible) continue;
                if (have) CHECK(intersect(prev.dest, p.dest).w() < 0.6f);
                prev = p; have = true;
            }
        }
        // a card two steps away is off the stack entirely
        CHECK(!planCard(3, 0, 0.0f, body, 1600, 1000, 0, inner, cont, s).visible);
        // neighbours that peek in are cropped, with a matching slice of the source (not stretched)
        const Plan pn = planCard(1, 0, 0.0f, body, 1600, 1000, 0, inner, cont, s);
        CHECK(pn.visible); CHECK(pn.src.l >= 0 && pn.src.r <= 1.0f + 1e-4f); CHECK(pn.src.r - pn.src.l <= 1.0f);
        if (pn.src.r - pn.src.l < 0.999f) CHECK(near(pn.dest.r + cont.l, body.r, 0.5f));                // cut at the container's edge
    }
    // expanding: the chosen card lands exactly on the window's spot, the others are gone
    {
        const Expanded e = expandedFor(900, 600, work, cont.cx(), cont.cy(), s);
        const Plan a = planCard(1, 1, 1.0f, body, 1600, 1000, 1.0f, e.inner, e.container, s);
        CHECK(a.visible); CHECK(near(a.dest.l, e.inner.l - e.container.l)); CHECK(near(a.dest.t, e.inner.t - e.container.t));
        CHECK(near(a.dest.w(), e.inner.w())); CHECK(near(a.dest.h(), e.inner.h()));
        CHECK(near(a.src.l, 0) && near(a.src.t, 0) && near(a.src.r, 1) && near(a.src.b, 1));
        CHECK(!planCard(0, 1, 1.0f, body, 1600, 1000, 1.0f, e.inner, e.container, s).visible);
        CHECK(!planCard(2, 1, 1.0f, body, 1600, 1000, 1.0f, e.inner, e.container, s).visible);
        // half way: container between the two sizes, the card between the two spots, still inside the container
        const Rect half = lerp(cont, e.container, 0.5f);
        const Plan m = planCard(1, 1, 1.0f, body, 1600, 1000, 0.5f, e.inner, half, s);
        CHECK(m.visible); CHECK(inside(m.dest, { 0, 0, half.w(), half.h() }));
    }

    // ---- scrubbing / wheel ----
    {
        Scrubber sc; sc.setCount(4);
        CHECK(sc.sel == 0);
        CHECK(sc.wheel(+1, 100)); CHECK(sc.sel == 1);
        CHECK(sc.wheel(+1, 100)); CHECK(sc.sel == 2);
        CHECK(!sc.hover(100, 0, 320)); CHECK(sc.sel == 2);              // locked right after a wheel step: a still cursor changes nothing
        CHECK(!sc.hover(108, 0, 320)); CHECK(sc.sel == 2);              // ... and so does a small tremor
        CHECK(sc.hover(30, 0, 320)); CHECK(sc.sel == 0);                // a real sweep to the left chooses the first
        CHECK(sc.hover(300, 0, 320)); CHECK(sc.sel == 3);               // ... to the right, the last
        CHECK(!sc.wheel(+1, 300)); CHECK(sc.sel == 3);                  // can't go past the end
        CHECK(sc.wheel(-1, 300)); CHECK(sc.sel == 2);
        sc.setCount(2); CHECK(sc.sel == 1);                             // a window left: the choice stays valid
        sc.setCount(0); CHECK(sc.sel == 0); CHECK(!sc.hover(10, 0, 320)); CHECK(!sc.wheel(1, 10));
        Scrubber one; one.setCount(1); CHECK(!one.hover(5, 0, 320)); CHECK(one.sel == 0);
        Scrubber e; e.setCount(4); e.lockAt(150); CHECK(!e.hover(150, 0, 320)); CHECK(e.sel == 0);   // entering the stack: no jump until it is swept
        CHECK(e.hover(300, 0, 320)); CHECK(e.sel == 3);
    }

    // ---- expanded size ----
    {
        const Expanded e = expandedFor(900, 600, work, 960, 400, s);
        CHECK(near(e.inner.w(), 900)); CHECK(near(e.inner.h(), 600));                                         // fits: the window keeps its own size
        CHECK(near(e.container.cx(), 960, 0.5f)); CHECK(near(e.container.cy(), 400, 0.5f));
        CHECK(near(e.inner.l - e.container.l, PAD_E)); CHECK(near(e.inner.t - e.container.t, HDR_E)); CHECK(near(e.container.b - e.inner.b, PAD_E));
        const Expanded w = wrapInner(e.inner, s); CHECK(near(w.container.l, e.container.l)); CHECK(near(w.container.b, e.container.b));
    }
    {
        const Expanded e = expandedFor(3000, 2000, work, 960, 400, s);                                         // bigger than the screen: scaled down, aspect kept
        CHECK(inside(e.container, work)); CHECK(near(e.inner.w() / e.inner.h(), 1.5f, 0.01f));
        CHECK(e.container.l >= WORK_MARGIN - 0.01f);
    }
    {
        const Expanded e = expandedFor(100, 80, work, 960, 400, s);                                            // tiny windows are opened at a usable size
        CHECK(near(e.inner.w(), MIN_INNER_W)); CHECK(near(e.inner.h(), MIN_INNER_H));
    }
    {
        const Expanded e = expandedFor(900, 600, work, 10, 10, s);                                             // anchored in a corner: pushed back on screen
        CHECK(inside(e.container, work)); CHECK(near(e.container.l, WORK_MARGIN)); CHECK(near(e.container.t, WORK_MARGIN));
        const Expanded f = expandedFor(900, 600, work, 1910, 1030, s); CHECK(inside(f.container, work));
        const Rect small{ 0, 0, 500, 300 }; const Expanded g = expandedFor(900, 600, small, 250, 150, s); CHECK(g.inner.w() >= MIN_INNER_W - 0.01f);   // never zero or negative
    }
    {
        const Rect c = compactFor(5, 5, work, s); CHECK(c.l >= work.l && c.t >= work.t);
        const Rect d = compactFor(1915, 1035, work, s); CHECK(d.r <= work.r && d.b <= work.b);
    }
    // ---- DPI: everything scales ----
    {
        const Expanded e1 = expandedFor(900, 600, work, 960, 400, 1.0f), e2 = expandedFor(900, 600, work, 960, 400, 2.0f);
        CHECK(near(e2.inner.l - e2.container.l, 2 * (e1.inner.l - e1.container.l)));
        const Rect c2 = compactFor(960, 400, work, 2.0f); CHECK(near(c2.w(), COMPACT_W * 2));
    }
    // ---- radius: circle -> stack -> window ----
    { CHECK(near(radiusFor(0, 0, 34, 1), 34)); CHECK(near(radiusFor(1, 0, 34, 1), RADIUS_C)); CHECK(near(radiusFor(1, 1, 34, 1), RADIUS_E)); }

    if (fails == 0) std::printf("test_spaces: all checks passed\n");
    return fails ? 1 : 0;
}
