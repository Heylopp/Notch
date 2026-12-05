#pragma once
// TrayLayout.h -- where everything on the tray card sits. Pure geometry (no Windows, no drawing), so it is
// unit-tested on its own (test_tray_layout.cpp). Renderer::drawTray draws from it and Overlay hit-tests with it,
// so what you see and what you can click can never drift apart.
//
// All numbers are client-window pixels. The card hangs from the top edge, centred on the window.
//
//   +----------------------------------------------------------+
//   |  Tray                                  3 items    [dir]  |   header
//   |                                                          |
//   |  [icon ]  [icon ]  [icon ]  [icon ]  [ +N  ]             |   up to SLOTS tiles, fixed pitch
//   |  name     name     name     name     More                |
//   +----------------------------------------------------------+
//
// Tiles sit at fixed slots, so nothing reflows while the card is still growing open or when a file arrives.
// More than SLOTS files: the last slot turns into a "+N" tile (click = open the folder).

#include <algorithm>
#include <vector>

namespace trayui {

constexpr float W = 460.0f, H = 176.0f;      // the card (pill) at full size -- must fit inside WINDOW_W / WINDOW_H
constexpr float R = 36.0f;                   // bottom corner radius of the card
constexpr float PAD_X = 26.0f;

constexpr float HEADER_Y = 20.0f, HEADER_H = 24.0f;
constexpr float FOLDER_BTN = 28.0f;          // the "open folder" button, right end of the header

constexpr int   SLOTS = 5;
constexpr float TILES_Y = 58.0f, TILE_W = 72.0f, TILE_H = 92.0f, TILE_R = 16.0f;
constexpr float ICON = 48.0f, ICON_TOP = 9.0f;
constexpr float LABEL_TOP = 64.0f, LABEL_H = 18.0f;
constexpr float DROP_R = 20.0f;              // corner radius of the empty-state drop area

// What the cursor is over: a chip index (>= 0) or one of these.
constexpr int HOVER_NONE = -1, HOVER_OVERFLOW = -2, HOVER_FOLDER = -3;

struct Box {
    float l = 0, t = 0, r = 0, b = 0;
    float w()  const { return r - l; }
    float h()  const { return b - t; }
    float cx() const { return (l + r) * 0.5f; }
    float cy() const { return (t + b) * 0.5f; }
    bool contains(float x, float y) const { return x >= l && x < r && y >= t && y < b; }
};

struct Layout {
    Box pill;                    // the whole card
    Box title, count;            // header text
    Box folder;                  // "open folder" button
    Box drop;                    // empty-state drop area (same band the tiles use)
    std::vector<Box> chips;      // one per visible file, in file order (chip i == file i)
    bool overflow = false;       // more files than fit: the last slot is a "+N" tile
    int  overflowN = 0;          // N in "+N"
    Box  overflowBox;
};

inline Layout compute(int fileCount, float windowW) {
    Layout L;
    const float cx = windowW * 0.5f;
    L.pill = { cx - W * 0.5f, 0.0f, cx + W * 0.5f, H };
    const float x0 = L.pill.l + PAD_X, x1 = L.pill.r - PAD_X;

    L.folder = { x1 - FOLDER_BTN, HEADER_Y + HEADER_H * 0.5f - FOLDER_BTN * 0.5f, x1, HEADER_Y + HEADER_H * 0.5f + FOLDER_BTN * 0.5f };
    L.title  = { x0, HEADER_Y, x0 + 160.0f, HEADER_Y + HEADER_H };
    L.count  = { L.folder.l - 8.0f - 120.0f, HEADER_Y, L.folder.l - 8.0f, HEADER_Y + HEADER_H };
    L.drop   = { x0, TILES_Y, x1, TILES_Y + TILE_H };

    const float pitch = ((x1 - x0) - SLOTS * TILE_W) / float(SLOTS - 1) + TILE_W;
    auto slot = [&](int i) { const float l = x0 + i * pitch; return Box{ l, TILES_Y, l + TILE_W, TILES_Y + TILE_H }; };

    int shown = std::min(std::max(fileCount, 0), SLOTS);
    if (fileCount > SLOTS) {
        shown = SLOTS - 1;
        L.overflow = true;
        L.overflowN = fileCount - shown;
        L.overflowBox = slot(SLOTS - 1);
    }
    for (int i = 0; i < shown; ++i) L.chips.push_back(slot(i));
    return L;
}

// Chip index, HOVER_FOLDER, HOVER_OVERFLOW, or HOVER_NONE.
inline int hit(const Layout& L, float x, float y) {
    if (L.folder.contains(x, y)) return HOVER_FOLDER;
    for (size_t i = 0; i < L.chips.size(); ++i)
        if (L.chips[i].contains(x, y)) return (int)i;
    if (L.overflow && L.overflowBox.contains(x, y)) return HOVER_OVERFLOW;
    return HOVER_NONE;
}

} // namespace trayui
