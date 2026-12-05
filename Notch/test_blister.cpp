// g++ -std=c++17 -I.. tests/test_blister.cpp -o test_blister && ./test_blister
#include "Blister.h"
#include <cstdio>

static int g_fail = 0, g_n = 0;
#define CHECK(c) do { ++g_n; if (!(c)) { ++g_fail; std::printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

using namespace blister;
static const float CX = 960;
static const Zone Z{ 100.0f, 6.0f, 110.0f, 75.0f };
static const float FW = 200, FH = 30;

// hold the cursor at (x, y) for `secs` at 120 Hz; returns time of first commit or -1
static double hold(Tracker& t, double& now, float x, float y, double secs, bool canShow = true) {
    double first = -1;
    const double dt = 1.0 / 120.0, end = now + secs;
    while (now < end) {
        now += dt;
        t.update(canShow, x, y, CX, now, dt, Z);
        if (t.takeCommit() && first < 0) first = now;
    }
    return first;
}

int main() {
    // proximity: a plateau of exactly 1 on the trigger strip (arrival = fully open), 0 beyond the margin
    CHECK(proximity(0, 0, Z) == 1.0f);
    CHECK(proximity(99, 5, Z) == 1.0f);
    CHECK(proximity(Z.stripHalfW + Z.marginX + 1, 0, Z) == 0.0f);
    CHECK(proximity(0, Z.stripH + Z.marginY + 1, Z) == 0.0f);
    float prev = 2; bool mono = true;
    for (int y = 0; y <= 90; y += 3) { float p = proximity(30, (float)y, Z); if (p > prev + 1e-6f) mono = false; prev = p; }
    CHECK(mono);                                               // monotonic falloff with distance
    prev = 2; mono = true;
    for (int x = 0; x <= 230; x += 5) { float p = proximity((float)x, 4, Z); if (p > prev + 1e-6f) mono = false; prev = p; }
    CHECK(mono);

    // sizeFor: endpoints, monotonic in m, continuous (no jump), width leads height
    CHECK(sizeFor(1.0f, FW, FH).w == FW && sizeFor(1.0f, FW, FH).h == FH);
    CHECK(sizeFor(0.0f, FW, FH).h == 0.0f && sizeFor(0.0f, FW, FH).w <= 6.01f);
    {
        Size p = sizeFor(0, FW, FH); bool up = true, smooth = true;
        for (int i = 1; i <= 1000; ++i) {
            Size s = sizeFor(i / 1000.0f, FW, FH);
            if (s.w < p.w - 1e-4f || s.h < p.h - 1e-4f) up = false;
            if (std::fabs(s.w - p.w) > 1.6f || std::fabs(s.h - p.h) > 0.6f) smooth = false;   // per 0.1% of progress
            p = s;
        }
        CHECK(up);
        CHECK(smooth);
        Size mid = sizeFor(0.45f, FW, FH);
        CHECK(std::fabs(mid.h - MAX_DEPTH) < 0.6f);                         // the bulge stage is ~7px tall
        CHECK(mid.w < 60.0f);                                               // and narrow
        Size s60 = sizeFor(0.65f, FW, FH);
        CHECK((s60.w - BULGE_W) / (FW - BULGE_W) > (s60.h - MAX_DEPTH) / (FH - MAX_DEPTH));   // width leads height
        float worst = 0;                                                     // ...but never becomes a long thin slab
        for (int i = 46; i <= 100; ++i) { Size s = sizeFor(i / 100.0f, FW, FH); worst = std::max(worst, s.w / s.h); }
        CHECK(worst < 8.0f);
    }
    // appearance: blurry + faint when tiny, crisp + solid at notch size, fill 0 -> 1
    CHECK(softOf(0.5f) > 0.9f && softOf(8.0f) < 0.05f && softOf(FH) == 0.0f);
    CHECK(alphaOf(0.5f) < 0.5f && alphaOf(8.0f) > 0.95f);
    CHECK(fillOf(MAX_DEPTH, FH) == 0.0f && fillOf(FH, FH) == 1.0f && fillOf(FH * 3, FH) == 1.0f);
    CHECK(fillOf(FH, FH) > 0.995f);                                         // the hand-off to the plain pill is seamless

    // far cursor: nothing
    {
        Tracker t; double now = 0;
        hold(t, now, CX + 500, 500, 1.0);
        CHECK(!t.active() && t.morph() == 0.0f && !t.animating());
    }
    // approaching: m grows as the cursor closes in; arrival is exactly 1
    {
        Tracker t; double now = 0;
        hold(t, now, CX + 150, 60, 0.3);
        float mFar = t.morph();
        hold(t, now, CX + 120, 25, 0.3);
        float mMid = t.morph();
        hold(t, now, CX + 40, 3, 0.05);
        float mNear = t.morph();
        CHECK(mFar > 0.0f && mMid > mFar && mNear > mMid);
        CHECK(mNear == 1.0f);
        CHECK(t.lean() > 0.3f && t.lean() <= MAX_LEAN + 0.01f);             // cursor is right of centre: leans right
    }
    {
        Tracker t; double now = 0;
        hold(t, now, CX - 130, 18, 0.8);
        CHECK(t.lean() < -0.3f);
    }
    // rushing: a cursor that starts far away and jumps onto the strip is at m == 1 on the very next update
    {
        Tracker t; double now = 0;
        hold(t, now, CX + 600, 600, 0.5);
        t.update(true, CX + 5, 2, CX, now + 0.008, 0.008, Z);
        CHECK(t.morph() == 1.0f);
    }

    // hold still near it for a second: swells toward STILL_TARGET, then commits (not before)
    {
        Tracker t; double now = 0;
        t.update(true, CX + 150, 25, CX, now, 0.008, Z);                     // seed
        float m0 = t.morph();
        double c = hold(t, now, CX + 150, 25, 2.0);
        CHECK(proximity(150, 25, Z) >= COMMIT_P);
        CHECK(c >= STILL_SECONDS - 0.02 && c <= STILL_SECONDS + 0.1);
        CHECK(t.morph() > m0 + 0.2f);                                        // it grew while waiting
        CHECK(t.morph() <= STILL_TARGET + 0.001f);
    }
    {   // wobble within the radius still counts as still
        Tracker t; double now = 0; double first = -1;
        for (int i = 0; i < 300 && first < 0; ++i) {
            double dt = 1.0 / 120.0; now += dt;
            float j = (i % 2 ? 1.5f : -1.5f);
            t.update(true, CX + 150 + j, 25 + j, CX, now, dt, Z);
            if (t.takeCommit()) first = now;
        }
        CHECK(first > 0);
    }
    {   // moving resets the clock
        Tracker t; double now = 0;
        hold(t, now, CX + 150, 25, 0.7);
        CHECK(proximity(140, 20, Z) >= COMMIT_P);
        double c = hold(t, now, CX + 140, 20, 0.5);          // moved > radius: the clock restarts
        CHECK(c < 0);
        c = hold(t, now, CX + 140, 20, 0.7);
        CHECK(c > 0);
    }
    {   // too far away to count as "near it": never commits however long you rest
        Tracker t; double now = 0;
        CHECK(proximity(100 + 110 * 0.8f, 6 + 75 * 0.5f, Z) < COMMIT_P);
        double c = hold(t, now, CX + 100 + 110 * 0.8f, 6 + 75 * 0.5f, 3.0);
        CHECK(c < 0);
        CHECK(t.morph() > 0.0f);                                              // it still forms, just doesn't open
    }
    {   // passing straight through without resting: no commit
        Tracker t; double now = 0; double c = -1;
        for (int i = 0; i < 160 && c < 0; ++i) {
            double dt = 1.0 / 120.0; now += dt;
            t.update(true, CX + 150.0f - i * 1.2f, 90.0f - i * 0.5f, CX, now, dt, Z);
            if (t.takeCommit()) c = now;
        }
        CHECK(c < 0);
    }

    // canShow false (notch open / blinds): inactive, never commits
    {
        Tracker t; double now = 0;
        hold(t, now, CX + 120, 20, 0.5);
        CHECK(t.active());
        double c = hold(t, now, CX + 120, 20, 1.5, false);
        CHECK(c < 0 && !t.active() && t.morph() == 0.0f);
    }
    // after a commit or disarm the cursor has to leave before it can form again; rearm() lifts that
    {
        Tracker t; double now = 0;
        CHECK(hold(t, now, CX + 150, 25, 2.0) > 0);
        t.notifyCommitted();
        hold(t, now, CX + 150, 25, 1.0);
        CHECK(!t.active());
        hold(t, now, CX + 900, 900, 0.3);
        hold(t, now, CX + 150, 25, 0.3);
        CHECK(t.active());
    }
    {
        Tracker t; double now = 0;
        t.disarm();
        hold(t, now, CX, 5, 1.0);
        CHECK(!t.active());
        t.rearm();
        hold(t, now, CX, 5, 0.1);
        CHECK(t.active());
    }
    // settles completely once the cursor is gone
    {
        Tracker t; double now = 0;
        hold(t, now, CX + 100, 5, 0.5);
        hold(t, now, CX + 900, 900, 2.0);
        CHECK(!t.animating());
    }

    std::printf("%d checks, %d failed\n", g_n, g_fail);
    return g_fail ? 1 : 0;
}
