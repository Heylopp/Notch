#pragma once
// UnreadCenter.h -- the notch's "unread notifications" model and its layout math.
//
// Deliberately free of windows.h so it can be unit-tested anywhere (tests/test_unread.cpp).
//
//  * Store    : every notification that reaches the notch is kept here until it is opened,
//               cleared, expires, or its app is brought to the front by the user.
//  * chip()   : geometry of the compact hover indicator -- up to 3 overlapping app icons + "+N",
//               the same "compact leading + trailing" idea as Apple's Dynamic Island.
//  * list()   : geometry of the expanded list (header with "Clear", then one row per notification).
//
// Renderer (drawing) and Overlay (hit-testing) BOTH call chip()/list(), so what is drawn and what
// is clickable can never drift apart -- the bug class PROJECT_STATE.md keeps warning about.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace unread {

constexpr int    MAX_ITEMS        = 40;      // oldest are dropped beyond this
constexpr int    MAX_ICONS        = 3;       // overlapping icons in the compact chip
constexpr int    MAX_ROWS         = 5;       // rows visible in the expanded list
constexpr double MAX_AGE_SECONDS  = 6 * 3600.0;
constexpr double LIST_OPEN_SECONDS = 4.0;    // list closes this long after the cursor leaves it

// compact chip (hover pill)
constexpr float CHIP_PAD      = 13.0f;       // from the pill's left edge to the first icon
constexpr float CHIP_OVERLAP  = 6.0f;        // how far each icon tucks under the previous one
constexpr float CHIP_TEXT_GAP = 6.0f;
constexpr float CHIP_CHAR_W   = 7.6f;        // Segoe UI Semibold 13px, "+" and digits

// expanded list
constexpr float LIST_TOP      = 8.0f;
constexpr float LIST_HEADER_H = 24.0f;
constexpr float LIST_ROW_H    = 44.0f;
constexpr float LIST_BOTTOM   = 10.0f;
constexpr float LIST_PAD      = 14.0f;
constexpr float LIST_AVATAR   = 30.0f;
constexpr float LIST_TEXT_GAP = 10.0f;
constexpr float LIST_AGE_W    = 30.0f;
constexpr float LIST_CLEAR_W  = 46.0f;

struct R {
    float l = 0, t = 0, r = 0, b = 0;
    bool contains(float x, float y) const { return x >= l && x < r && y >= t && y < b; }
};

// ---------------------------------------------------------------- the store
struct Entry {
    uint64_t seq = 0;
    std::wstring key;        // app identity (AUMID, else app name)
    std::wstring appName;    // may be empty
    double at = 0.0;         // steady-clock seconds
    std::shared_ptr<void> data; // the NotifEvent (opaque here)
};

struct Group {
    std::wstring key, appName;
    int count = 0;
    size_t newest = 0;       // index into Store::items() of this app's newest entry
};

class Store {
public:
    uint64_t add(std::wstring key, std::wstring appName, double at, std::shared_ptr<void> data) {
        Entry e;
        e.seq = ++seq_;
        e.key = std::move(key);
        e.appName = std::move(appName);
        e.at = at;
        e.data = std::move(data);
        items_.insert(items_.begin(), std::move(e));          // newest first
        if ((int)items_.size() > MAX_ITEMS) items_.erase(items_.begin() + MAX_ITEMS, items_.end());
        return items_.front().seq;
    }

    bool empty() const { return items_.empty(); }
    size_t size() const { return items_.size(); }
    const std::vector<Entry>& items() const { return items_; }

    // One group per app, ordered by each app's newest notification (newest app first).
    std::vector<Group> groups() const {
        std::vector<Group> out;
        for (size_t i = 0; i < items_.size(); ++i) {
            const Entry& e = items_[i];
            auto it = std::find_if(out.begin(), out.end(), [&](const Group& g) { return g.key == e.key; });
            if (it == out.end()) {
                Group g; g.key = e.key; g.appName = e.appName; g.count = 1; g.newest = i;
                out.push_back(std::move(g));
            } else {
                ++it->count;
                if (it->appName.empty()) it->appName = e.appName;
            }
        }
        return out;
    }
    int groupCount() const { return (int)groups().size(); }

    bool removeSeq(uint64_t seq) {
        auto it = std::find_if(items_.begin(), items_.end(), [&](const Entry& e) { return e.seq == seq; });
        if (it == items_.end()) return false;
        items_.erase(it);
        return true;
    }
    bool removeData(const void* p) {
        auto it = std::find_if(items_.begin(), items_.end(), [&](const Entry& e) { return e.data.get() == p; });
        if (it == items_.end()) return false;
        items_.erase(it);
        return true;
    }
    int removeKey(const std::wstring& key) {
        size_t before = items_.size();
        items_.erase(std::remove_if(items_.begin(), items_.end(), [&](const Entry& e) { return e.key == key; }), items_.end());
        return (int)(before - items_.size());
    }
    void clear() { items_.clear(); }
    int expire(double now, double maxAge) {
        size_t before = items_.size();
        items_.erase(std::remove_if(items_.begin(), items_.end(), [&](const Entry& e) { return now - e.at > maxAge; }), items_.end());
        return (int)(before - items_.size());
    }

private:
    std::vector<Entry> items_;
    uint64_t seq_ = 0;
};

// ---------------------------------------------------------------- labels
inline std::wstring countLabel(size_t n) {          // "+3"; capped so the chip never gets wide
    if (n > 99) n = 99;
    return L"+" + std::to_wstring(n);
}

inline std::wstring ageLabel(double seconds) {      // "now", "4m", "2h", "1d"
    if (seconds < 45.0) return L"now";
    if (seconds < 3600.0) return std::to_wstring(std::max(1, (int)std::floor(seconds / 60.0))) + L"m";
    if (seconds < 86400.0) return std::to_wstring((int)std::floor(seconds / 3600.0)) + L"h";
    return std::to_wstring((int)std::floor(seconds / 86400.0)) + L"d";
}

// ---------------------------------------------------------------- compact chip geometry
struct ChipGeom {
    R hit;                       // clickable rectangle (client coords)
    int icons = 0;
    float icon = 0, cy = 0;
    float iconCx[MAX_ICONS] = {};
    float textX = 0, textW = 0;
};

// x0 = pill's left edge, pillH = pill height (client coords, pill hangs from y = 0)
inline ChipGeom chip(float x0, float pillH, int groups, int labelChars) {
    ChipGeom g;
    g.icons = std::clamp(groups, 0, MAX_ICONS);
    g.icon = std::clamp(pillH * 0.6f, 12.0f, 20.0f);
    g.cy = pillH / 2.0f;
    const float step = g.icon - CHIP_OVERLAP;
    const float left = x0 + CHIP_PAD;
    for (int i = 0; i < g.icons; ++i) g.iconCx[i] = left + g.icon / 2.0f + (float)i * step;
    const float right = left + g.icon + (float)std::max(0, g.icons - 1) * step;
    g.textX = right + CHIP_TEXT_GAP;
    g.textW = (float)labelChars * CHIP_CHAR_W;
    g.hit = R{ left - 6.0f, 0.0f, g.textX + g.textW + 8.0f, pillH + 8.0f };
    return g;
}

// ---------------------------------------------------------------- expanded list geometry
inline int visibleRows(int items, float maxH) {
    if (items <= 0) return 0;
    int fit = (int)std::floor((maxH - LIST_TOP - LIST_HEADER_H - LIST_BOTTOM) / LIST_ROW_H);
    fit = std::clamp(fit, 1, MAX_ROWS);
    return std::min(items, fit);
}

inline float listHeight(int items, float maxH) {
    const int rows = std::max(1, visibleRows(items, maxH));
    return LIST_TOP + LIST_HEADER_H + (float)rows * LIST_ROW_H + LIST_BOTTOM;
}

// pixel width available to a row's title/body text at pill width W
inline float rowTextWidth(float W) {
    return W - 2.0f * LIST_PAD - LIST_AVATAR - LIST_TEXT_GAP - LIST_AGE_W - 6.0f;
}

struct ListGeom {
    int rows = 0;
    R header, clear;
    R row[MAX_ROWS];
    float textL = 0, textR = 0, ageL = 0;
};

inline ListGeom list(float x0, float x1, float y0, int rows) {
    ListGeom g;
    g.rows = std::clamp(rows, 0, MAX_ROWS);
    g.header = R{ x0 + LIST_PAD, y0 + LIST_TOP, x1 - LIST_PAD, y0 + LIST_TOP + LIST_HEADER_H };
    g.clear  = R{ g.header.r - LIST_CLEAR_W, g.header.t, g.header.r, g.header.b };
    const float top = y0 + LIST_TOP + LIST_HEADER_H;
    for (int i = 0; i < g.rows; ++i)
        g.row[i] = R{ x0, top + (float)i * LIST_ROW_H, x1, top + (float)(i + 1) * LIST_ROW_H };
    g.textL = x0 + LIST_PAD + LIST_AVATAR + LIST_TEXT_GAP;
    g.textR = x1 - LIST_PAD - LIST_AGE_W - 6.0f;
    g.ageL  = x1 - LIST_PAD - LIST_AGE_W;
    return g;
}

} // namespace unread
