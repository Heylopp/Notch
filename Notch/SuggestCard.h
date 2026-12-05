#pragma once
// SuggestCard.h -- the data model and layout math of the notch's suggestion card.
//
// Deliberately free of windows.h so it can be unit-tested anywhere (tests/test_suggestcard.cpp).
// Renderer (drawing) and Overlay (hit-testing) BOTH call layout(), so what is drawn and what is
// clickable can never drift apart -- the same rule as UnreadCenter.h.
//
// A card is a short list of ROWS. A row is one suggestion:
//   * stacked row  (a reply):   [avatar] sender            <- head
//                               [  lmao ] [ haha 💀 ] [ yeah down ]   <- chips under the text
//   * action row   (copy code, open download, paste, play again):
//                               [glyph ] title                [ Open ] [ Show ]   <- chips on the right
// plus a "peek": a tiny pill that only says "something is here" (the Pulse tier).

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>
#include "Brain.h"

namespace sg {

enum class Kind  { Reply, Code, Download, Paste, Play, App };
enum class Act   { PasteText, CopyText, OpenFile, ShowFile, PasteClipboard, PlayAgain };
enum class Glyph { Message, Code, Download, Paste, Play, Sparkle };

inline const char* kindName(Kind k) {          // the key the gate learns acceptance rates under
    switch (k) {
        case Kind::Reply: return "reply";   case Kind::Code: return "code";   case Kind::Download: return "download";
        case Kind::Paste: return "paste";   case Kind::Play: return "play";   case Kind::App: return "app";
    }
    return "?";
}
inline Glyph glyphOf(Kind k) {
    switch (k) {
        case Kind::Reply: return Glyph::Message; case Kind::Code: return Glyph::Code; case Kind::Download: return Glyph::Download;
        case Kind::Paste: return Glyph::Paste;   case Kind::Play: return Glyph::Play;   case Kind::App: return Glyph::Sparkle;
    }
    return Glyph::Sparkle;
}
inline bool stackedKind(Kind k) { return k == Kind::Reply; }

struct Chip {
    std::wstring label;          // what the button says (cut to fit when drawn)
    std::wstring why;            // shown in place of the subtitle while the cursor is on the chip
    Act act = Act::CopyText;
    std::wstring arg;            // text to insert / path to open
};

struct Item {
    uint64_t id = 0;
    Kind kind = Kind::Reply;
    std::string dedupe;                    // same key = the same suggestion (replaces the older one)
    std::wstring title, subtitle;
    std::vector<Chip> chips;
    double created = 0, expires = 0;       // steady-clock seconds
    float confidence = 0.f;
    brain::Tier tier = brain::Tier::Silent;
    bool shownLoud = false;                // it was displayed as a Pop or a Pulse
    bool resolved = false;                 // accepted / dismissed / counted as ignored: feedback is only given once
    bool forced = false;                   // made by test mode: never teaches the brain, never auto-sends

    // where it came from (Reply / Code): lets a click on the head open that chat, and a chip find its window
    std::string contact;
    std::string learnKey;                  // what the brain should adjust on accept / dismiss (app exe, "src\x1Fdst", track key)
    std::wstring appName, incoming;
    std::shared_ptr<void> source;          // the NotifEvent, opaque here
};

// ---------------------------------------------------------------- layout
constexpr float PAD_X       = 14.0f;
constexpr float TOP         = 10.0f;
constexpr float BOTTOM      = 12.0f;
constexpr float ROW_GAP     = 8.0f;
constexpr float ICON        = 34.0f;
constexpr float TEXT_GAP    = 11.0f;
constexpr float HEAD_H      = 40.0f;     // stacked row: head height
constexpr float ACTION_H    = 46.0f;     // action row height
constexpr float STACK_GAP   = 7.0f;      // head -> chips
constexpr float CHIP_H      = 28.0f;
constexpr float CHIP_GAP    = 7.0f;
constexpr float CHIP_PADX   = 13.0f;
constexpr float CHIP_MIN_W  = 44.0f;
constexpr int   MAX_ROWS    = 3;

constexpr float PEEK_W = 88.0f, PEEK_H = 26.0f;

struct R {
    float l = 0, t = 0, r = 0, b = 0;
    bool contains(float x, float y) const { return x >= l && x < r && y >= t && y < b; }
    float w() const { return r - l; }
    float h() const { return b - t; }
};

struct RowSpec {
    bool stacked = false;
    std::vector<float> chipTextW;          // measured width of each chip's label
};

struct RowGeom {
    R row;                  // the whole row, full card width
    R icon;                 // avatar / glyph tile
    R head;                 // icon + text: a click here opens the source (the chat)
    float textL = 0, textR = 0;   // column the title/subtitle live in
    float titleY = 0, subY = 0;   // top of the title / subtitle lines
    float cy = 0;                 // vertical centre of the head
    std::vector<R> chips;
};

struct CardGeom {
    float h = 0;
    int shown = 0;                         // how many of the requested rows fit
    std::vector<RowGeom> rows;
};

inline float rowHeight(const RowSpec& s) { return s.stacked ? HEAD_H + STACK_GAP + CHIP_H : ACTION_H; }

// x0..x1 = the card's left/right edge (client coords), the card hangs from y = 0. Rows that would not fit under
// `maxH` are left out (shown < specs.size()).
inline CardGeom layout(float x0, float x1, const std::vector<RowSpec>& specs, float maxH) {
    CardGeom g;
    float y = TOP;
    for (size_t i = 0; i < specs.size() && (int)i < MAX_ROWS; ++i) {
        const RowSpec& s = specs[i];
        const float rh = rowHeight(s);
        const float gap = i ? ROW_GAP : 0.0f;
        if (i && y + gap + rh + BOTTOM > maxH) break;
        y += gap;
        RowGeom r;
        r.row = R{ x0, y, x1, y + rh };
        const float headH = s.stacked ? HEAD_H : ACTION_H;
        r.cy = y + headH / 2.0f;
        r.icon = R{ x0 + PAD_X, r.cy - ICON / 2.0f, x0 + PAD_X + ICON, r.cy + ICON / 2.0f };
        r.textL = r.icon.r + TEXT_GAP;
        r.titleY = r.cy - 18.0f;
        r.subY = r.cy + 0.0f;

        if (s.stacked) {
            // chips sit under the text column, left-aligned with it
            const float avail = x1 - PAD_X - r.textL;
            r.textR = x1 - PAD_X;
            std::vector<float> w;
            float total = 0.0f;
            for (float tw : s.chipTextW) { w.push_back(std::max(CHIP_MIN_W, tw + 2.0f * CHIP_PADX)); total += w.back(); }
            total += CHIP_GAP * (float)std::max<size_t>(1, w.size()) - CHIP_GAP;
            if (total > avail && total > 0.0f) {
                const float k = (avail - CHIP_GAP * (float)(w.size() - 1)) / (total - CHIP_GAP * (float)(w.size() - 1));
                for (auto& v : w) v = std::max(CHIP_MIN_W, v * k);
            }
            float cx = r.textL;
            const float top = y + HEAD_H + STACK_GAP;
            for (float v : w) { r.chips.push_back(R{ cx, top, cx + v, top + CHIP_H }); cx += v + CHIP_GAP; }
            r.head = R{ x0, y, x1, y + HEAD_H };
        } else {
            // chips on the right edge of the head line; the text column takes what is left
            std::vector<float> w;
            float total = 0.0f;
            for (float tw : s.chipTextW) { w.push_back(std::max(CHIP_MIN_W, tw + 2.0f * CHIP_PADX)); total += w.back() + CHIP_GAP; }
            const float maxChips = (x1 - x0) * 0.5f - PAD_X;   // never let the buttons (and the edge padding) eat more than half the card
            if (total > maxChips && !w.empty()) {
                const float k = (maxChips - CHIP_GAP * (float)w.size()) / std::max(1.0f, total - CHIP_GAP * (float)w.size());
                total = 0.0f;
                for (auto& v : w) { v = std::max(CHIP_MIN_W, v * k); total += v + CHIP_GAP; }
            }
            float cx = x1 - PAD_X;
            std::vector<R> rects(w.size());
            for (size_t k = w.size(); k-- > 0;) { rects[k] = R{ cx - w[k], r.cy - CHIP_H / 2.0f, cx, r.cy + CHIP_H / 2.0f }; cx -= w[k] + CHIP_GAP; }
            r.chips = std::move(rects);
            r.textR = (w.empty() ? x1 - PAD_X : cx + CHIP_GAP - 6.0f);
            r.head = R{ x0, y, w.empty() ? x1 : r.chips.front().l - 4.0f, y + ACTION_H };
        }
        y += rh;
        g.rows.push_back(std::move(r));
    }
    g.shown = (int)g.rows.size();
    g.h = y + BOTTOM;
    return g;
}

// ---------------------------------------------------------------- hub sparkle + peek
// The hover pill ("the hub") shows a small sparkle with a count when suggestions are waiting. It sits right of the
// unread chip (which owns the left edge) and left of the mini visualizer / tray badge (right edge).
constexpr float SPARK_X = 112.0f;                  // from the pill's left edge to the sparkle's centre

struct SparkGeom { float cx = 0, cy = 0, size = 0; R hit; };

inline SparkGeom spark(float x0, float pillH) {
    SparkGeom g;
    g.size = std::clamp(pillH * 0.55f, 12.0f, 17.0f);
    g.cx = x0 + SPARK_X;
    g.cy = pillH / 2.0f;
    g.hit = R{ g.cx - 14.0f, 0.0f, g.cx + 14.0f, pillH + 8.0f };
    return g;
}

// One short word for the peek pill (Pulse tier), so it says what is waiting without asking for attention.
inline const wchar_t* peekWord(Kind k) {
    switch (k) {
        case Kind::Reply: return L"Reply";   case Kind::Code: return L"Code";   case Kind::Download: return L"Done";
        case Kind::Paste: return L"Paste";   case Kind::Play: return L"Again";   case Kind::App: return L"Open";
    }
    return L"";
}

// Height the card needs for these rows (does not depend on the width), and how many of them fit under maxH.
inline float cardHeight(const std::vector<RowSpec>& specs, float maxH) { return layout(0.0f, 400.0f, specs, maxH).h; }
inline int   rowsThatFit(const std::vector<RowSpec>& specs, float maxH) { return layout(0.0f, 400.0f, specs, maxH).shown; }

inline float textWidthOf(const RowGeom& r) { return std::max(0.0f, r.textR - r.textL); }

}  // namespace sg
