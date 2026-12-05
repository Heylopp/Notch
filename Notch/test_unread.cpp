// g++ -std=c++17 -I.. tests/test_unread.cpp -o test_unread && ./test_unread
#include "UnreadCenter.h"
#include <cstdio>

static int g_fail = 0, g_n = 0;
#define CHECK(c) do { ++g_n; if (!(c)) { ++g_fail; std::printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

int main() {
    using namespace unread;
    Store s;
    CHECK(s.empty());
    auto d1 = std::make_shared<int>(1), d2 = std::make_shared<int>(2), d3 = std::make_shared<int>(3);
    auto d4 = std::make_shared<int>(4), d5 = std::make_shared<int>(5);
    s.add(L"discord", L"Discord", 10, d1);
    s.add(L"discord", L"", 11, d2);
    s.add(L"whatsapp", L"WhatsApp", 12, d3);
    s.add(L"discord", L"Discord", 13, d4);
    s.add(L"whatsapp", L"WhatsApp", 14, d5);

    // 3 Discord + 2 WhatsApp -> "+5", two icons; WhatsApp is newest so it leads
    CHECK(s.size() == 5);
    auto g = s.groups();
    CHECK(g.size() == 2);
    CHECK(g[0].key == L"whatsapp" && g[0].count == 2);
    CHECK(g[1].key == L"discord" && g[1].count == 3);
    CHECK(s.items()[g[0].newest].data.get() == d5.get());
    CHECK(s.items()[g[1].newest].data.get() == d4.get());
    CHECK(countLabel(s.size()) == L"+5");
    CHECK(countLabel(3) == L"+3");
    CHECK(countLabel(250) == L"+99");

    // group order follows recency, not first-seen
    s.add(L"discord", L"Discord", 15, std::make_shared<int>(6));
    CHECK(s.groups()[0].key == L"discord");

    // removal
    CHECK(s.removeData(d5.get()));
    CHECK(!s.removeData(d5.get()));
    CHECK(s.size() == 5);
    CHECK(s.removeKey(L"discord") == 4);
    CHECK(s.size() == 1 && s.groups()[0].key == L"whatsapp");
    CHECK(s.removeSeq(s.items()[0].seq));
    CHECK(s.empty());

    // cap
    for (int i = 0; i < 60; ++i) s.add(L"a", L"A", i, nullptr);
    CHECK((int)s.size() == MAX_ITEMS);
    CHECK(s.items().front().at == 59);       // newest kept
    CHECK(s.expire(100.0, 50.0) > 0);
    CHECK(s.items().back().at >= 50.0);
    s.clear();
    CHECK(s.empty());

    // labels
    CHECK(ageLabel(3) == L"now");
    CHECK(ageLabel(60) == L"1m");
    CHECK(ageLabel(59 * 60) == L"59m");
    CHECK(ageLabel(2 * 3600 + 5) == L"2h");
    CHECK(ageLabel(3 * 86400) == L"3d");

    // chip geometry: icons overlap, count sits after the last icon, hit covers both
    ChipGeom c = chip(100.0f, 30.0f, 2, 2);
    CHECK(c.icons == 2);
    CHECK(std::fabs(c.icon - 18.0f) < 0.01f);
    CHECK(c.iconCx[1] - c.iconCx[0] < c.icon);           // overlapping
    CHECK(c.iconCx[1] - c.iconCx[0] > 0);
    CHECK(c.textX > c.iconCx[1] + c.icon / 2.0f);
    CHECK(c.hit.contains(c.iconCx[0], 15.0f));
    CHECK(c.hit.contains(c.textX + 4.0f, 15.0f));
    CHECK(!c.hit.contains(c.hit.r + 1.0f, 15.0f));
    CHECK(!c.hit.contains(c.hit.l - 1.0f, 15.0f));
    CHECK(chip(0, 30, 9, 3).icons == MAX_ICONS);           // never more than 3 icons
    CHECK(chip(0, 30, 0, 0).icons == 0);
    CHECK(chip(0, 6, 1, 2).icon >= 12.0f);                  // tiny pill: icon stays sane

    // list geometry
    CHECK(visibleRows(0, 300) == 0);
    CHECK(visibleRows(2, 300) == 2);
    CHECK(visibleRows(30, 300) == MAX_ROWS);
    CHECK(visibleRows(30, 100) >= 1);                        // always at least one row when there are items
    float H = listHeight(3, 300);
    CHECK(std::fabs(H - (LIST_TOP + LIST_HEADER_H + 3 * LIST_ROW_H + LIST_BOTTOM)) < 0.01f);
    CHECK(listHeight(0, 300) > 0);
    ListGeom lg = list(50.0f, 410.0f, 0.0f, 3);
    CHECK(lg.rows == 3);
    CHECK(lg.row[0].t == LIST_TOP + LIST_HEADER_H);
    CHECK(lg.row[1].t == lg.row[0].b);
    CHECK(lg.row[2].b <= H - LIST_BOTTOM + 0.01f);
    CHECK(lg.clear.r == lg.header.r && lg.clear.l < lg.clear.r);
    CHECK(lg.textR > lg.textL);
    CHECK(rowTextWidth(360.0f) > 100.0f);
    CHECK(!lg.row[0].contains(49.0f, 40.0f) && lg.row[0].contains(60.0f, 40.0f));
    CHECK(list(0, 100, 0, 99).rows == MAX_ROWS);

    std::printf("%d checks, %d failed\n", g_n, g_fail);
    return g_fail ? 1 : 0;
}
