#pragma once
// Apps.h -- the "Apps" tile: a launcher for the programs that are built into this exe (Reminders, Mission Control, ...).
//
//   * It is a window of its own, like Spaces: pull the notch down to the selector, pick "Apps", let go, and the panel
//     grows out of the circle. Light frosted panel, "Applications" title, category chips, a grid of icons.
//   * Click an icon to open that app (the panel closes first, then the app opens). Click a chip to filter by category.
//   * Esc, the x, or a click anywhere off the panel closes it.
//
// Self-contained: owns its window, its own Direct2D surface and its own input. Overlay only calls open() / tick() /
// onEscape() / keepOnTop() / animating() / shutdown() -- the same contract as Spaces.
//
// TO ADD ANOTHER BUILT-IN APP: add one line to kApps[] at the top of Apps.cpp (name, category, icon, launch function) and,
// if it needs a new picture, one case in Apps::drawIcon().

#include <windows.h>
#include <d2d1.h>
#include <d2d1helper.h>
#include <dwrite.h>
#include <wrl/client.h>
#include <string>
#include <vector>
#include "Pull.h"
#include "PullIcon.h"      // pull::Spring, pull::Box

class Apps {
public:
    ~Apps() { shutdown(); }

    void open(int centreX, int centreY);      // screen coords of where the pull circle was let go
    void close();                             // animates away (an app that was clicked opens once it is gone)
    bool isOpen() const { return open_; }
    bool animating() const;                   // Overlay uses this to keep its timer fast
    void tick(double dt);                     // every Overlay tick
    bool onEscape();                          // true if Esc was used up here
    void keepOnTop();
    void shutdown();

private:
    struct Chip { std::wstring label; int filter = -1; pull::Box box; };   // filter: -1 = all, else index into cats_

    // ---- window ----
    static LRESULT CALLBACK WndProcStatic(HWND, UINT, WPARAM, LPARAM);
    LRESULT wndProc(HWND, UINT, WPARAM, LPARAM);
    bool ensureWindow();
    bool initD2D();
    void buildChips();
    void render();
    void present();
    float textWidth(IDWriteTextFormat* fmt, const std::wstring& s) const;

    // ---- geometry (window-local coords) ----
    float panelH() const;
    pull::Box panelBox() const;
    pull::Box closeBox() const;
    pull::Box cellBox(int slot) const;
    RECT      panelScreen() const;
    std::vector<int> visibleApps() const;     // indices into kApps[] that pass the current chip filter
    int  cellAt(float x, float y) const;      // an app index, or -1
    int  chipAt(float x, float y) const;      // index into chips_, or -1
    bool appAvailable(int app) const;
    void drawIcon(int app, float cx, float cy, float size, float a);
    void launch(int app);

    HWND hwnd_ = nullptr;
    bool open_ = false, closing_ = false, dirty_ = true;
    POINT pos_{ 0, 0 };                       // window's top-left on screen
    int   rows_ = 2;                          // grid rows the panel is sized for (fixed while open: no jumping on a filter)
    Microsoft::WRL::ComPtr<ID2D1Layer> balloonLayer_;   // reused every frame
    pullicon::IconSet icons_;                 // liquid-glass tile bitmaps (this window's render target)
    float fromX_ = 0, fromY_ = 0;             // window-local: where the circle was let go (the balloon starts there)

    int   filter_ = -1;                       // chosen chip (-1 = All)
    int   hoverApp_ = -1, hoverChip_ = -1, pressApp_ = -1;
    bool  closeHot_ = false;
    int   pendingLaunch_ = -1;                // clicked: opens once the panel has finished closing
    double launchWait_ = 0;
    bool  btnWas_ = false;                    // global mouse polling (click off)

    std::vector<std::wstring> cats_;          // the categories present, in order
    std::vector<Chip> chips_;
    pull::Spring t_;                          // open / close
    std::vector<pull::Spring> hov_;           // one hover spring per app

    // Direct2D surface
    Microsoft::WRL::ComPtr<ID2D1Factory> d2d_;
    Microsoft::WRL::ComPtr<IDWriteFactory> dw_;
    Microsoft::WRL::ComPtr<ID2D1DCRenderTarget> rt_;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fTitle_, fChip_, fLabel_;
    HDC memDC_ = nullptr; HBITMAP dib_ = nullptr; void* bits_ = nullptr; HGDIOBJ oldBm_ = nullptr;
    bool classReg_ = false, d2dOk_ = false;
};
