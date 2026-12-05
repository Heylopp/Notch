// Gesture logic checks: g++ -std=c++20 -Wall -Wextra test_pull.cpp -o test_pull && ./test_pull
#include "Pull.h"
#include <cstdio>
#include <string>
#include <vector>
using namespace pull;
static int fails = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++fails; } } while (0)
static const float CX = 450, HW = 100;           // the notch: centre 450, half-width 100
static const float PILL_W = 200, PILL_H = 30, PILL_R = 12;
static void run(Gesture& g, int frames) { for (int i = 0; i < frames; ++i) g.tick(1 / 60.f); }
static void settle(Gesture& g) { run(g, 400); }
static Body bodyNow(const Gesture& g) { return bodyOf(g.view(), PILL_W, PILL_H, PILL_R); }
static float topNow(const Gesture& g) { const Body b = bodyNow(g); return b.cy - b.h / 2; }
// start a press at x offset `dx` from the notch centre
static Gesture* startAt(float dx) { Gesture* g = new Gesture; g->setPillH(PILL_H); g->press(CX + dx, 10, CX, HW); return g; }
// pull from the current distance to `dEnd` at `speed` px/s (x held), one tick per frame
static void drag(Gesture& g, float& d, float dEnd, float speed, float x) {
    const float step = speed / 60.0f;
    while (d < dEnd) { d = std::min(dEnd, d + step); g.move(x, 10 + d); g.tick(1 / 60.f); }
}
static bool selector(const Gesture& g) { return !g.wantsStorage(); }

int main() {
    // ---- click / drag / outcomes (old behaviour that must survive) ----
    { Gesture g; g.press(100,10); g.move(102,13); CHECK(!g.dragging()); CHECK(g.release()==Outcome::Click); }
    { Gesture g; g.press(100,10); g.move(100,25); CHECK(g.dragging()); CHECK(g.release()==Outcome::SpringBack); }
    { Gesture g; g.press(100,10); g.move(160,10); CHECK(g.release()==Outcome::SpringBack); }
    { Gesture g; g.press(100,10); g.move(100,-40); CHECK(g.release()==Outcome::SpringBack); }
    { Gesture g; g.press(0,0); g.cancel(); CHECK(!g.pressed()); CHECK(g.release()==Outcome::None); }

    // ---- INTENT: where you press decides, speed breaks ties ----
    { Gesture* g = startAt(0);    float d = 0; drag(*g, d, 60, 350, CX);      CHECK(selector(*g)); CHECK(g->intent() > 0.95f); delete g; }   // centre, normal speed
    { Gesture* g = startAt(0);    float d = 0; drag(*g, d, 60, 1600, CX);     CHECK(selector(*g)); delete g; }                                // centre, FLICK: still the selector
    { Gesture* g = startAt(92);   float d = 0; drag(*g, d, 60, 350, CX+92);   CHECK(!selector(*g)); CHECK(g->intent() < 0.05f); delete g; }  // outer edge, normal speed
    { Gesture* g = startAt(92);   float d = 0; drag(*g, d, 60, 120, CX+92);   CHECK(!selector(*g)); delete g; }                               // outer edge, SLOW: still storage
    { Gesture* g = startAt(-92);  float d = 0; drag(*g, d, 60, 350, CX-92);   CHECK(!selector(*g)); delete g; }                               // either side
    { Gesture* g = startAt(45);   float d = 0; drag(*g, d, 60, 150, CX+45);   CHECK(selector(*g)); delete g; }                                // in between: slow = selector
    { Gesture* g = startAt(45);   float d = 0; drag(*g, d, 60, 1500, CX+45);  CHECK(!selector(*g)); delete g; }                               // in between: flick = storage

    // ---- the decision LOCKS: it cannot flip half-way through ----
    { Gesture* g = startAt(0); float d = 0; drag(*g, d, 40, 300, CX);          // deliberate start from the centre ...
      CHECK(selector(*g)); drag(*g, d, 120, 3000, CX); CHECK(selector(*g)); delete g; }       // ... then a wild flick: still a selector
    { Gesture* g = startAt(92); float d = 0; drag(*g, d, 40, 900, CX+92);
      CHECK(!selector(*g)); drag(*g, d, 120, 80, CX+92); CHECK(!selector(*g)); delete g; }

    // ---- intent never jumps (the smoothed blend moves at most a little per frame), whatever the evidence does ----
    for (float dx : { 0.f, 30.f, 45.f, 60.f, 92.f }) for (float sp : { 100.f, 400.f, 1500.f }) {
        Gesture* g = startAt(dx); float d = 0, last = g->intent(), worst = 0;
        while (d < 100) { d = std::min(100.f, d + sp / 60); g->move(CX + dx, 10 + d); g->tick(1 / 60.f); worst = std::max(worst, std::fabs(g->intent() - last)); last = g->intent(); }
        CHECK(worst < 0.26f); delete g; }

    // ---- the body's SIZE never jumps while the decision is being made (the thing you actually see) ----
    for (float dx : { 0.f, 30.f, 45.f, 60.f }) for (float sp : { 150.f, 400.f }) {
        Gesture* g = startAt(dx); float d = 0; Body last = bodyNow(*g); float worstH = 0, worstW = 0;
        while (d < 70) { d = std::min(70.f, d + sp / 60); g->move(CX + dx, 10 + d); g->tick(1 / 60.f); const Body b = bodyNow(*g);
            worstH = std::max(worstH, std::fabs(b.h - last.h) / (sp / 60)); worstW = std::max(worstW, std::fabs(b.w - last.w) / last.w / (sp / 60)); last = b; }
        CHECK(worstH < 1.0f); CHECK(worstW < 0.05f); delete g; }       // per px of hand travel
    // ---- the body never pokes above the screen edge ----
    { Gesture* g = startAt(0); float d = 0; bool ok = true;
      while (d < 200) { drag(*g, d, d + 2, 350, CX); if (topNow(*g) < -0.001f) ok = false; } CHECK(ok); delete g; }

    // ---- STORAGE: the notch never turns into a bulb; it just opens, then resists ----
    { Gesture* g = startAt(92); float d = 0; float lastOver = -1; bool mono = true, never = true;
      while (d < 220) { drag(*g, d, d + 4, 350, CX+92); if (g->view().shrink > 0.002f || g->view().leaving) never = false;
                        if (g->over() < lastOver - 1e-4f) { mono = false; }
                        lastOver = g->over(); }
      CHECK(never); CHECK(mono); CHECK(g->over() > 5.0f && g->over() <= OVER_MAX + 0.01f);     // resists, but never unboundedly
      CHECK(!g->detached());
      CHECK(g->release() == Outcome::OpenTray); settle(*g); CHECK(!g->view().leaving); CHECK(g->over() < 0.1f); delete g; }
    { Gesture* g = startAt(92); float d = 0; drag(*g, d, 30, 350, CX+92); CHECK(g->release() == Outcome::SpringBack); delete g; }   // not far enough
    { Gesture* g = startAt(92); float d = 0; drag(*g, d, 90, 350, CX+92); CHECK(g->over() == 0.0f);                                   // no stretch before the tray is open
      drag(*g, d, 130, 350, CX+92); const float o1 = g->over(); float prev = o1; bool up = true;
      for (int i = 0; i < 120; ++i) { g->tick(1/60.f); if (g->over() < prev - 1e-4f) up = false; prev = g->over(); }
      CHECK(up); CHECK(prev - o1 < 6.0f); delete g; }   // stop = stops: only the tiny filter lag remains, and never backwards

    // ---- SELECTOR from the centre: the notch narrows into a bulb (no tray first), is drawn out, lets go ----
    { Gesture* g = startAt(0); float d = 0; float lastW = PILL_W + 1; bool mono = true, grows = false;
      while (d < SHRINK_TO) { drag(*g, d, d + 3, 350, CX); const Body b = bodyNow(*g); if (b.w > lastW + 1e-3f) mono = false; lastW = b.w;
                              if (b.h > PILL_H + 4) { grows = true; }
                              if (b.w > PILL_W + 0.5f) { mono = false; } }
      CHECK(mono);                          // never wider than the notch: no big-then-small
      CHECK(grows);                         // it becomes taller (a bulb) as it narrows
      const Body b = bodyNow(*g); CHECK(std::fabs(b.w - 2*ISLAND_R) < 3 && std::fabs(b.h - 2*ISLAND_R) < 3);
      delete g; }
    { Gesture* g = startAt(0); float d = 0; float last = PILL_W, worst = 0;                                           // evenly: no collapse in the middle
      while (d < SHRINK_TO) { drag(*g, d, d + 1, 350, CX); const float w = bodyNow(*g).w; worst = std::max(worst, (last - w) / last); last = w; }
      CHECK(worst < 0.075f); delete g; }
    { Gesture* g = startAt(0); float d = 0; float pinchD = -1, pinchTop = -1;                                         // lets go early and close
      while (d < 300 && pinchD < 0) { drag(*g, d, d + 1, 350, CX); if (g->detached()) { pinchD = d; pinchTop = topNow(*g); } }
      CHECK(pinchD > 0); CHECK(pinchD < 150.0f);                          // (the old tray-based version needed 188)
      CHECK(pinchTop > L_PINCH - 6 && pinchTop < L_PINCH + 12); delete g; }

    // ---- DIRECT MANIPULATION: stop -> stops, with no overshoot or drift ----
    { Gesture* g = startAt(0); float d = 0; drag(*g, d, 70, 300, CX);
      const float stopTop = topNow(*g); float maxTop = -1e9f;
      for (int i = 0; i < 180; ++i) { g->tick(1 / 60.f); maxTop = std::max(maxTop, topNow(*g)); }
      const float rest = topNow(*g);
      CHECK(maxTop - rest < 0.01f); CHECK(rest - stopTop < 6.0f); CHECK(rest >= stopTop - 0.01f); delete g; }

    // ---- no lunge: steady pull, the body never outruns the hand by more than ~3x, never goes backwards after the shrink ----
    { Gesture* g = startAt(0); float d = 0, lastCy = -1, maxStep = 0; bool pinched = false;
      for (int i = 0; i < 360; ++i) { d += 10.0f; g->move(CX, 10 + d); g->tick(1 / 60.f);
          const Body b = bodyNow(*g); if (lastCy >= 0) maxStep = std::max(maxStep, b.cy - lastCy); lastCy = b.cy; pinched |= g->detached(); }
      CHECK(pinched); CHECK(maxStep < 3.0f * 10.0f); delete g; }
    { Gesture* g = startAt(0); float d = 0; float before = -1; bool jumped = false;                                  // slow, deliberate: smooth to the px
      while (d < 220) { d += 1; g->move(CX, 10 + d); run(*g, 3); const float t = topNow(*g); if (before >= 0 && std::fabs(t - before) > 2.6f) jumped = true; before = t; }
      CHECK(!jumped); CHECK(g->detached()); settle(*g); CHECK(g->view().stub < 0.3f); delete g; }
    { Gesture* g = startAt(0); float d = 0; bool sawStub = false;                                                    // the edge keeps a bulb that springs back
      while (d < 200) { d += 1; g->move(CX, 10 + d); g->tick(1 / 60.f); if (g->view().stub > 3.0f) sawStub = true; }
      CHECK(sawStub); run(*g, 240); CHECK(g->view().stub < 0.3f); delete g; }

    // ---- once it follows the cursor it rides FOLLOW_ABOVE above it ----
    { Gesture* g = startAt(0); float d = 0; drag(*g, d, LIFT_FROM + LIFT_SPAN + 60, 300, CX); run(*g, 30);
      const Body b = bodyNow(*g); CHECK(std::fabs((d + PRESS_Y - b.cy) - FOLLOW_ABOVE) < 1.5f); delete g; }

    // ---- selector: scrolling tiles while detached, release commits ----
    { Gesture* g = startAt(0); float d = 0; drag(*g, d, 200, 300, CX); run(*g, 20); CHECK(g->detached()); CHECK(g->selected()==1);
      g->move(CX+TILE_STEP*1.1f, 10+d); CHECK(g->selected()==2);
      g->move(CX+TILE_STEP*9, 10+d);    CHECK(g->selected()==3);
      g->move(CX-TILE_STEP*9, 10+d);    CHECK(g->selected()==0);
      run(*g, 60); CHECK(std::fabs(g->view().islandLean) <= 22.5f);
      CHECK(g->release()==Outcome::Commit); delete g; }

    // ---- reversible: pull back and it retraces; the neck rejoins; the notch comes back ----
    { Gesture* g = startAt(0); float d = 0; std::vector<float> down, up;
      for (float t = 20; t <= 150; t += 10) { drag(*g, d, t, 300, CX); run(*g, 20); down.push_back(topNow(*g)); }
      CHECK(g->detached());
      for (float t = 150; t >= 20; t -= 10) { d = t; g->move(CX, 10 + d); run(*g, 30); up.push_back(topNow(*g)); }
      CHECK(!g->detached());
      bool same = true; for (size_t i = 0; i < down.size(); ++i) if (std::fabs(down[i] - up[up.size() - 1 - i]) > 2.5f) same = false;
      CHECK(same);
      d = 0; g->move(CX, 10); run(*g, 60); CHECK(g->view().shrink < 0.02f); delete g; }

    // ---- no flicker at the pinch ----
    { Gesture* g = startAt(0); float d = 0; while (!g->detached() && d < 300) drag(*g, d, d + 1, 300, CX);
      CHECK(g->detached()); int flips = 0; bool was = true;
      for (int i = 0; i < 20; ++i) { d = d - 3 + (i % 2) * 6; g->move(CX, 10 + d); run(*g, 20); if (g->detached() != was) { ++flips; was = g->detached(); } }
      CHECK(flips == 0); delete g; }

    // ---- selector let go before the pinch = cancelled: it retraces into the notch, no tray ----
    { Gesture* g = startAt(0); float d = 0; drag(*g, d, 90, 300, CX); run(*g, 10); CHECK(g->view().leaving); CHECK(!g->detached());
      CHECK(g->release() == Outcome::SpringBack); settle(*g); CHECK(!g->view().leaving); CHECK(!g->view().active); delete g; }

    // ---- after a commit nothing lingers; a commit freezes the body where it was let go ----
    { Gesture* g = startAt(0); float d = 0; drag(*g, d, 200, 300, CX); run(*g, 20); const Body a = bodyNow(*g);
      CHECK(g->release()==Outcome::Commit); run(*g, 60); CHECK(std::fabs(a.cy - bodyNow(*g).cy) < 0.5f);
      g->clearFinished(); settle(*g); CHECK(g->view().stub < 0.01f); CHECK(!g->view().leaving); CHECK(!g->view().active); delete g; }

    // ---- stalled frame must not blow anything up ----
    { Gesture g; g.press(0,0); g.move(0, 300); g.tick(5.0f); CHECK(std::isfinite(bodyNow(g).cy)); CHECK(std::isfinite(g.intent())); CHECK(bodyNow(g).cy <= MAX_D + 100); }

    // ---- Settings popup geometry: sidebar + page sit inside the popup, controls inside their rows, nothing overlaps ----
    { const float bx = 500, by = 300; const Box b = bubbleBox(bx, by);
      CHECK(std::fabs((b.r - b.l) - BUBBLE_W) < 0.01f); CHECK(std::fabs((b.b - b.t) - BUBBLE_H) < 0.01f);
      const Box pg = pageBox(bx, by);
      for (int i = 0; i < SETTINGS_PAGES; ++i) {
          const Box it = sidebarItemBox(bx, by, i);
          CHECK(it.l >= b.l && it.r <= pg.l && it.t >= b.t + SETTINGS_HEADER_H && it.b <= b.b - 40.0f);   // sidebar never runs into the page
          if (i > 0) CHECK(sidebarItemBox(bx, by, i - 1).b <= it.t);
      }
      for (int i = 0; i < MC_ROWS; ++i) {
          const Box r = mcRowBox(bx, by, i);
          CHECK(r.l >= pg.l && r.r <= pg.r && r.t >= b.t && r.b <= b.b - 40.0f);          // leaves room for the footer hint
          CHECK(r.contains((r.l + r.r) / 2, (r.t + r.b) / 2)); CHECK(!r.contains(r.l - 1, r.t + 5));
          if (i > 0) CHECK(mcRowBox(bx, by, i - 1).b <= r.t);
      }
      const Box sw = settingsSwitchBox(bx, by), er = mcRowBox(bx, by, (int)McRow::Enable);
      CHECK(sw.l >= er.l && sw.r <= er.r && sw.t >= er.t && sw.b <= er.b);
      const Box hr = mcRowBox(bx, by, (int)McRow::Hotkey), bt = hotkeyButtonBox(bx, by), pl = hotkeyPillBox(bx, by);
      CHECK(bt.l >= hr.l && bt.r <= hr.r && bt.t >= hr.t && bt.b <= hr.b);
      CHECK(pl.l >= hr.l && pl.r <= bt.l && pl.t >= hr.t && pl.b <= hr.b);                   // pill and button never overlap
      CHECK(pl.l - hr.l >= 160.0f);                                                          // room left for the label text
      CHECK(pageBox(bx, by).l > sidebarItemBox(bx, by, 0).r);
      for (int row = (int)McRow::Windows; row <= (int)McRow::Screens; ++row) {          // the two segmented controls
          const Box rr = mcRowBox(bx, by, row), s0 = segmentBox(bx, by, row, 0), s1 = segmentBox(bx, by, row, 1);
          CHECK(s0.l >= rr.l && s1.r <= rr.r && s0.t >= rr.t && s1.b <= rr.b);
          CHECK(s0.r <= s1.l && !s0.contains(s1.l + 1, s1.t + 1) && s1.contains(s1.l + 1, s1.t + 1));
          CHECK(s0.l - rr.l >= 200.0f);                                                  // room left for label + hint
      }
      const Box cb = closeButtonBox(bx, by);
      CHECK(cb.l >= b.l && cb.r <= b.r && cb.t >= b.t && cb.b <= b.t + SETTINGS_HEADER_H);   // inside the title strip
      // General page: three switch rows inside the page, switches inside their rows, label room left, nothing overlapping
      CHECK(SETTINGS_PAGES == 5 && (int)SettingsPage::General == 0 && (int)SettingsPage::MissionControl == 1 && (int)SettingsPage::Tray == 2 && (int)SettingsPage::Developer == 4);
      CHECK(settingsPageCount(false) == 4 && settingsPageCount(true) == 5);   // Developer only appears with Developer mode on
      for (int i = 0; i < GEN_ROWS; ++i) {
          const Box r = genRowBox(bx, by, i), sw2 = genSwitchBox(bx, by, i);
          CHECK(r.l >= pg.l && r.r <= pg.r && r.t >= b.t && r.b <= b.b - 40.0f);
          CHECK(sw2.l >= r.l && sw2.r <= r.r && sw2.t >= r.t && sw2.b <= r.b);
          CHECK(sw2.l - r.l >= 250.0f);
          if (i > 0) CHECK(genRowBox(bx, by, i - 1).b <= r.t);
      }
      CHECK(genCardBox(bx, by).b <= b.b - 40.0f);
      // Developer page: three rows, switches / button inside their rows, label room left, the small print fits under the card
      for (int i = 0; i < DEV_ROWS; ++i) {
          const Box r = devRowBox(bx, by, i);
          CHECK(r.l >= pg.l && r.r <= pg.r && r.t >= b.t && r.b <= b.b - 40.0f);
          if (i > 0) CHECK(devRowBox(bx, by, i - 1).b <= r.t);
      }
      for (int row : { (int)DevRow::Backend, (int)DevRow::Remember }) {
          const Box r = devRowBox(bx, by, row), sw3 = devSwitchBox(bx, by, row);
          CHECK(sw3.l >= r.l && sw3.r <= r.r && sw3.t >= r.t && sw3.b <= r.b); CHECK(sw3.l - r.l >= 250.0f);
      }
      { const Box r = devRowBox(bx, by, (int)DevRow::Account), bt2 = devButtonBox(bx, by);
        CHECK(bt2.l >= r.l && bt2.r <= r.r && bt2.t >= r.t && bt2.b <= r.b); CHECK(bt2.l - r.l >= 250.0f);
        const Box nb = devNoteBox(bx, by); CHECK(nb.t >= devCardBox(bx, by).b && nb.b <= b.b - 40.0f && nb.r <= pg.r); }
      CHECK(std::wstring(settingsPageName(0)) == L"General" && std::wstring(settingsPageName(1)) == L"Mission Control" && std::wstring(settingsPageName(2)) == L"Tray");
      // the popup's own window: popup + shadow margin, and it still fits the shared drawing surface it is cropped from
      CHECK(SETTINGS_WIN_W == (int)(BUBBLE_W + 2 * SETTINGS_WIN_MARGIN) && SETTINGS_WIN_W <= 900 && SETTINGS_WIN_H <= 680); }

    // ---- the balloon: a popup grows out of the dot; the black outline keeps ONE thickness the whole way ----
    { auto B = [](float t) { return balloonOf(t, 300, 120, 68, 68, 320, 200, 640, 410, 30); };
      const Balloon a = B(0);
      CHECK(std::fabs(a.outer.w() - 68) < 0.01f && std::fabs(a.outer.h() - 68) < 0.01f && std::fabs(a.outer.rad - 34) < 0.01f);   // exactly the dot you let go of
      CHECK(!a.hasCore || a.core.w() < 1.0f);                                                       // the content starts as a point
      CHECK(a.hasFace && std::fabs(a.face.w() - (68 - 2 * BALLOON_WALL)) < 0.01f);                  // the picture fills the dot, inside the outline
      const Balloon e = B(1);
      CHECK(std::fabs(e.outer.w() - 640) < 0.01f && std::fabs(e.outer.h() - 410) < 0.01f && std::fabs(e.outer.rad - 30) < 0.01f);
      CHECK(std::fabs(e.shell) < 0.001f && std::fabs(e.core.l - e.face.l) < 0.001f && std::fabs(e.core.rad - e.face.rad) < 0.01f);   // the content filled the popup
      for (float t = 0.0f; t <= 1.06f; t += 0.01f) {                                               // THE OUTLINE NEVER CHANGES THICKNESS
          const Balloon c = B(t);
          CHECK(c.hasFace && std::fabs(c.face.l - c.outer.l - BALLOON_WALL) < 1e-3f && std::fabs(c.outer.r - c.face.r - BALLOON_WALL) < 1e-3f);
          CHECK(std::fabs(c.face.t - c.outer.t - BALLOON_WALL) < 1e-3f && std::fabs(c.outer.b - c.face.b - BALLOON_WALL) < 1e-3f);
          CHECK(c.shell >= -1e-4f); }
      for (float t = 0.02f; t <= 0.19f; t += 0.02f) { const Balloon c = B(t);                      // a perfect circle until it starts to stretch
          CHECK(std::fabs(c.outer.w() - c.outer.h()) < 0.01f && std::fabs(c.outer.rad - c.outer.w() / 2) < 0.01f); }
      { const Balloon c = B(0.12f); CHECK(c.hasCore && std::fabs(c.core.w() - c.core.h()) < 0.01f && std::fabs(c.core.rad - c.core.w() / 2) < 0.01f); }   // ... and so is the content
      float lw = 0, lh = 0, lc = 0;
      for (float t = 0; t <= 1.0f; t += 0.01f) { const Balloon c = B(t);                           // grows monotonically; core always inside face
          CHECK(c.outer.w() >= lw - 1e-3f && c.outer.h() >= lh - 1e-3f); lw = c.outer.w(); lh = c.outer.h();
          if (c.hasCore) { CHECK(c.core.l >= c.face.l - 1e-3f && c.core.r <= c.face.r + 1e-3f && c.core.t >= c.face.t - 1e-3f && c.core.b <= c.face.b + 1e-3f);
                           CHECK(c.core.w() >= lc - 1.5f); lc = c.core.w(); } }
      { const Balloon c = B(1.06f); CHECK(c.outer.w() > 640 && c.shell >= -1e-4f); }                 // the spring may overshoot a hair
      { const Balloon c = balloonOf(0.5f, 0, 0, 90, 40, 0, 0, 300, 500, 28); CHECK(c.outer.w() > 0 && c.outer.h() > 0 && c.hasCore); } }   // other sizes / aspect ratios

    if (!fails) std::printf("all pull tests passed\n");
    return fails;
}
