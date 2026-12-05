// g++ -std=c++20 -Wall -Wextra test_audiolevel.cpp -o test_audiolevel && ./test_audiolevel
#include "AudioLevelMath.h"
#include <cstdio>
static int fails = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++fails; } } while (0)
int main() {
    using namespace audiolevel;
    CHECK(shape(0.0f) == 0.0f && shape(-1.0f) == 0.0f && shape(1.0f) == 1.0f && shape(4.0f) == 1.0f);
    CHECK(shape(0.04f) > 0.2f && shape(0.04f) < shape(0.25f));                  // monotonic, speech-level peaks are visible
    {
        Smoother s;
        for (int i = 0; i < 10; ++i) s.step(1.0f, 0.016f);                       // ~160 ms of loud
        const float up = s.v; CHECK(up > 0.8f);
        for (int i = 0; i < 10; ++i) s.step(0.0f, 0.016f);                       // same time of silence
        CHECK(s.v > 0.3f && s.v < up);                                           // falls slower than it rose
        CHECK(s.step(0.0f, 0.0f) == s.v);                                        // dt 0: unchanged
    }
    {
        Gate g;
        CHECK(!g.step(0.0f, 0.0) && g.step(0.1f, 0.1));
        CHECK(g.step(0.0f, 0.2) && g.step(0.0f, 0.5) && g.step(0.0f, 0.7));      // a pause between words: still on
        CHECK(g.step(0.05f, 0.8));                                               // next word resets the hold
        CHECK(g.step(0.0f, 1.0) && g.step(0.0f, 1.5) && !g.step(0.0f, 1.7));    // silent 0.6 s: off
        CHECK(!g.step(0.02f, 2.0));                                              // between the thresholds does not switch it on
    }
    if (fails) { std::printf("%d FAILED\n", fails); return 1; }
    std::printf("all passed\n");
}
