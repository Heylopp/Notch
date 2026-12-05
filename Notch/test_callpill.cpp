// g++ -std=c++20 -Wall -Wextra test_callpill.cpp -o test_callpill && ./test_callpill
#include "CallPillGeom.h"
#include <cstdio>
static int fails = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++fails; } } while (0)
int main() {
    using namespace callpill;
    const Geom e = geom(0, W, 0, H, true);
    CHECK(e.expanded && e.hang.r > 0 && e.mute.r > 0);
    CHECK(e.hang.x + e.hang.r <= W && e.hang.x > e.mute.x);                   // hang up is the right-most
    CHECK(e.mute.x + e.mute.r < e.hang.x - e.hang.r);                         // buttons do not touch
    CHECK(e.orb.x + e.orb.r < e.textX && e.textX < e.textRight && e.textRight < e.waveRight);   // orb | text | wave in order
    CHECK(e.waveRight < e.mute.x - e.mute.r);
    CHECK(e.hang.contains(e.hang.x, e.hang.y) && !e.hang.contains(e.mute.x, e.mute.y) && !e.mute.contains(e.hang.x, e.hang.y));
    CHECK(e.orb.y == H / 2 && e.hang.y == H / 2);
    const Geom c = geom(0, COMPACT_W, 0, COMPACT_H, false);
    CHECK(!c.expanded && c.hang.r == 0 && c.mute.r == 0 && c.orb.x - c.orb.r >= 0 && c.waveRight <= COMPACT_W);
    CHECK(!c.hang.contains(COMPACT_W - 20, COMPACT_H / 2));
    for (int i = 0; i < 6; ++i) { const float b = bar(i, 6, 1.234, 1.0f); CHECK(b >= 0.12f && b <= 1.0f); }
    CHECK(bar(0, 6, 0.0, 0.0f) == 0.12f);                                     // silent = flat dots
    if (fails) { std::printf("%d FAILED\n", fails); return 1; }
    std::printf("all passed\n");
}
