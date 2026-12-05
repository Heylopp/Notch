// Unit tests for SuggestCard.h (layout math + hit geometry). Build: g++ -std=c++17 -I. tests/test_suggestcard.cpp
#include <cstdio>
#include <cmath>
#include "SuggestCard.h"

static int g_fail = 0, g_n = 0;
#define CHECK(c) do { ++g_n; if (!(c)) { ++g_fail; std::printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

using namespace sg;

static bool overlaps(const R& a, const R& b) { return a.l < b.r && b.l < a.r && a.t < b.b && b.t < a.b; }

int main() {
    const float X0 = 250.0f, X1 = 650.0f;      // a 400 px card centred in the 900 px window

    // ---- a reply row: three chips under the text, inside the card, in order, not overlapping
    {
        RowSpec s; s.stacked = true; s.chipTextW = { 30.0f, 44.0f, 52.0f };
        CardGeom g = layout(X0, X1, { s }, 260.0f);
        CHECK(g.shown == 1 && g.rows.size() == 1);
        const RowGeom& r = g.rows[0];
        CHECK(r.chips.size() == 3);
        CHECK(std::fabs(g.h - (TOP + rowHeight(s) + BOTTOM)) < 0.01f);
        for (size_t i = 0; i < r.chips.size(); ++i) {
            CHECK(r.chips[i].l >= r.textL - 0.01f && r.chips[i].r <= X1 - PAD_X + 0.01f);
            CHECK(std::fabs(r.chips[i].h() - CHIP_H) < 0.01f);
            CHECK(r.chips[i].w() >= CHIP_MIN_W - 0.01f);
            if (i) { CHECK(r.chips[i].l >= r.chips[i - 1].r + CHIP_GAP - 0.01f); CHECK(!overlaps(r.chips[i], r.chips[i - 1])); }
        }
        CHECK(r.chips[0].t >= r.head.b);                    // chips are under the head
        CHECK(r.head.contains(X0 + 40.0f, r.cy));            // clicking the avatar/text hits the head ...
        CHECK(!r.head.contains(r.chips[0].l + 2.0f, r.chips[0].t + 2.0f));   // ... never a chip
    }

    // ---- too many / too wide chips shrink to fit the card instead of overflowing
    {
        RowSpec s; s.stacked = true; s.chipTextW = { 140.0f, 150.0f, 160.0f };
        CardGeom g = layout(X0, X1, { s }, 260.0f);
        const RowGeom& r = g.rows[0];
        CHECK(r.chips.back().r <= X1 - PAD_X + 0.5f);
        CHECK(r.chips.front().l >= r.textL - 0.01f);
        for (size_t i = 1; i < r.chips.size(); ++i) CHECK(!overlaps(r.chips[i], r.chips[i - 1]));
    }

    // ---- an action row: chips right-aligned on the head line, text column takes the rest, no overlap with chips
    {
        RowSpec s; s.stacked = false; s.chipTextW = { 28.0f, 30.0f };
        CardGeom g = layout(X0, X1, { s }, 260.0f);
        const RowGeom& r = g.rows[0];
        CHECK(r.chips.size() == 2);
        CHECK(std::fabs(r.chips.back().r - (X1 - PAD_X)) < 0.01f);
        CHECK(r.textR <= r.chips.front().l);
        CHECK(r.textR > r.textL + 60.0f);
        CHECK(std::fabs((r.chips[0].t + r.chips[0].b) / 2.0f - r.cy) < 0.01f);   // vertically centred on the head
        CHECK(r.head.r <= r.chips.front().l);                                     // the head ends where the buttons begin
        RowSpec none; none.stacked = false;
        CardGeom g2 = layout(X0, X1, { none }, 260.0f);
        CHECK(g2.rows[0].chips.empty() && g2.rows[0].head.r == X1);
    }

    // ---- buttons never take more than half of an action row
    {
        RowSpec s; s.stacked = false; s.chipTextW = { 200.0f, 200.0f };
        CardGeom g = layout(X0, X1, { s }, 260.0f);
        CHECK(g.rows[0].chips.front().l >= X0 + (X1 - X0) * 0.5f - 1.0f);
        CHECK(g.rows[0].textR - g.rows[0].textL > 40.0f);
    }

    // ---- several rows: stacked top to bottom with the row gap, capped at MAX_ROWS, and by the height limit
    {
        RowSpec a; a.stacked = true;  a.chipTextW = { 30.0f, 30.0f };
        RowSpec b; b.stacked = false; b.chipTextW = { 30.0f };
        CardGeom g = layout(X0, X1, { a, b, a, b }, 400.0f);
        CHECK(g.shown == MAX_ROWS);
        for (int i = 1; i < g.shown; ++i) CHECK(std::fabs(g.rows[i].row.t - (g.rows[i - 1].row.b + ROW_GAP)) < 0.01f);
        CHECK(std::fabs(g.h - (g.rows.back().row.b + BOTTOM)) < 0.01f);

        CardGeom tight = layout(X0, X1, { a, a, a }, 130.0f);          // the second row would not fit under 130
        CHECK(tight.shown == 1 && tight.h <= 130.0f);
        CardGeom one = layout(X0, X1, { a }, 20.0f);                    // the first row is always kept
        CHECK(one.shown == 1);
        CHECK(layout(X0, X1, {}, 260.0f).shown == 0);
        CHECK(rowsThatFit({ a, a, a }, 130.0f) == 1);
        CHECK(std::fabs(cardHeight({ a, b }, 260.0f) - layout(X0, X1, { a, b }, 260.0f).h) < 0.01f);   // height is width-independent
        CHECK(std::fabs(layout(0, 300, { a, b }, 260.0f).h - layout(0, 700, { a, b }, 260.0f).h) < 0.01f);
    }

    // ---- what is drawn is what is clickable: every chip lies inside its row, rows never overlap
    {
        RowSpec a; a.stacked = true;  a.chipTextW = { 35.0f, 60.0f, 40.0f };
        RowSpec b; b.stacked = false; b.chipTextW = { 30.0f, 32.0f };
        CardGeom g = layout(X0, X1, { a, b, a }, 400.0f);
        for (size_t i = 0; i < g.rows.size(); ++i) {
            for (const R& c : g.rows[i].chips) {
                CHECK(c.l >= X0 && c.r <= X1 && c.t >= g.rows[i].row.t - 0.01f && c.b <= g.rows[i].row.b + 0.01f);
            }
            if (i) CHECK(!overlaps(g.rows[i].row, g.rows[i - 1].row));
        }
    }

    // ---- hub sparkle: inside the 200 px hover pill, clear of the unread chip on the left and the tray badge on the right
    {
        const float x0 = 350.0f;                                         // a 200 px pill centred in 900
        SparkGeom s = spark(x0, 30.0f);
        CHECK(s.hit.l > x0 + 97.0f);                                     // unread chip (3 icons, "+10") ends near x0+98
        CHECK(s.hit.r < x0 + 200.0f - 56.0f);                            // mini visualizer starts near x1 - 56
        CHECK(s.hit.contains(s.cx, s.cy));
        CHECK(s.size >= 12.0f && s.size <= 17.0f);
        CHECK(spark(x0, 10.0f).size == 12.0f && spark(x0, 80.0f).size == 17.0f);
    }

    // ---- model helpers
    {
        CHECK(stackedKind(Kind::Reply) && !stackedKind(Kind::Code) && !stackedKind(Kind::Download));
        CHECK(glyphOf(Kind::Reply) == Glyph::Message && glyphOf(Kind::Play) == Glyph::Play);
        CHECK(std::string(kindName(Kind::Reply)) == "reply" && std::string(kindName(Kind::Paste)) == "paste");
        for (Kind k : { Kind::Reply, Kind::Code, Kind::Download, Kind::Paste, Kind::Play }) CHECK(*peekWord(k) != L'\0');
        CHECK(PEEK_W > PEEK_H);
    }

    std::printf("%d checks, %d failed\n", g_n, g_fail);
    return g_fail ? 1 : 0;
}
