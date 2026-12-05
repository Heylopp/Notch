#pragma once
// Spaces.h -- the "Spaces" tile: group several real windows into ONE window.
//
//   * The Space is a window of its own (same look / close dot / outline as the Settings popup).
//   * Header: red close dot + one icon chip per grouped window (click = choose / switch, drag a chip out = take it out).
//   * Collapsed: a 2D coverflow of live-ish previews. The chosen preview nearly fills the Space and has the exact shape of the opened
//     window; the neighbours peek in behind it. Scroll or click a neighbour to choose, click the chosen one to open it.
//   * Opened: the Space grows and the REAL window sits in a window-shaped hole of the Space (the Space window has a real hole in its
//     region, so mouse, keyboard and file drag & drop go straight to the app). Click off the Space or press Esc: it shrinks back.
//   * Drag any window onto the Space to add it. Drag a preview / chip / the opened window out of the Space to take it out again.
//   * Closing the Space releases every window back to where it was.
//
// Self-contained: owns its window, its own Direct2D surface and its own input. Overlay only calls open() / tick() /
// onEscape() / keepOnTop() / animating() / shutdown().

#include <windows.h>
#include <d2d1.h>
#include <d2d1helper.h>
#include <dwrite.h>
#include <wrl/client.h>
#include <string>
#include <vector>
#include <cstdint>
#include "Pull.h"
#include "PullIcon.h"      // pull::Spring, pull::Box, pull::CLOSE_DOT_R

class Spaces {
public:
    ~Spaces() { shutdown(); }

    void open(int centreX, int centreY);      // screen coords of where the pull circle was let go
    void close();                             // animates away, releasing every window
    bool isOpen() const { return open_; }
    bool animating() const;                   // Overlay uses this to keep its timer fast
    void tick(double dt);                     // every Overlay tick
    bool onEscape();                          // true if Esc was used up here
    void keepOnTop();
    void shutdown();                          // releases every window, destroys the window

private:
    struct Item {
        HWND hwnd = nullptr;
        WINDOWPLACEMENT orig{};               // where it lived before it joined
        std::wstring title;
        bool wasTop = false;                  // was it an always-on-top window before
        bool parked = false;
        int tw = 0, th = 0;                   // thumbnail size
        std::vector<uint32_t> px;             // thumbnail pixels (BGRA, alpha forced to 255)
        Microsoft::WRL::ComPtr<ID2D1Bitmap> bmp;
        std::vector<uint32_t> iconPx;         // 32x32 premultiplied BGRA (empty = no icon)
        Microsoft::WRL::ComPtr<ID2D1Bitmap> iconBmp;
        float born = 0.0f;                    // 0 -> 1: the preview pops in when the window was added
        double capDelay = 0.0;                // > 0: re-capture shortly (after it was resized into the Space)
    };
    struct Layout { pull::Box bub, content; float rad = 30; };

    // ---- window ----
    static LRESULT CALLBACK WndProcStatic(HWND, UINT, WPARAM, LPARAM);
    LRESULT wndProc(HWND, UINT, WPARAM, LPARAM);
    bool ensureWindow();
    bool initD2D();
    void render();
    void present();
    void applyRegion(bool hole);              // the Space window gets a real hole while a window is inside it

    // ---- geometry (window-local coords; the bubble is centred in the window) ----
    Layout layout() const;
    pull::Box closeBox(const Layout&) const;
    pull::Box chipBox(const Layout&, int i) const;
    int       chipAt(float x, float y) const;
    pull::Box holeLocal() const;              // the opened window's area at full size
    RECT      holeScreen() const;
    RECT      bubbleScreen() const;
    bool cardPose(const Layout&, int i, D2D1_RECT_F& out, float& ad, float& alpha) const;
    int  cardAt(float x, float y) const;

    // ---- items ----
    bool eligible(HWND h) const;
    HWND windowAt(POINT pt) const;
    bool hasWindow(HWND h) const;
    void addWindow(HWND h);
    void releaseItem(int idx, bool restorePlacement);
    void releaseAll();
    void capture(Item& it);
    void grabIcon(Item& it);
    void park(Item& it);
    void placeInto(int idx);
    void expand(int idx);
    void switchTo(int idx);
    void collapse();
    bool expandedNow() const { return expandIdx_ >= 0 && e_.target > 0.5f; }

    HWND hwnd_ = nullptr;
    bool open_ = false, closing_ = false, dirty_ = true;
    POINT pos_{0, 0};                         // window's top-left on screen
    POINT grab_{0, 0};
    bool  drag_ = false, closeHot_ = false;
    int   hotChip_ = -1;
    bool  rgnHole_ = false;                   // the window region currently has the hole cut out
    int   EW_ = 900, EH_ = 620;               // the opened size (fits the screen)
    float colW_ = 540.0f, colH_ = 380.0f;     // the collapsed size (same stage shape as the opened window)
    Microsoft::WRL::ComPtr<ID2D1Layer> balloonLayer_;   // reused every frame
    pullicon::IconSet icons_;                 // liquid-glass tile bitmaps (this window's render target)
    float fromX_ = 0, fromY_ = 0;             // window-local: where the circle was let go (the balloon starts there)

    std::vector<Item> items_;
    int   sel_ = 0;                           // chosen preview
    int   expandIdx_ = -1;                    // the window that is open (or opening)
    bool  placed_ = false;                    // its real window is now inside the Space
    int   pressCard_ = -1, pressChip_ = -1;   // held down on a preview / a chip
    float wheelAcc_ = 0.0f; ULONGLONG wheelT_ = 0;
    // t_: open/close  e_: collapsed 0 .. opened 1  selF_: carousel position  fill_: how much of the stage the chosen preview covers
    // hint_: a window is being dragged (glow)  over_: it is over the Space (grows, says "drop")
    pull::Spring t_, e_, selF_, fill_, hint_, over_;
    std::wstring dragTitle_;

    // global mouse polling (drag in / click off)
    bool  btnWas_ = false;
    HWND  cand_ = nullptr;
    RECT  candRect0_{0, 0, 0, 0};
    double capTimer_ = 0;

    // Direct2D surface
    Microsoft::WRL::ComPtr<ID2D1Factory> d2d_;
    Microsoft::WRL::ComPtr<IDWriteFactory> dw_;
    Microsoft::WRL::ComPtr<ID2D1DCRenderTarget> rt_;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fTitle_, fLabel_, fSmall_, fBig_;
    HDC memDC_ = nullptr; HBITMAP dib_ = nullptr; void* bits_ = nullptr; HGDIOBJ oldBm_ = nullptr;
    bool classReg_ = false, d2dOk_ = false;
};
