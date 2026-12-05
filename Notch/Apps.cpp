#include "Apps.h"
#include "PullIcon.h"
#include <windowsx.h>
#include <algorithm>
#include <cmath>
#include <cwchar>

using Microsoft::WRL::ComPtr;

// ---- the programs that are built into this exe (each one lives in its own source file and runs on its own thread) --------
void reminders_show();                     // reminders/src/main.cpp   : open / bring forward the Reminders window
bool missioncontrol_enabled();             // MissionControl/src/main.cpp
void missioncontrol_toggle();              // MissionControl/src/main.cpp : show / hide, as its hotkey does

namespace {
// ---- layout (px; the same fixed-pixel convention as the rest of Notch) -----------------------------------------------
constexpr int   MARGIN     = 28;                    // soft-shadow margin around the panel
constexpr int   PW         = 480;                   // panel width
constexpr int   HDR_H      = 54;                    // title row
constexpr int   CHIP_ROW_H = 40;                    // category chips row
constexpr int   SEP_Y      = HDR_H + CHIP_ROW_H;    // hairline under the chips
constexpr int   GRID_TOP   = SEP_Y + 14;
constexpr int   PADX       = 20;
constexpr int   COLS       = 5;
constexpr int   CELL_W     = (PW - 2 * PADX) / COLS;
constexpr int   CELL_H     = 100;
constexpr int   ICON       = 56;                    // icon size
constexpr int   MAX_ROWS   = 4;                     // the window is sized for this many rows (20 apps)
constexpr int   MIN_PH     = 292;
constexpr int   WIN_W      = PW + 2 * MARGIN;
constexpr int   WIN_H      = GRID_TOP + MAX_ROWS * CELL_H + 14 + 2 * MARGIN;
constexpr wchar_t CLS[]    = L"NotchAppsWndClass";

inline float clamp01(float v) { return std::clamp(v, 0.0f, 1.0f); }
inline D2D1_RECT_F rf(float l, float t, float r, float b) { return D2D1::RectF(l, t, r, b); }
inline D2D1_COLOR_F col(float r, float g, float b, float a) { return D2D1::ColorF(r, g, b, a); }

// ---- THE LIST OF BUILT-IN APPS. Add a line here to add an app. --------------------------------------------------------
enum class IconKind { Reminders, MissionControl };
struct AppDef {
    const wchar_t* name;
    const wchar_t* category;                        // becomes a chip; apps with the same category share it
    IconKind       icon;
    bool         (*available)();                    // nullptr = always; false = shown dimmed and does nothing
    void         (*launch)();
};
const AppDef kApps[] = {
    { L"Reminders",       L"Productivity", IconKind::Reminders,      nullptr,                 &reminders_show },
    { L"Mission Control", L"Utilities",    IconKind::MissionControl, &missioncontrol_enabled, &missioncontrol_toggle },
};
constexpr int APP_COUNT = (int)(sizeof(kApps) / sizeof(kApps[0]));
static_assert(APP_COUNT <= COLS * MAX_ROWS, "more apps than the Apps window has room for: raise MAX_ROWS");
}

// ======================================================================================================================
//  window + drawing surface
// ======================================================================================================================
LRESULT CALLBACK Apps::WndProcStatic(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    Apps* self = nullptr;
    if (msg == WM_NCCREATE) {
        self = reinterpret_cast<Apps*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)self);
    } else {
        self = reinterpret_cast<Apps*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self) return self->wndProc(hwnd, msg, wp, lp);
    return DefWindowProcW(hwnd, msg, wp, lp);
}

bool Apps::initD2D() {
    if (d2dOk_) return true;
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d_.GetAddressOf()))) return false;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                   reinterpret_cast<IUnknown**>(dw_.GetAddressOf())))) return false;
    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        0, 0, D2D1_RENDER_TARGET_USAGE_NONE, D2D1_FEATURE_LEVEL_DEFAULT);
    if (FAILED(d2d_->CreateDCRenderTarget(&props, rt_.GetAddressOf()))) return false;
    rt_->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0, 1), brush_.GetAddressOf());
    rt_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);        // ClearType needs an opaque background; this one is see-through

    auto mk = [&](const wchar_t* fam, DWRITE_FONT_WEIGHT w, float sz, DWRITE_TEXT_ALIGNMENT al, DWRITE_PARAGRAPH_ALIGNMENT pal,
                  DWRITE_WORD_WRAPPING wrap, ComPtr<IDWriteTextFormat>& out) {
        dw_->CreateTextFormat(fam, nullptr, w, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, sz, L"en-us", out.GetAddressOf());
        if (out) { out->SetTextAlignment(al); out->SetParagraphAlignment(pal); out->SetWordWrapping(wrap); }
    };
    mk(L"Segoe UI",          DWRITE_FONT_WEIGHT_LIGHT,     23.0f, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, DWRITE_WORD_WRAPPING_NO_WRAP, fTitle_);
    mk(L"Segoe UI Semibold", DWRITE_FONT_WEIGHT_SEMI_BOLD, 12.5f, DWRITE_TEXT_ALIGNMENT_CENTER,  DWRITE_PARAGRAPH_ALIGNMENT_CENTER, DWRITE_WORD_WRAPPING_NO_WRAP, fChip_);
    mk(L"Segoe UI",          DWRITE_FONT_WEIGHT_NORMAL,    12.5f, DWRITE_TEXT_ALIGNMENT_CENTER,  DWRITE_PARAGRAPH_ALIGNMENT_NEAR,   DWRITE_WORD_WRAPPING_WRAP,    fLabel_);

    HDC sdc = GetDC(nullptr);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = WIN_W; bi.bmiHeader.biHeight = -WIN_H;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    dib_ = CreateDIBSection(sdc, &bi, DIB_RGB_COLORS, &bits_, nullptr, 0);
    memDC_ = CreateCompatibleDC(sdc);
    ReleaseDC(nullptr, sdc);
    if (!dib_ || !memDC_) return false;
    oldBm_ = SelectObject(memDC_, dib_);
    d2dOk_ = true;
    buildChips();
    return true;
}

bool Apps::ensureWindow() {
    if (hwnd_) return true;
    HINSTANCE inst = GetModuleHandleW(nullptr);
    if (!classReg_) {
        WNDCLASSEXW wc{ sizeof(wc) };
        wc.lpfnWndProc = WndProcStatic; wc.hInstance = inst; wc.lpszClassName = CLS;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        RegisterClassExW(&wc);
        classReg_ = true;
    }
    hwnd_ = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, CLS, L"Notch Apps", WS_POPUP,
                            0, 0, WIN_W, WIN_H, nullptr, nullptr, inst, this);
    if (!hwnd_) return false;
    if (!initD2D()) { DestroyWindow(hwnd_); hwnd_ = nullptr; return false; }
    return true;
}

void Apps::shutdown() {
    if (hwnd_) { DestroyWindow(hwnd_); hwnd_ = nullptr; }
    open_ = closing_ = false; pendingLaunch_ = -1;
    brush_.Reset(); fTitle_.Reset(); fChip_.Reset(); fLabel_.Reset(); rt_.Reset(); dw_.Reset(); d2d_.Reset();
    if (memDC_) { if (oldBm_) SelectObject(memDC_, oldBm_); DeleteDC(memDC_); memDC_ = nullptr; }
    if (dib_) { DeleteObject(dib_); dib_ = nullptr; }
    d2dOk_ = false;
}

float Apps::textWidth(IDWriteTextFormat* fmt, const std::wstring& s) const {
    if (!dw_ || !fmt || s.empty()) return 0.0f;
    ComPtr<IDWriteTextLayout> lay;
    if (FAILED(dw_->CreateTextLayout(s.c_str(), (UINT32)s.size(), fmt, 1000.0f, 100.0f, lay.GetAddressOf())) || !lay) return (float)s.size() * 7.0f;
    DWRITE_TEXT_METRICS tm{};
    lay->GetMetrics(&tm);
    return tm.widthIncludingTrailingWhitespace;
}

// "All" + one chip per category, laid out left to right under the title.
void Apps::buildChips() {
    cats_.clear(); chips_.clear();
    for (int i = 0; i < APP_COUNT; ++i)
        if (std::find(cats_.begin(), cats_.end(), std::wstring(kApps[i].category)) == cats_.end()) cats_.push_back(kApps[i].category);
    float x = (float)(MARGIN + PADX);
    const float y = (float)(MARGIN + HDR_H) + (CHIP_ROW_H - 26.0f) / 2.0f - 2.0f;
    auto add = [&](const std::wstring& label, int filter) {
        const float w = textWidth(fChip_.Get(), label) + 26.0f;
        chips_.push_back({ label, filter, { x, y, x + w, y + 26.0f } });
        x += w + 8.0f;
    };
    add(L"All", -1);
    for (int c = 0; c < (int)cats_.size(); ++c) add(cats_[c], c);
}

// ======================================================================================================================
//  geometry
// ======================================================================================================================
float Apps::panelH() const { return std::max((float)MIN_PH, (float)(GRID_TOP + rows_ * CELL_H + 14)); }
pull::Box Apps::panelBox() const { return { (float)MARGIN, (float)MARGIN, (float)(MARGIN + PW), (float)MARGIN + panelH() }; }
pull::Box Apps::closeBox() const {
    const pull::Box p = panelBox();
    return { p.r - 20.0f - 26.0f, p.t + (HDR_H - 26.0f) / 2.0f, p.r - 20.0f, p.t + (HDR_H - 26.0f) / 2.0f + 26.0f };
}
pull::Box Apps::cellBox(int slot) const {
    const int cx = slot % COLS, cy = slot / COLS;
    const float l = (float)(MARGIN + PADX + cx * CELL_W), t = (float)(MARGIN + GRID_TOP + cy * CELL_H);
    return { l, t, l + CELL_W, t + CELL_H };
}
RECT Apps::panelScreen() const {
    const pull::Box p = panelBox();
    return { pos_.x + (int)std::lround(p.l), pos_.y + (int)std::lround(p.t), pos_.x + (int)std::lround(p.r), pos_.y + (int)std::lround(p.b) };
}
std::vector<int> Apps::visibleApps() const {
    std::vector<int> v;
    for (int i = 0; i < APP_COUNT; ++i)
        if (filter_ < 0 || (filter_ < (int)cats_.size() && cats_[filter_] == kApps[i].category)) v.push_back(i);
    return v;
}
int Apps::cellAt(float x, float y) const {
    const std::vector<int> v = visibleApps();
    for (int s = 0; s < (int)v.size(); ++s) if (cellBox(s).contains(x, y)) return v[s];
    return -1;
}
int Apps::chipAt(float x, float y) const {
    for (int i = 0; i < (int)chips_.size(); ++i) if (chips_[i].box.contains(x, y)) return i;
    return -1;
}
bool Apps::appAvailable(int app) const {
    return app >= 0 && app < APP_COUNT && (!kApps[app].available || kApps[app].available());
}

// ======================================================================================================================
//  open / close / tick
// ======================================================================================================================
void Apps::open(int cx, int cy) {
    if (!ensureWindow()) return;
    pendingLaunch_ = -1;
    if (open_) {                                           // already there: bring it forward (and out of a close in progress)
        closing_ = false; t_.target = 1.0f;
        SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        dirty_ = true;
        return;
    }
    rows_ = std::clamp((APP_COUNT + COLS - 1) / COLS, 1, MAX_ROWS);
    filter_ = -1; hoverApp_ = hoverChip_ = pressApp_ = -1; closeHot_ = false;
    hov_.assign(APP_COUNT, pull::Spring{});
    for (auto& h : hov_) { h.tune(0.16f, 0.78f); h.snap(0.0f); }

    const int rawX = cx, rawY = cy;                        // where the circle was actually let go (before the panel is kept on screen)
    // centre the panel on where the circle was let go, kept fully on that screen
    POINT c{ cx, cy };
    MONITORINFO mi{ sizeof(mi) };
    GetMonitorInfoW(MonitorFromPoint(c, MONITOR_DEFAULTTONEAREST), &mi);
    const RECT wa = mi.rcWork;
    const int ph = (int)std::lround(panelH());
    const int loX = wa.left + PW / 2 + 10, hiX = wa.right - PW / 2 - 10;
    const int loY = wa.top + ph / 2 + 10,  hiY = wa.bottom - ph / 2 - 10;
    cx = hiX >= loX ? std::clamp(cx, loX, hiX) : (wa.left + wa.right) / 2;
    cy = hiY >= loY ? std::clamp(cy, loY, hiY) : (wa.top + wa.bottom) / 2;
    pos_ = { cx - MARGIN - PW / 2, cy - MARGIN - ph / 2 };
    fromX_ = std::clamp((float)MARGIN + PW / 2.0f + (float)(rawX - cx), (float)MARGIN + 40.0f, (float)MARGIN + PW - 40.0f);     // the balloon starts at the circle
    fromY_ = std::clamp((float)MARGIN + ph / 2.0f + (float)(rawY - cy), (float)MARGIN + 40.0f, (float)MARGIN + ph - 40.0f);

    t_.tune(0.19f, 0.86f); t_.snap(0.0f); t_.target = 1.0f;
    open_ = true; closing_ = false;
    btnWas_ = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;     // the press that let the circle go must not count as a click-off
    dirty_ = true;
    render();
    SetWindowPos(hwnd_, HWND_TOPMOST, pos_.x, pos_.y, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

void Apps::close() {
    if (!open_ || closing_) return;
    if (GetCapture() == hwnd_) ReleaseCapture();
    pressApp_ = -1;
    closing_ = true; t_.target = 0.0f;
    dirty_ = true;
}

void Apps::launch(int app) {
    if (!appAvailable(app)) return;
    pendingLaunch_ = app;                                  // the panel goes first, then the app opens (so it never ends up in a screenshot of itself)
    close();
}

bool Apps::animating() const {
    if (!open_) return false;
    if (!t_.settled()) return true;
    for (const auto& h : hov_) if (!h.settled()) return true;
    return false;
}

void Apps::keepOnTop() {
    if (open_ && hwnd_) SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

bool Apps::onEscape() {
    if (!open_ || closing_) return false;
    close();
    return true;
}

void Apps::tick(double dt) {
    if (pendingLaunch_ >= 0 && !open_) {                   // the panel has gone: now open what was clicked
        launchWait_ -= dt;
        if (launchWait_ <= 0.0) {
            const int k = pendingLaunch_; pendingLaunch_ = -1;
            if (appAvailable(k) && kApps[k].launch) kApps[k].launch();
        }
    }
    if (!open_ || !hwnd_) return;
    const float fdt = (float)dt;
    t_.step(fdt);
    if (!t_.settled()) dirty_ = true;
    for (int i = 0; i < (int)hov_.size(); ++i) {
        hov_[i].target = (i == hoverApp_ && appAvailable(i)) ? 1.0f : 0.0f;
        hov_[i].step(fdt);
        if (!hov_[i].settled()) dirty_ = true;
    }
    if (closing_ && t_.pos < 0.03f) {                      // shrunk away
        ShowWindow(hwnd_, SW_HIDE);
        open_ = closing_ = false;
        launchWait_ = 0.12;                                // a beat, so the window is really off the screen before the app opens
        return;
    }

    // global mouse: a press anywhere off the panel closes it
    const bool btn = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
    if (btn && !btnWas_ && !closing_ && t_.pos > 0.5f) {
        POINT pt; GetCursorPos(&pt);
        const RECT ps = panelScreen();
        if (!PtInRect(&ps, pt)) close();
    }
    btnWas_ = btn;

    if (dirty_) { dirty_ = false; render(); }
}

// ======================================================================================================================
//  input
// ======================================================================================================================
LRESULT Apps::wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
        case WM_LBUTTONDOWN: {
            if (closing_ || t_.pos < 0.8f) return 0;
            const float x = (float)GET_X_LPARAM(lp), y = (float)GET_Y_LPARAM(lp);
            if (closeBox().contains(x, y)) { close(); return 0; }
            const int ch = chipAt(x, y);
            if (ch >= 0) { filter_ = chips_[ch].filter; dirty_ = true; return 0; }
            const int app = cellAt(x, y);
            if (app >= 0 && appAvailable(app)) { pressApp_ = app; SetCapture(hwnd); dirty_ = true; }
            return 0;
        }
        case WM_MOUSEMOVE: {
            const float x = (float)GET_X_LPARAM(lp), y = (float)GET_Y_LPARAM(lp);
            const int app = closing_ ? -1 : cellAt(x, y), chip = closing_ ? -1 : chipAt(x, y);
            const bool ch = !closing_ && closeBox().contains(x, y);
            if (app != hoverApp_ || chip != hoverChip_ || ch != closeHot_) { hoverApp_ = app; hoverChip_ = chip; closeHot_ = ch; dirty_ = true; }
            TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd, 0 };
            TrackMouseEvent(&tme);
            return 0;
        }
        case WM_MOUSELEAVE:
            hoverApp_ = hoverChip_ = -1; closeHot_ = false; dirty_ = true;
            return 0;
        case WM_LBUTTONUP:
        case WM_CAPTURECHANGED: {
            if (pressApp_ >= 0) {
                const int k = pressApp_; pressApp_ = -1; dirty_ = true;
                if (msg == WM_LBUTTONUP) {
                    if (GetCapture() == hwnd) ReleaseCapture();
                    const float x = (float)GET_X_LPARAM(lp), y = (float)GET_Y_LPARAM(lp);
                    if (cellAt(x, y) == k) launch(k);       // released on the icon it was pressed on: it opens
                }
            }
            return 0;
        }
        default: break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// ======================================================================================================================
//  drawing
// ======================================================================================================================
void Apps::present() {
    SIZE sz{ WIN_W, WIN_H };
    POINT src{ 0, 0 };
    BLENDFUNCTION blend{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    UpdateLayeredWindow(hwnd_, nullptr, &pos_, &sz, memDC_, &src, 0, &blend, ULW_ALPHA);
}

// The little pictures. `a` fades the whole icon (used for an app that is switched off).
void Apps::drawIcon(int app, float cx, float cy, float s, float a) {
    ID2D1SolidColorBrush* br = brush_.Get();
    const float rad = s * 0.225f;
    const D2D1_ROUNDED_RECT body = D2D1::RoundedRect(rf(cx - s / 2, cy - s / 2, cx + s / 2, cy + s / 2), rad, rad);

    auto fillGrad = [&](const D2D1_ROUNDED_RECT& rr, D2D1_COLOR_F c0, D2D1_COLOR_F c1) {
        D2D1_GRADIENT_STOP gs[2] = { { 0.0f, c0 }, { 1.0f, c1 } };
        ComPtr<ID2D1GradientStopCollection> sc;
        ComPtr<ID2D1LinearGradientBrush> lb;
        rt_->CreateGradientStopCollection(gs, 2, sc.GetAddressOf());
        if (sc) rt_->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(D2D1::Point2F(0, rr.rect.top), D2D1::Point2F(0, rr.rect.bottom)),
                                               sc.Get(), lb.GetAddressOf());
        if (lb) rt_->FillRoundedRectangle(rr, lb.Get());
        else { br->SetColor(c0); rt_->FillRoundedRectangle(rr, br); }
    };

    for (int k = 2; k >= 1; --k) {                          // a soft shadow under the icon
        br->SetColor(col(0, 0, 0, 0.055f * a));
        rt_->FillRoundedRectangle(D2D1::RoundedRect(rf(cx - s / 2 - k, cy - s / 2 - k * 0.3f + 2.5f, cx + s / 2 + k, cy + s / 2 + k + 2.5f), rad + k, rad + k), br);
    }

    switch (kApps[app].icon) {
        case IconKind::Reminders: {                         // white card, three lines with a coloured dot each (like the real one)
            fillGrad(body, col(1.0f, 1.0f, 1.0f, a), col(0.90f, 0.91f, 0.93f, a));
            br->SetColor(col(0, 0, 0, 0.13f * a));
            rt_->DrawRoundedRectangle(D2D1::RoundedRect(rf(cx - s / 2 + 0.5f, cy - s / 2 + 0.5f, cx + s / 2 - 0.5f, cy + s / 2 - 0.5f), rad, rad), br, 1.0f);
            const D2D1_COLOR_F dots[3] = { col(1.0f, 0.58f, 0.0f, a), col(0.04f, 0.52f, 1.0f, a), col(1.0f, 0.23f, 0.19f, a) };
            for (int i = 0; i < 3; ++i) {
                const float y = cy + (i - 1) * s * 0.26f;
                br->SetColor(dots[i]);
                rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx - s * 0.265f, y), s * 0.062f, s * 0.062f), br);
                br->SetColor(col(0.45f, 0.47f, 0.52f, 0.50f * a));
                rt_->DrawLine(D2D1::Point2F(cx - s * 0.13f, y), D2D1::Point2F(cx + s * 0.29f, y), br, std::max(1.5f, s * 0.04f));
            }
            break;
        }
        case IconKind::MissionControl: {                    // dark tile with four little rounded squares (the same mark as in Settings)
            fillGrad(body, col(0.30f, 0.32f, 0.40f, a), col(0.10f, 0.11f, 0.15f, a));
            br->SetColor(col(1, 1, 1, 0.10f * a));
            rt_->DrawRoundedRectangle(D2D1::RoundedRect(rf(cx - s / 2 + 0.5f, cy - s / 2 + 0.5f, cx + s / 2 - 0.5f, cy + s / 2 - 0.5f), rad, rad), br, 1.0f);
            const float q = s * 0.205f, gap = s * 0.085f, o = -(q + gap / 2);
            for (int i = 0; i < 4; ++i) {
                const float qx = cx + o + (i % 2) * (q + gap), qy = cy + o + (i / 2) * (q + gap);
                br->SetColor(i == 0 ? col(0.36f, 0.64f, 1.0f, 0.95f * a) : col(1, 1, 1, 0.82f * a));
                rt_->FillRoundedRectangle(D2D1::RoundedRect(rf(qx, qy, qx + q, qy + q), q * 0.26f, q * 0.26f), br);
            }
            break;
        }
    }
}

void Apps::render() {
    if (!hwnd_ || !rt_ || !d2dOk_) return;
    RECT rc{ 0, 0, WIN_W, WIN_H };
    rt_->BindDC(memDC_, &rc);
    rt_->BeginDraw();
    rt_->Clear(D2D1::ColorF(0, 0, 0, 0));

    const pull::Box P = panelBox();                                    // the panel at its final size
    const float tOpen = t_.pos;
    const float ca = clamp01(tOpen * 8.0f);                            // (only the very last frames of a close fade)
    const float cA = clamp01(tOpen / 0.30f);                           // the content is simply there; this only softens its first pixels
    const float R = 28.0f;
    const float pcx = (P.l + P.r) / 2, pcy = (P.t + P.b) / 2;
    ID2D1SolidColorBrush* br = brush_.Get();
    auto rr = [&](float a, float b, float c, float d, float r) { return D2D1::RoundedRect(rf(a, b, c, d), r, r); };

    // ---- the panel is a BALLOON while it opens / closes (Pull.h, balloonOf) ----
    // The black circle you let go of is the skin; the panel's content inflates from its centre and pushes the black outwards, until
    // only a thin black outline is left. The content is laid out for the final panel and revealed through the growing inner shape.
    const pull::Balloon bal = pull::balloonOf(tOpen, fromX_, fromY_, 2.0f * pull::ISLAND_R, 2.0f * pull::ISLAND_R, pcx, pcy, P.r - P.l, P.b - P.t, R);
    const pull::BalloonRect& o = bal.outer;
    const D2D1::Matrix3x2F outer = D2D1::Matrix3x2F::Scale(bal.contentScale, bal.contentScale, D2D1::Point2F(pcx, pcy));   // the content swells with it
    rt_->SetTransform(D2D1::Matrix3x2F::Identity());

    for (int k = 3; k >= 1; --k) {                                     // soft shadow, follows the outer shape
        br->SetColor(col(0.05f, 0.08f, 0.15f, 0.055f * ca));
        rt_->FillRoundedRectangle(rr(o.l - k * 3.0f, o.t - k * 1.5f + 7.0f, o.r + k * 3.0f, o.b + k * 3.0f + 7.0f, o.rad + k * 3.0f), br);
    }
    // The black OUTLINE (one thickness from the first frame to the last), then the tile's glass + liquid picture, then the content.
    // They are RINGS (outer minus face, face minus core): the panel's fill is slightly see-through, so nothing may sit under it.
    auto ring = [&](const pull::BalloonRect& outerR, bool hasHole, const pull::BalloonRect& holeR, ID2D1Brush* brush) {
        ComPtr<ID2D1RoundedRectangleGeometry> gOuter, gHole; ComPtr<ID2D1GeometryGroup> grp;
        d2d_->CreateRoundedRectangleGeometry(rr(outerR.l, outerR.t, outerR.r, outerR.b, outerR.rad), gOuter.GetAddressOf());
        if (hasHole) {
            d2d_->CreateRoundedRectangleGeometry(rr(holeR.l, holeR.t, holeR.r, holeR.b, holeR.rad), gHole.GetAddressOf());
            ID2D1Geometry* gs[2] = { gOuter.Get(), gHole.Get() };
            if (gOuter && gHole) d2d_->CreateGeometryGroup(D2D1_FILL_MODE_ALTERNATE, gs, 2, grp.GetAddressOf());
        }
        if (grp) rt_->FillGeometry(grp.Get(), brush);
        else if (gOuter) rt_->FillGeometry(gOuter.Get(), brush);
    };
    br->SetColor(col(0, 0, 0, 1.0f));
    ring(o, bal.hasFace, bal.face, br);
    bool layerOn = false;
    if (bal.hasFace) {
        const pull::BalloonRect& fc = bal.face;
        const pullicon::GlassColors gc = pullicon::glassColors((int)pull::Tile::Apps);
        D2D1_GRADIENT_STOP gg[2] = { { 0.0f, col(gc.tr, gc.tg, gc.tb, 1.0f) }, { 1.0f, col(gc.br, gc.bg, gc.bb, 1.0f) } };
        ComPtr<ID2D1GradientStopCollection> scg; ComPtr<ID2D1LinearGradientBrush> glass;
        rt_->CreateGradientStopCollection(gg, 2, scg.GetAddressOf());
        if (scg) rt_->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(D2D1::Point2F(0, fc.t), D2D1::Point2F(0, fc.b)), scg.Get(), glass.GetAddressOf());
        if (glass) ring(fc, bal.hasCore, bal.core, glass.Get());
        const float k = clamp01((tOpen - 0.12f) / 0.30f);
        const float pic = 1.0f - k * k * (3.0f - 2.0f * k);
        const float cxf = (fc.l + fc.r) / 2, cyf = (fc.t + fc.b) / 2, rf = bal.circle / 2.0f;
        pullicon::drawGlassGlow(rt_.Get(), cxf, cyf, rf, pic);
        pullicon::drawTileIcon(rt_.Get(), icons_, (int)pull::Tile::Apps, cxf, cyf, rf * 1.08f, pic);
        {   // the rim of the lens, carried along while the panel inflates, easing away as it settles
            const float kr = clamp01((tOpen - 0.50f) / 0.50f);
            ComPtr<ID2D1RoundedRectangleGeometry> faceGeo;
            if (SUCCEEDED(d2d_->CreateRoundedRectangleGeometry(rr(fc.l, fc.t, fc.r, fc.b, fc.rad), faceGeo.GetAddressOf())))
                pullicon::drawGlassRim(rt_.Get(), fc.l, fc.t, fc.r, fc.b, faceGeo.Get(), 1.0f - kr * kr * (3.0f - 2.0f * kr), 1.3f);
        }
    }
    if (bal.hasCore) {
        const pull::BalloonRect& in = bal.core;
        D2D1_GRADIENT_STOP gs[2] = { { 0.0f, col(0.965f, 0.978f, 1.0f, 0.94f * ca) }, { 1.0f, col(0.865f, 0.91f, 0.965f, 0.94f * ca) } };
        ComPtr<ID2D1GradientStopCollection> sco;
        ComPtr<ID2D1LinearGradientBrush> lb;
        rt_->CreateGradientStopCollection(gs, 2, sco.GetAddressOf());
        if (sco) rt_->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(D2D1::Point2F(0, in.t), D2D1::Point2F(0, in.b)), sco.Get(), lb.GetAddressOf());
        if (lb) rt_->FillRoundedRectangle(rr(in.l, in.t, in.r, in.b, in.rad), lb.Get());
        else { br->SetColor(col(0.92f, 0.95f, 0.98f, 0.94f * ca)); rt_->FillRoundedRectangle(rr(in.l, in.t, in.r, in.b, in.rad), br); }
        if (tOpen < 0.995f) {
            ComPtr<ID2D1RoundedRectangleGeometry> mask;
            if (SUCCEEDED(d2d_->CreateRoundedRectangleGeometry(rr(in.l, in.t, in.r, in.b, in.rad), mask.GetAddressOf())) &&
                (balloonLayer_ || SUCCEEDED(rt_->CreateLayer(nullptr, balloonLayer_.GetAddressOf())))) {
                D2D1_LAYER_PARAMETERS lp = D2D1::LayerParameters(D2D1::InfiniteRect(), mask.Get(), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::IdentityMatrix(), 1.0f);
                rt_->PushLayer(&lp, balloonLayer_.Get());
                layerOn = true;
            }
        }
    }
    rt_->SetTransform(outer);

    auto text = [&](const std::wstring& s, IDWriteTextFormat* fmt, D2D1_RECT_F r, D2D1_COLOR_F c) {
        if (!fmt || s.empty() || c.a < 0.01f) return;
        br->SetColor(c);
        rt_->DrawText(s.c_str(), (UINT32)s.size(), fmt, r, br, D2D1_DRAW_TEXT_OPTIONS_CLIP);
    };

    const D2D1_COLOR_F ink  = col(0.11f, 0.13f, 0.18f, 0.88f * cA);
    const D2D1_COLOR_F ink2 = col(0.30f, 0.35f, 0.44f, 0.80f * cA);

    // ---- title row: apps glyph, "Applications", close button ----
    {
        const float gx = P.l + 24.0f, gy = P.t + HDR_H / 2.0f - 9.0f;
        br->SetColor(col(0.30f, 0.38f, 0.52f, 0.85f * cA));
        for (int q = 0; q < 4; ++q) {
            const float qx = gx + (q % 2) * 10.0f, qy = gy + (q / 2) * 10.0f;
            rt_->FillRoundedRectangle(rr(qx, qy, qx + 8.0f, qy + 8.0f, 2.2f), br);
        }
        text(L"Applications", fTitle_.Get(), rf(P.l + 58.0f, P.t + 2.0f, P.r - 70.0f, P.t + HDR_H), ink);

        const pull::Box cb = closeBox();
        const float ccx = (cb.l + cb.r) / 2, ccy = (cb.t + cb.b) / 2;
        br->SetColor(col(0.15f, 0.2f, 0.3f, (closeHot_ ? 0.16f : 0.08f) * cA));
        rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(ccx, ccy), 13.0f, 13.0f), br);
        br->SetColor(col(0.2f, 0.25f, 0.34f, 0.80f * cA));
        rt_->DrawLine(D2D1::Point2F(ccx - 4.0f, ccy - 4.0f), D2D1::Point2F(ccx + 4.0f, ccy + 4.0f), br, 1.6f);
        rt_->DrawLine(D2D1::Point2F(ccx - 4.0f, ccy + 4.0f), D2D1::Point2F(ccx + 4.0f, ccy - 4.0f), br, 1.6f);
    }

    // ---- category chips ----
    for (int i = 0; i < (int)chips_.size(); ++i) {
        const Chip& c = chips_[i];
        const bool sel = (c.filter == filter_), hot = (i == hoverChip_);
        if (sel)      br->SetColor(col(0.04f, 0.52f, 1.0f, 0.92f * cA));
        else if (hot) br->SetColor(col(1, 1, 1, 0.80f * cA));
        else          br->SetColor(col(1, 1, 1, 0.50f * cA));
        rt_->FillRoundedRectangle(rr(c.box.l, c.box.t, c.box.r, c.box.b, 13.0f), br);
        if (!sel) { br->SetColor(col(0.2f, 0.3f, 0.45f, 0.10f * cA)); rt_->DrawRoundedRectangle(rr(c.box.l + 0.5f, c.box.t + 0.5f, c.box.r - 0.5f, c.box.b - 0.5f, 13.0f), br, 1.0f); }
        text(c.label, fChip_.Get(), rf(c.box.l, c.box.t, c.box.r, c.box.b), sel ? col(1, 1, 1, cA) : col(0.30f, 0.38f, 0.50f, 0.95f * cA));
    }

    br->SetColor(col(0.1f, 0.15f, 0.25f, 0.10f * cA));                 // hairline under the chips
    rt_->FillRectangle(rf(P.l + PADX, (float)(MARGIN + SEP_Y), P.r - PADX, (float)(MARGIN + SEP_Y) + 1.0f), br);

    // ---- the icon grid ----
    const std::vector<int> vis = visibleApps();
    for (int s = 0; s < (int)vis.size(); ++s) {
        const int app = vis[s];
        const pull::Box cell = cellBox(s);
        const bool avail = appAvailable(app);
        const float h = (app < (int)hov_.size()) ? clamp01(hov_[app].pos) : 0.0f;
        const float pressed = (pressApp_ == app) ? 1.0f : 0.0f;
        const float a = (avail ? 1.0f : 0.40f) * cA;

        if (h > 0.01f) {                                                // hover plate
            br->SetColor(col(1, 1, 1, 0.55f * h * cA));
            rt_->FillRoundedRectangle(rr(cell.l + 3.0f, cell.t, cell.r - 3.0f, cell.b - 6.0f, 14.0f), br);
        }
        const float icx = (cell.l + cell.r) / 2, icy = cell.t + 8.0f + ICON / 2.0f;
        const float is = 1.0f + 0.07f * h - 0.09f * pressed;            // grows a touch under the cursor, sinks when pressed
        rt_->SetTransform(D2D1::Matrix3x2F::Scale(is, is, D2D1::Point2F(icx, icy)) * outer);
        drawIcon(app, icx, icy, (float)ICON, a);
        rt_->SetTransform(outer);

        text(kApps[app].name, fLabel_.Get(), rf(cell.l + 2.0f, icy + ICON / 2.0f + 8.0f, cell.r - 2.0f, cell.b), avail ? ink : ink2);
    }
    if (vis.empty())
        text(L"No apps here", fChip_.Get(), rf(P.l, P.t + GRID_TOP, P.r, P.t + GRID_TOP + 60.0f), ink2);

    rt_->SetTransform(D2D1::Matrix3x2F::Identity());
    if (layerOn) rt_->PopLayer();
    rt_->EndDraw();
    present();
}
