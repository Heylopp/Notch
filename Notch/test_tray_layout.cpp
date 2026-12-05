// test_tray_layout.cpp -- TrayLayout.h is pure geometry, so it is checked without Windows.
#include "TrayLayout.h"
#include <cstdio>
#include <cmath>
static int fails = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++fails; } } while (0)

int main() {
    using namespace trayui;
    const float WIN = 900.0f;

    // empty tray: no chips, no overflow
    { Layout L = compute(0, WIN); CHECK(L.chips.empty()); CHECK(!L.overflow); CHECK(L.pill.w() == W); }

    // card is centred on the window and hangs from y = 0
    { Layout L = compute(3, WIN); CHECK(std::fabs(L.pill.cx() - WIN / 2) < 0.01f); CHECK(L.pill.t == 0.0f); CHECK(L.pill.b == H); }

    // up to SLOTS files: one chip each, in order, same pitch, no overlap, all inside the card
    for (int n = 1; n <= SLOTS; ++n) {
        Layout L = compute(n, WIN);
        CHECK((int)L.chips.size() == n); CHECK(!L.overflow);
        for (int i = 0; i < n; ++i) {
            CHECK(L.chips[i].l >= L.pill.l + PAD_X - 0.01f); CHECK(L.chips[i].r <= L.pill.r - PAD_X + 0.01f);
            CHECK(L.chips[i].b <= L.pill.b); CHECK(L.chips[i].w() == TILE_W);
            if (i) CHECK(L.chips[i].l > L.chips[i - 1].r);
        }
    }

    // slots are fixed: chip 0 does not move when more files arrive (nothing reflows)
    { Layout a = compute(1, WIN), b = compute(5, WIN); CHECK(a.chips[0].l == b.chips[0].l); CHECK(a.chips[0].t == b.chips[0].t); }

    // overflow: SLOTS-1 chips + a "+N" tile in the last slot
    { Layout L = compute(9, WIN);
      CHECK((int)L.chips.size() == SLOTS - 1); CHECK(L.overflow); CHECK(L.overflowN == 9 - (SLOTS - 1));
      CHECK(L.overflowBox.l > L.chips.back().r); CHECK(L.overflowBox.r <= L.pill.r - PAD_X + 0.01f); }
    { Layout L = compute(SLOTS, WIN); CHECK(!L.overflow); CHECK((int)L.chips.size() == SLOTS); }
    { Layout L = compute(SLOTS + 1, WIN); CHECK(L.overflow); CHECK(L.overflowN == 2); }

    // header: folder button sits inside the card, count text does not run into it, title does not run into the count
    { Layout L = compute(2, WIN);
      CHECK(L.folder.r <= L.pill.r - PAD_X + 0.01f); CHECK(L.folder.t >= 0 && L.folder.b <= TILES_Y);
      CHECK(L.count.r <= L.folder.l); CHECK(L.title.r <= L.count.l); }

    // hit-testing agrees with the boxes
    { Layout L = compute(9, WIN);
      for (size_t i = 0; i < L.chips.size(); ++i) CHECK(hit(L, L.chips[i].cx(), L.chips[i].cy()) == (int)i);
      CHECK(hit(L, L.overflowBox.cx(), L.overflowBox.cy()) == HOVER_OVERFLOW);
      CHECK(hit(L, L.folder.cx(), L.folder.cy()) == HOVER_FOLDER);
      CHECK(hit(L, 2.0f, 2.0f) == HOVER_NONE);
      CHECK(hit(L, L.pill.cx(), H - 2.0f) == HOVER_NONE); }

    // the card fits a sane window
    CHECK(W < 900 && H < 400);

    std::printf(fails ? "%d FAILED\n" : "all tray layout tests passed\n", fails);
    return fails ? 1 : 0;
}
