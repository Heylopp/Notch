#include "Spaces.h"
#include "PullIcon.h"
#include <dwmapi.h>
#include <windowsx.h>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cwchar>
#include <cwctype>

using Microsoft::WRL::ComPtr;

namespace {
constexpr int   MARGIN  = 28;                       // soft-shadow margin around the bubble
constexpr int   MAX_W   = 1000, MAX_H = 700;        // the biggest the opened Space gets
constexpr int   WIN_W   = MAX_W + 2 * MARGIN, WIN_H = MAX_H + 2 * MARGIN;
constexpr float COL_W   = 540.0f;                   // the collapsed Space's width
constexpr float PAD     = 12.0f;                    // between the bubble's edge and the stage / window
constexpr float HDR     = 42.0f;                    // header strip (close dot + chips)
constexpr float HOLE_R  = 9.0f;                     // corner radius of the opened window's hole
constexpr float CHIP_W  = 34.0f, CHIP_H = 26.0f, CHIP_GAP = 4.0f;
constexpr int   MAX_ITEMS = 12;
constexpr wchar_t CLS[] = L"NotchSpacesWndClass";

inline float lerpf(float a, float b, float t) { return a + (b - a) * t; }
inline float clamp01(float v) { return std::clamp(v, 0.0f, 1.0f); }
inline float smooth(float v) { v = clamp01(v); return v * v * (3.0f - 2.0f * v); }
inline D2D1_RECT_F rf(float l, float t, float r, float b) { return D2D1::RectF(l, t, r, b); }

void setSquare(HWND h, bool square) {                // Win11: square corners while the window sits in the Space's hole
    const int pref = square ? 1 /*DONOTROUND*/ : 0 /*DEFAULT*/;
    DwmSetWindowAttribute(h, 33 /*DWMWA_WINDOW_CORNER_PREFERENCE*/, &pref, sizeof(pref));
}
void focusWindow(HWND h) {
    HWND fg = GetForegroundWindow();
    const DWORD ft = fg ? GetWindowThreadProcessId(fg, nullptr) : 0, me = GetCurrentThreadId();
    const bool att = ft && ft != me && AttachThreadInput(me, ft, TRUE);
    BringWindowToTop(h);
    SetForegroundWindow(h);
    if (att) AttachThreadInput(me, ft, FALSE);
}
}

// ======================================================================================================================
//  window + drawing surface
// ======================================================================================================================
LRESULT CALLBACK Spaces::WndProcStatic(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    Spaces* self = nullptr;
    if (msg == WM_NCCREATE) {
        self = reinterpret_cast<Spaces*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)self);
    } else {
        self = reinterpret_cast<Spaces*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self) return self->wndProc(hwnd, msg, wp, lp);
    return DefWindowProcW(hwnd, msg, wp, lp);
}

bool Spaces::initD2D() {
    if (d2dOk_) return true;
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d_.GetAddressOf()))) return false;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                   reinterpret_cast<IUnknown**>(dw_.GetAddressOf())))) return false;
    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        0, 0, D2D1_RENDER_TARGET_USAGE_NONE, D2D1_FEATURE_LEVEL_DEFAULT);
    if (FAILED(d2d_->CreateDCRenderTarget(&props, rt_.GetAddressOf()))) return false;
    rt_->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0, 1), brush_.GetAddressOf());

    auto mk = [&](const wchar_t* fam, DWRITE_FONT_WEIGHT w, float sz, ComPtr<IDWriteTextFormat>& out) {
        dw_->CreateTextFormat(fam, nullptr, w, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, sz, L"en-us", out.GetAddressOf());
        if (out) {
            out->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            out->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            out->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        }
    };
    mk(L"Segoe UI Semibold", DWRITE_FONT_WEIGHT_SEMI_BOLD, 16.0f, fTitle_);
    mk(L"Segoe UI Semibold", DWRITE_FONT_WEIGHT_SEMI_BOLD, 13.0f, fLabel_);
    mk(L"Segoe UI", DWRITE_FONT_WEIGHT_NORMAL, 12.5f, fSmall_);
    mk(L"Segoe UI Semibold", DWRITE_FONT_WEIGHT_SEMI_BOLD, 30.0f, fBig_);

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
    return true;
}

bool Spaces::ensureWindow() {
    if (hwnd_) return true;
    HINSTANCE inst = GetModuleHandleW(nullptr);
    if (!classReg_) {
        WNDCLASSEXW wc{ sizeof(wc) };
        wc.lpfnWndProc = WndProcStatic; wc.hInstance = inst; wc.lpszClassName = CLS;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        RegisterClassExW(&wc);
        classReg_ = true;
    }
    hwnd_ = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, CLS, L"Notch Spaces", WS_POPUP,
                            0, 0, WIN_W, WIN_H, nullptr, nullptr, inst, this);
    if (!hwnd_) return false;
    if (!initD2D()) { DestroyWindow(hwnd_); hwnd_ = nullptr; return false; }
    return true;
}

void Spaces::shutdown() {
    releaseAll();
    if (hwnd_) { DestroyWindow(hwnd_); hwnd_ = nullptr; }
    open_ = closing_ = false; rgnHole_ = false;
    for (auto& it : items_) { it.bmp.Reset(); it.iconBmp.Reset(); }
    brush_.Reset(); fTitle_.Reset(); fLabel_.Reset(); fSmall_.Reset(); fBig_.Reset(); rt_.Reset(); dw_.Reset(); d2d_.Reset();
    if (memDC_) { if (oldBm_) SelectObject(memDC_, oldBm_); DeleteDC(memDC_); memDC_ = nullptr; }
    if (dib_) { DeleteObject(dib_); dib_ = nullptr; }
    d2dOk_ = false;
}

// The Space window gets a REAL hole while a window is inside it: that window is then not behind a (click-through) layered window,
// it simply is not covered at all -- mouse, keyboard, IME and file drag & drop all reach the app directly.
void Spaces::applyRegion(bool hole) {
    if (!hwnd_ || hole == rgnHole_) return;
    rgnHole_ = hole;
    dirty_ = true;
    if (!hole) { SetWindowRgn(hwnd_, nullptr, FALSE); return; }
    const pull::Box h = holeLocal();
    HRGN full = CreateRectRgn(0, 0, WIN_W, WIN_H);
    HRGN cut  = CreateRoundRectRgn((int)std::lround(h.l), (int)std::lround(h.t), (int)std::lround(h.r) + 1, (int)std::lround(h.b) + 1,
                                   (int)(HOLE_R * 2), (int)(HOLE_R * 2));
    CombineRgn(full, full, cut, RGN_DIFF);
    DeleteObject(cut);
    SetWindowRgn(hwnd_, full, FALSE);                      // the system owns `full` now
}

// ======================================================================================================================
//  geometry
// ======================================================================================================================
Spaces::Layout Spaces::layout() const {
    const float e  = clamp01(e_.pos);
    const float sc = 1.0f + 0.035f * clamp01(over_.pos) * (1.0f - e);   // (opening / closing is the balloon's job: see render())
    const float w = lerpf(colW_, (float)EW_, e) * sc, h = lerpf(colH_, (float)EH_, e) * sc;
    const float cx = WIN_W / 2.0f, cy = WIN_H / 2.0f;
    Layout L;
    L.bub = { cx - w / 2, cy - h / 2, cx + w / 2, cy + h / 2 };
    L.content = { L.bub.l + PAD, L.bub.t + HDR, L.bub.r - PAD, L.bub.b - PAD };
    L.rad = std::min(30.0f, std::min(w, h) / 2.0f);
    return L;
}
pull::Box Spaces::closeBox(const Layout& L) const { return { L.bub.l + 16.0f, L.bub.t + 14.0f, L.bub.l + 38.0f, L.bub.t + 36.0f }; }
pull::Box Spaces::chipBox(const Layout& L, int i) const {
    const int n = std::max(1, (int)items_.size());
    const float x0 = L.bub.l + 50.0f, avail = (L.bub.r - 18.0f) - x0;
    const float cw = std::min(CHIP_W, avail / (float)n - CHIP_GAP);
    const float x = x0 + (float)i * (cw + CHIP_GAP);
    return { x, L.bub.t + 8.0f, x + cw, L.bub.t + 8.0f + CHIP_H };
}
int Spaces::chipAt(float x, float y) const {
    const Layout L = layout();
    for (int i = 0; i < (int)items_.size(); ++i) if (chipBox(L, i).contains(x, y)) return i;
    return -1;
}
pull::Box Spaces::holeLocal() const {
    const float cx = WIN_W / 2.0f, cy = WIN_H / 2.0f;
    return { cx - EW_ / 2.0f + PAD, cy - EH_ / 2.0f + HDR, cx + EW_ / 2.0f - PAD, cy + EH_ / 2.0f - PAD };
}
RECT Spaces::holeScreen() const {
    const pull::Box h = holeLocal();
    return { pos_.x + (int)std::lround(h.l), pos_.y + (int)std::lround(h.t), pos_.x + (int)std::lround(h.r), pos_.y + (int)std::lround(h.b) };
}
RECT Spaces::bubbleScreen() const {
    const Layout L = layout();
    return { pos_.x + (int)std::lround(L.bub.l), pos_.y + (int)std::lround(L.bub.t), pos_.x + (int)std::lround(L.bub.r), pos_.y + (int)std::lround(L.bub.b) };
}

// 2D coverflow. The chosen preview covers `fill_` of the stage (the stage has exactly the shape of the opened window, so the preview
// IS what the window will look like); the neighbours sit behind it, smaller, peeking in at the sides. Opening pushes them away.
bool Spaces::cardPose(const Layout& L, int i, D2D1_RECT_F& out, float& ad, float& alpha) const {
    const float ee = smooth(e_.pos);
    const float S = L.content.r - L.content.l, H = L.content.b - L.content.t;
    const float cx = (L.content.l + L.content.r) / 2, cy = (L.content.t + L.content.b) / 2;
    const float fill = lerpf(fill_.pos, 1.0f, ee);
    const float d = (float)i - selF_.pos;
    ad = std::min(std::fabs(d), 1.0f);
    const float sc = 1.0f - 0.2f * ad * (1.0f - ee);
    const float b = clamp01(items_[i].born), bb = 1.0f - (1.0f - b) * (1.0f - b) * (1.0f - b);
    alpha = b;
    const float w = S * fill * sc * lerpf(0.86f, 1.0f, bb), h = H * fill * sc * lerpf(0.86f, 1.0f, bb);
    const float step = S * lerpf(0.77f, 1.25f, ee);
    const float x = cx + d * step;
    out = rf(x - w / 2, cy - h / 2, x + w / 2, cy + h / 2);
    return !(out.right <= L.content.l || out.left >= L.content.r);
}

int Spaces::cardAt(float x, float y) const {
    if (e_.pos > 0.05f) return -1;
    const Layout L = layout();
    if (!L.content.contains(x, y)) return -1;
    int best = -1; float bestD = 1e9f;
    for (int i = 0; i < (int)items_.size(); ++i) {
        D2D1_RECT_F r; float ad, a;
        if (!cardPose(L, i, r, ad, a)) continue;
        if (x < r.left || x >= r.right || y < r.top || y >= r.bottom) continue;
        const float dd = std::fabs((float)i - selF_.pos);
        if (dd < bestD) { bestD = dd; best = i; }
    }
    return best;
}

// ======================================================================================================================
//  open / close
// ======================================================================================================================
void Spaces::open(int cx, int cy) {
    if (!ensureWindow()) return;
    if (open_) {                                           // already there: bring it forward (and out of a close in progress)
        closing_ = false; t_.target = 1.0f;
        SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        dirty_ = true;
        return;
    }
    const int rawX = cx, rawY = cy;                        // where the circle was actually let go (before the window is kept on screen)
    POINT c{ cx, cy };
    MONITORINFO mi{ sizeof(mi) };
    GetMonitorInfoW(MonitorFromPoint(c, MONITOR_DEFAULTTONEAREST), &mi);
    const RECT wa = mi.rcWork;
    EW_ = std::clamp(std::min(MAX_W, (int)(wa.right - wa.left) - 40), 560, MAX_W);
    EH_ = std::clamp(std::min(MAX_H, (int)(wa.bottom - wa.top) - 40), 420, MAX_H);
    {   // the collapsed Space has the same stage shape as the opened window
        const float holeW = EW_ - 2 * PAD, holeH = EH_ - HDR - PAD;
        colW_ = COL_W;
        colH_ = HDR + (colW_ - 2 * PAD) * holeH / holeW + PAD;
    }
    {   // keep the OPENED Space fully on this screen, centred on where the circle was let go as far as that allows
        const int loX = wa.left + EW_ / 2 + 10, hiX = wa.right - EW_ / 2 - 10;
        const int loY = wa.top + EH_ / 2 + 10,  hiY = wa.bottom - EH_ / 2 - 10;
        cx = hiX >= loX ? std::clamp(cx, loX, hiX) : (wa.left + wa.right) / 2;
        cy = hiY >= loY ? std::clamp(cy, loY, hiY) : (wa.top + wa.bottom) / 2;
    }
    pos_ = { cx - WIN_W / 2, cy - WIN_H / 2 };
    fromX_ = std::clamp(WIN_W / 2.0f + (float)(rawX - cx), 40.0f, WIN_W - 40.0f);   // the balloon starts at the circle (kept inside this window)
    fromY_ = std::clamp(WIN_H / 2.0f + (float)(rawY - cy), 40.0f, WIN_H - 40.0f);
    t_.tune(0.19f, 0.86f);  t_.snap(0.0f);  t_.target = 1.0f;
    e_.tune(0.34f, 0.84f);  e_.snap(0.0f);
    selF_.tune(0.22f, 0.90f); selF_.snap((float)sel_);
    fill_.tune(0.28f, 0.92f); fill_.snap(items_.size() > 1 ? 0.88f : 0.97f);
    hint_.tune(0.18f, 0.9f); hint_.snap(0.0f); over_.tune(0.16f, 0.72f); over_.snap(0.0f); dragTitle_.clear();
    open_ = true; closing_ = false; drag_ = false; placed_ = false; expandIdx_ = -1; pressCard_ = pressChip_ = -1; hotChip_ = -1;
    cand_ = nullptr; capTimer_ = 0.0; wheelAcc_ = 0.0f;
    rgnHole_ = true; applyRegion(false);                  // (make sure no stale hole is left from an earlier session)
    btnWas_ = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;     // the press that let the circle go must not count as a click-off
    dirty_ = true;
    render();
    SetWindowPos(hwnd_, HWND_TOPMOST, pos_.x, pos_.y, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

void Spaces::close() {
    if (!open_ || closing_) return;
    if (GetCapture() == hwnd_) ReleaseCapture();
    drag_ = false; pressCard_ = pressChip_ = -1;
    releaseAll();                                          // every window goes back where it was
    closing_ = true; t_.target = 0.0f; e_.target = 0.0f;
    dirty_ = true;
}

bool Spaces::animating() const {
    if (!open_) return false;
    for (const auto& it : items_) if (it.born < 1.0f || it.capDelay > 0.0) return true;
    return !t_.settled() || !e_.settled() || !selF_.settled() || !fill_.settled() || !hint_.settled() || !over_.settled() || drag_;
}

void Spaces::keepOnTop() {
    if (open_ && hwnd_) SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

bool Spaces::onEscape() {
    if (!open_ || closing_) return false;
    if (expandedNow()) { collapse(); return true; }
    POINT pt; GetCursorPos(&pt);
    const RECT bs = bubbleScreen();
    if (!PtInRect(&bs, pt)) return false;                  // Esc elsewhere on the desktop is not for the Space
    close();
    return true;
}

// ======================================================================================================================
//  windows in / out
// ======================================================================================================================
bool Spaces::eligible(HWND h) const {
    if (!h || h == hwnd_ || !IsWindow(h) || !IsWindowVisible(h)) return false;
    if (h == GetDesktopWindow() || h == GetShellWindow()) return false;
    DWORD pid = 0; GetWindowThreadProcessId(h, &pid);
    if (pid == GetCurrentProcessId()) return false;        // never the notch's own windows
    wchar_t cls[64] = {};
    GetClassNameW(h, cls, 64);
    if (!wcscmp(cls, L"Shell_TrayWnd") || !wcscmp(cls, L"Shell_SecondaryTrayWnd") || !wcscmp(cls, L"Progman") || !wcscmp(cls, L"WorkerW")) return false;
    const LONG_PTR ex = GetWindowLongPtrW(h, GWL_EXSTYLE), st = GetWindowLongPtrW(h, GWL_STYLE);
    if (ex & WS_EX_TOOLWINDOW) return false;
    if ((st & WS_CAPTION) != WS_CAPTION) return false;
    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) return false;
    wchar_t title[8] = {};
    if (!GetWindowTextW(h, title, 8)) return false;
    return true;
}

HWND Spaces::windowAt(POINT pt) const {
    HWND h = WindowFromPoint(pt);
    if (!h) return nullptr;
    h = GetAncestor(h, GA_ROOT);
    return eligible(h) ? h : nullptr;
}

bool Spaces::hasWindow(HWND h) const {
    for (const auto& it : items_) if (it.hwnd == h) return true;
    return false;
}

// The window's picture, cropped to its visible frame (no invisible resize borders), kept at up to 800px wide.
void Spaces::capture(Item& it) {
    if (!it.hwnd || !IsWindow(it.hwnd) || IsIconic(it.hwnd)) return;
    RECT wr; if (!GetWindowRect(it.hwnd, &wr)) return;
    const int w = wr.right - wr.left, h = wr.bottom - wr.top;
    if (w < 16 || h < 16 || w > 8000 || h > 8000) return;
    RECT fr{};
    if (FAILED(DwmGetWindowAttribute(it.hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &fr, sizeof(fr)))) fr = wr;
    const int cx0 = std::clamp((int)(fr.left - wr.left), 0, w - 1), cy0 = std::clamp((int)(fr.top - wr.top), 0, h - 1);
    const int cw = std::clamp((int)(fr.right - fr.left), 1, w - cx0), ch = std::clamp((int)(fr.bottom - fr.top), 1, h - cy0);
    HDC sdc = GetDC(nullptr);
    HDC mdc = CreateCompatibleDC(sdc);
    HBITMAP bm = CreateCompatibleBitmap(sdc, w, h);
    HGDIOBJ old = SelectObject(mdc, bm);
    const BOOL ok = PrintWindow(it.hwnd, mdc, 2 /*PW_RENDERFULLCONTENT*/);
    if (ok) {
        const int tw = std::min(cw, 800), th = std::max(1, (int)((long long)ch * tw / cw));
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = tw; bi.bmiHeader.biHeight = -th;
        bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        HBITMAP dib = CreateDIBSection(sdc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        HDC ddc = CreateCompatibleDC(sdc);
        if (dib && bits && ddc) {
            HGDIOBJ o2 = SelectObject(ddc, dib);
            SetStretchBltMode(ddc, HALFTONE); SetBrushOrgEx(ddc, 0, 0, nullptr);
            StretchBlt(ddc, 0, 0, tw, th, mdc, cx0, cy0, cw, ch, SRCCOPY);
            GdiFlush();
            it.px.assign((const uint32_t*)bits, (const uint32_t*)bits + (size_t)tw * th);
            for (auto& p : it.px) p |= 0xFF000000u;
            it.tw = tw; it.th = th; it.bmp.Reset();
            SelectObject(ddc, o2);
        }
        if (ddc) DeleteDC(ddc);
        if (dib) DeleteObject(dib);
    }
    SelectObject(mdc, old);
    DeleteObject(bm);
    DeleteDC(mdc);
    ReleaseDC(nullptr, sdc);
    dirty_ = true;
}

// The window's icon as a 32x32 premultiplied bitmap: drawn once on black and once on white, alpha = how much the two differ.
void Spaces::grabIcon(Item& it) {
    HICON ic = nullptr; DWORD_PTR r = 0;
    if (SendMessageTimeoutW(it.hwnd, WM_GETICON, ICON_SMALL2, 0, SMTO_ABORTIFHUNG, 60, &r)) ic = (HICON)r;
    if (!ic && SendMessageTimeoutW(it.hwnd, WM_GETICON, ICON_BIG, 0, SMTO_ABORTIFHUNG, 60, &r)) ic = (HICON)r;
    if (!ic) ic = (HICON)GetClassLongPtrW(it.hwnd, GCLP_HICONSM);
    if (!ic) ic = (HICON)GetClassLongPtrW(it.hwnd, GCLP_HICON);
    if (!ic) return;
    const int N = 32;
    HDC sdc = GetDC(nullptr);
    std::vector<uint32_t> px[2];
    for (int pass = 0; pass < 2; ++pass) {
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = N; bi.bmiHeader.biHeight = -N;
        bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        HBITMAP dib = CreateDIBSection(sdc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        HDC dc = CreateCompatibleDC(sdc);
        if (dib && bits && dc) {
            HGDIOBJ o = SelectObject(dc, dib);
            uint32_t* p = (uint32_t*)bits;
            for (int k = 0; k < N * N; ++k) p[k] = pass ? 0x00FFFFFFu : 0x00000000u;
            DrawIconEx(dc, 0, 0, ic, N, N, 0, nullptr, DI_NORMAL);
            GdiFlush();
            px[pass].assign(p, p + N * N);
            SelectObject(dc, o);
        }
        if (dc) DeleteDC(dc);
        if (dib) DeleteObject(dib);
    }
    ReleaseDC(nullptr, sdc);
    if (px[0].size() != (size_t)N * N || px[1].size() != (size_t)N * N) return;
    it.iconPx.resize((size_t)N * N);
    bool any = false;
    for (int k = 0; k < N * N; ++k) {
        const uint32_t b = px[0][k], w = px[1][k];
        const int dB = (int)(w & 255) - (int)(b & 255), dG = (int)((w >> 8) & 255) - (int)((b >> 8) & 255), dR = (int)((w >> 16) & 255) - (int)((b >> 16) & 255);
        const int a = std::clamp(255 - (dB + dG + dR) / 3, 0, 255);
        if (a > 8) any = true;
        it.iconPx[k] = ((uint32_t)a << 24) | (b & 0x00FFFFFFu);
    }
    if (!any) it.iconPx.clear();
    it.iconBmp.Reset();
}

void Spaces::park(Item& it) {
    if (!it.hwnd || !IsWindow(it.hwnd)) return;
    const RECT hs = holeScreen();
    const int w = hs.right - hs.left, h = hs.bottom - hs.top;
    const int x = GetSystemMetrics(SM_XVIRTUALSCREEN) - w - 300, y = GetSystemMetrics(SM_YVIRTUALSCREEN);
    SetWindowPos(it.hwnd, it.wasTop ? HWND_TOPMOST : HWND_NOTOPMOST, x, y, w, h, SWP_NOACTIVATE);
    it.parked = true;
}

void Spaces::addWindow(HWND h) {
    if (!h || hasWindow(h) || (int)items_.size() >= MAX_ITEMS) return;
    if (expandIdx_ >= 0) collapse();
    Item it;
    it.hwnd = h;
    SetPropW(h, L"NotchSpaced", (HANDLE)1);                // WindowChrome ("Mac-style windows") must not skin a window the Space is holding
    it.orig.length = sizeof(it.orig);
    GetWindowPlacement(h, &it.orig);                       // remembered exactly (maximised / minimised / rect)
    it.wasTop = (GetWindowLongPtrW(h, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
    if (IsIconic(h)) ShowWindow(h, SW_RESTORE);
    if (IsZoomed(h)) ShowWindow(h, SW_RESTORE);            // a maximised window is resized to fit the Space
    wchar_t t[256] = {}; GetWindowTextW(h, t, 256); it.title = t;
    capture(it);                                           // the picture it has right now (shown at once) ...
    grabIcon(it);
    park(it);                                              // ... then it steps aside, resized to the opened shape ...
    it.capDelay = 0.18;                                    // ... and is photographed again once it has repainted at that size
    it.born = 0.0f;
    items_.push_back(std::move(it));
    sel_ = (int)items_.size() - 1;
    selF_.target = (float)sel_;
    dirty_ = true;
}

void Spaces::releaseItem(int idx, bool restorePlacement) {
    if (idx < 0 || idx >= (int)items_.size()) return;
    Item it = std::move(items_[idx]);
    items_.erase(items_.begin() + idx);
    if (it.hwnd && IsWindow(it.hwnd)) {
        RemovePropW(it.hwnd, L"NotchSpaced");              // free for WindowChrome again
        setSquare(it.hwnd, false);
        SetWindowPos(it.hwnd, it.wasTop ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        if (restorePlacement) {
            WINDOWPLACEMENT wp = it.orig;
            if (wp.showCmd == SW_SHOWMINIMIZED) wp.showCmd = SW_SHOWNORMAL;
            SetWindowPlacement(it.hwnd, &wp);
        }
        SetWindowPos(it.hwnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    }
    if (expandIdx_ == idx) { expandIdx_ = -1; placed_ = false; e_.target = 0.0f; }
    else if (expandIdx_ > idx) --expandIdx_;
    sel_ = std::clamp(sel_, 0, std::max(0, (int)items_.size() - 1));
    selF_.target = (float)sel_;
    dirty_ = true;
}

void Spaces::releaseAll() {
    while (!items_.empty()) releaseItem((int)items_.size() - 1, true);
    expandIdx_ = -1; placed_ = false; sel_ = 0; selF_.snap(0.0f);
}

// ======================================================================================================================
//  open a preview / shrink it again
// ======================================================================================================================
void Spaces::expand(int idx) {
    if (idx < 0 || idx >= (int)items_.size() || closing_) return;
    sel_ = idx; selF_.target = (float)idx;
    expandIdx_ = idx; placed_ = false;
    e_.target = 1.0f;                                      // grows; tick() puts the real window in once it has finished growing
    dirty_ = true;
}

void Spaces::placeInto(int idx) {
    if (idx < 0 || idx >= (int)items_.size()) return;
    Item& it = items_[idx];
    if (!it.hwnd || !IsWindow(it.hwnd)) return;
    if (IsIconic(it.hwnd)) ShowWindow(it.hwnd, SW_RESTORE);
    if (IsZoomed(it.hwnd)) ShowWindow(it.hwnd, SW_RESTORE);
    setSquare(it.hwnd, true);                              // square corners: nothing of the desktop can peek through them
    const RECT hs = holeScreen();
    RECT wr{}, fr{};
    GetWindowRect(it.hwnd, &wr);
    if (FAILED(DwmGetWindowAttribute(it.hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &fr, sizeof(fr)))) fr = wr;
    const int iL = fr.left - wr.left, iT = fr.top - wr.top, iR = wr.right - fr.right, iB = wr.bottom - fr.bottom;   // invisible resize borders
    // 1px bigger than the hole on every side: the Space frame (drawn above it) covers the seam
    SetWindowPos(it.hwnd, HWND_TOPMOST, hs.left - iL - 1, hs.top - iT - 1, (hs.right - hs.left) + iL + iR + 2, (hs.bottom - hs.top) + iT + iB + 2,
                 SWP_SHOWWINDOW | SWP_NOACTIVATE);
    SetWindowPos(it.hwnd, hwnd_, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);   // directly below the Space window
    focusWindow(it.hwnd);
    it.parked = false;
    placed_ = true;
    dirty_ = true;
}

// Chip clicked while a window is open: that window goes back to its preview, the other one takes its place.
void Spaces::switchTo(int idx) {
    if (idx < 0 || idx >= (int)items_.size() || closing_ || idx == expandIdx_) return;
    if (expandIdx_ >= 0 && expandIdx_ < (int)items_.size() && placed_) { Item& o = items_[expandIdx_]; capture(o); park(o); }
    sel_ = idx; selF_.snap((float)idx);
    expandIdx_ = idx; placed_ = false;
    dirty_ = true;
    if (e_.pos >= 0.999f) placeInto(idx);
}

void Spaces::collapse() {
    if (expandIdx_ < 0 || expandIdx_ >= (int)items_.size()) { expandIdx_ = -1; e_.target = 0.0f; placed_ = false; return; }
    Item& it = items_[expandIdx_];
    if (IsIconic(it.hwnd)) ShowWindow(it.hwnd, SW_RESTORE);
    if (placed_) { capture(it); park(it); }                // last look at it becomes the preview; then it steps out of the way
    placed_ = false;
    expandIdx_ = -1;
    e_.target = 0.0f;
    dirty_ = true;
}

// ======================================================================================================================
//  per-frame
// ======================================================================================================================
void Spaces::tick(double dt) {
    if (!open_ || !hwnd_) return;
    const float fdt = (float)dt;
    t_.step(fdt); e_.step(fdt); selF_.step(fdt); fill_.step(fdt); hint_.step(fdt); over_.step(fdt);
    fill_.target = items_.size() > 1 ? 0.88f : 0.97f;
    if (!t_.settled() || !e_.settled() || !selF_.settled() || !fill_.settled() || !hint_.settled() || !over_.settled()) dirty_ = true;
    for (auto& it : items_) {
        if (it.born < 1.0f) { it.born = std::min(1.0f, it.born + fdt * 3.2f); dirty_ = true; }
        if (it.capDelay > 0.0) { it.capDelay -= dt; if (it.capDelay <= 0.0) { it.capDelay = 0.0; if (it.parked) capture(it); } }
    }
    if (closing_ && t_.pos < 0.03f) {                      // shrunk away
        applyRegion(false);
        ShowWindow(hwnd_, SW_HIDE);
        open_ = closing_ = false;
        return;
    }

    // a grouped window that was closed by its own app just leaves the group
    for (int i = (int)items_.size() - 1; i >= 0; --i) {
        if (IsWindow(items_[i].hwnd)) continue;
        items_.erase(items_.begin() + i);
        if (expandIdx_ == i) { expandIdx_ = -1; placed_ = false; e_.target = 0.0f; }
        else if (expandIdx_ > i) --expandIdx_;
        sel_ = std::clamp(sel_, 0, std::max(0, (int)items_.size() - 1));
        selF_.target = (float)sel_;
        dirty_ = true;
    }

    // once the Space has finished growing, the real window moves into it
    if (expandIdx_ >= 0 && e_.target > 0.5f && !placed_ && e_.pos >= 0.999f) placeInto(expandIdx_);

    // the opened window: keep it directly under the Space frame; minimise = back to the carousel; maximise = back into the hole
    if (placed_ && expandIdx_ >= 0 && expandIdx_ < (int)items_.size()) {
        HWND rw = items_[expandIdx_].hwnd;
        if (IsIconic(rw)) { collapse(); }
        else if (IsZoomed(rw)) { placeInto(expandIdx_); }
        else if (GetWindow(hwnd_, GW_HWNDNEXT) != rw) SetWindowPos(rw, hwnd_, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }

    // ---- global mouse: drag a window in / click off ----
    const bool btn = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
    POINT pt; GetCursorPos(&pt);
    const RECT bs = bubbleScreen();
    const bool inB = PtInRect(&bs, pt) != 0;
    if (btn && !btnWas_) {
        if (!inB) {
            if (expandedNow() && !closing_) collapse();    // click off the opened Space: it shrinks back
            cand_ = windowAt(pt);                          // maybe the start of dragging a window in
            if (cand_ && hasWindow(cand_)) cand_ = nullptr;
            if (cand_) GetWindowRect(cand_, &candRect0_);
        } else cand_ = nullptr;
    }
    if (!btn && btnWas_) {
        if (cand_ && IsWindow(cand_) && !hasWindow(cand_)) {
            RECT r; GetWindowRect(cand_, &r);
            const bool moved = std::abs(r.left - candRect0_.left) > 6 || std::abs(r.top - candRect0_.top) > 6;
            if (inB && moved) addWindow(cand_);
        }
        cand_ = nullptr;
        if (placed_ && expandIdx_ >= 0 && expandIdx_ < (int)items_.size()) {     // the opened window was let go: back into its frame, unless it was taken out
            Item& it = items_[expandIdx_];
            RECT fr{}; DwmGetWindowAttribute(it.hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &fr, sizeof(fr));
            const POINT c{ (fr.left + fr.right) / 2, (fr.top + fr.bottom) / 2 };
            if (!PtInRect(&bs, c)) { const int k = expandIdx_; e_.target = 0.0f; releaseItem(k, false); }
            else {
                const RECT hs = holeScreen();
                if (std::abs(fr.left - hs.left) > 4 || std::abs(fr.top - hs.top) > 4 || std::abs(fr.right - hs.right) > 4 || std::abs(fr.bottom - hs.bottom) > 4) placeInto(expandIdx_);
            }
        }
    }
    {   // a window is being dragged (something grabbed outside, and it has moved): the Space lights up, and says "drop" when it is over it
        bool dragging = false;
        if (btn && cand_ && IsWindow(cand_)) {
            RECT r; GetWindowRect(cand_, &r);
            dragging = std::abs(r.left - candRect0_.left) > 6 || std::abs(r.top - candRect0_.top) > 6;
            if (dragging && dragTitle_.empty()) { wchar_t t[128] = {}; GetWindowTextW(cand_, t, 128); dragTitle_ = t; }
        }
        if (dragging && expandedNow()) collapse();         // the opened Space steps back so there is a clear place to drop
        hint_.target = dragging ? 1.0f : 0.0f;
        over_.target = (dragging && inB && !expandedNow()) ? 1.0f : 0.0f;
        if (!dragging && hint_.pos < 0.02f) dragTitle_.clear();
    }
    btnWas_ = btn;
    if (drag_ && !btn) { drag_ = false; if (GetCapture() == hwnd_) ReleaseCapture(); }
    if ((pressCard_ >= 0 || pressChip_ >= 0) && !btn) pressCard_ = pressChip_ = -1;

    // the opened window dragged out of the Space while still held: it leaves the group the moment its middle is outside
    if (placed_ && btn && expandIdx_ >= 0 && expandIdx_ < (int)items_.size()) {
        RECT fr{}; DwmGetWindowAttribute(items_[expandIdx_].hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &fr, sizeof(fr));
        const POINT c{ (fr.left + fr.right) / 2, (fr.top + fr.bottom) / 2 };
        if (!PtInRect(&bs, c)) { const int k = expandIdx_; e_.target = 0.0f; releaseItem(k, false); }
    }

    // previews of what is in the Space refresh now and then
    capTimer_ += dt;
    if (capTimer_ >= 0.8 && e_.pos < 0.05f && !items_.empty() && !closing_) {
        capTimer_ = 0.0;
        for (int k = -1; k <= 1; ++k) { const int i = sel_ + k; if (i >= 0 && i < (int)items_.size() && items_[i].parked) capture(items_[i]); }
    }

    // the opened window's region hole follows the state
    applyRegion(placed_ && e_.pos >= 0.999f && expandIdx_ >= 0 && expandIdx_ < (int)items_.size() && !closing_);

    if (dirty_) { dirty_ = false; render(); }
}

// ======================================================================================================================
//  input
// ======================================================================================================================
LRESULT Spaces::wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
        case WM_LBUTTONDOWN: {
            if (closing_) return 0;
            const float x = (float)GET_X_LPARAM(lp), y = (float)GET_Y_LPARAM(lp);
            const Layout L = layout();
            if (!L.bub.contains(x, y)) return 0;                                    // the soft shadow around it
            if (closeBox(L).contains(x, y)) { close(); return 0; }                  // the red dot, as in Settings
            const int chip = chipAt(x, y);
            if (chip >= 0) { pressChip_ = chip; SetCapture(hwnd); return 0; }       // click = choose; pull it out of the Space = take it out
            if (!expandedNow()) {
                const int hit = cardAt(x, y);
                if (hit >= 0) { pressCard_ = hit; SetCapture(hwnd); return 0; }     // click opens it; pulling it out of the Space takes it out
            }
            POINT cur; GetCursorPos(&cur);                                          // anywhere else: pick the Space up
            grab_ = { cur.x - pos_.x, cur.y - pos_.y };
            drag_ = true;
            SetCapture(hwnd);
            return 0;
        }
        case WM_MOUSELEAVE:
            closeHot_ = false; hotChip_ = -1; dirty_ = true;
            return 0;
        case WM_MOUSEMOVE: {
            const float x = (float)GET_X_LPARAM(lp), y = (float)GET_Y_LPARAM(lp);
            const Layout L = layout();
            const bool ch = !closing_ && closeBox(L).contains(x, y);
            const int hc = closing_ ? -1 : chipAt(x, y);
            if (ch != closeHot_ || hc != hotChip_) { closeHot_ = ch; hotChip_ = hc; dirty_ = true; }
            TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd, 0 };
            TrackMouseEvent(&tme);

            if (drag_) {
                POINT cur; GetCursorPos(&cur);
                const int vx = GetSystemMetrics(SM_XVIRTUALSCREEN), vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
                const int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN), vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
                pos_.x = std::clamp((int)(cur.x - grab_.x), vx - WIN_W + 160, vx + vw - 160);
                pos_.y = std::clamp((int)(cur.y - grab_.y), vy - MARGIN, vy + vh - 90);
                SetWindowPos(hwnd, nullptr, pos_.x, pos_.y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
                if (placed_ && expandIdx_ >= 0 && expandIdx_ < (int)items_.size()) placeInto(expandIdx_);   // the opened window travels with it
                return 0;
            }
            if (pressCard_ >= 0 || pressChip_ >= 0) {                               // held on a preview / chip: pulled out of the Space = taken out of the group
                POINT cur; GetCursorPos(&cur);
                RECT bs = bubbleScreen(); InflateRect(&bs, 24, 24);
                if (!PtInRect(&bs, cur)) {
                    const int k = pressCard_ >= 0 ? pressCard_ : pressChip_;
                    pressCard_ = pressChip_ = -1;
                    if (GetCapture() == hwnd) ReleaseCapture();
                    releaseItem(k, true);
                }
                return 0;
            }
            return 0;
        }
        case WM_MOUSEWHEEL: {                                                       // scroll to choose (collapsed) / to switch window (opened, over the header)
            if (items_.size() < 2 || closing_) return 0;
            const ULONGLONG now = GetTickCount64();
            if (now - wheelT_ > 250) wheelAcc_ = 0.0f;
            wheelT_ = now;
            wheelAcc_ += (float)GET_WHEEL_DELTA_WPARAM(wp);
            if (std::fabs(wheelAcc_) < 100.0f) return 0;
            const int step = wheelAcc_ > 0 ? -1 : 1;
            wheelAcc_ = 0.0f;
            const int to = std::clamp(sel_ + step, 0, (int)items_.size() - 1);
            if (expandedNow()) { if (to != sel_) switchTo(to); }
            else if (e_.pos < 0.05f) { sel_ = to; selF_.target = (float)sel_; }
            dirty_ = true;
            return 0;
        }
        case WM_LBUTTONUP: {
            if (drag_) { drag_ = false; if (GetCapture() == hwnd) ReleaseCapture(); }
            const int pc = pressCard_, pch = pressChip_;
            pressCard_ = pressChip_ = -1;
            if (pc >= 0 || pch >= 0) {
                if (GetCapture() == hwnd) ReleaseCapture();
                const float x = (float)GET_X_LPARAM(lp), y = (float)GET_Y_LPARAM(lp);
                if (pch >= 0 && chipAt(x, y) == pch) {
                    if (expandedNow()) switchTo(pch);
                    else { sel_ = pch; selF_.target = (float)pch; dirty_ = true; }
                } else if (pc >= 0 && cardAt(x, y) == pc) {
                    if (pc == sel_) expand(pc);                                     // the chosen one opens
                    else { sel_ = pc; selF_.target = (float)pc; dirty_ = true; }    // a neighbour just comes to the front
                }
            }
            return 0;
        }
        case WM_CAPTURECHANGED:
            drag_ = false;
            return 0;
        default: break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// ======================================================================================================================
//  drawing
// ======================================================================================================================
void Spaces::present() {
    SIZE sz{ WIN_W, WIN_H };
    POINT src{ 0, 0 };
    BLENDFUNCTION blend{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    UpdateLayeredWindow(hwnd_, nullptr, &pos_, &sz, memDC_, &src, 0, &blend, ULW_ALPHA);
}

void Spaces::render() {
    if (!hwnd_ || !rt_ || !d2dOk_) return;
    RECT rc{ 0, 0, WIN_W, WIN_H };
    rt_->BindDC(memDC_, &rc);
    rt_->BeginDraw();
    rt_->Clear(D2D1::ColorF(0, 0, 0, 0));

    const Layout L = layout();
    const float ca = clamp01(t_.pos * 8.0f);                         // (only the very last frames of a close fade)
    const float e  = clamp01(e_.pos);
    const float ee = smooth(e);
    const float l = L.bub.l, tp = L.bub.t, r = L.bub.r, b = L.bub.b, rad = L.rad;
    const float bx = (l + r) / 2;
    const int   n = (int)items_.size();
    ID2D1SolidColorBrush* br = brush_.Get();

    auto roundRect = [&](float a, float t2, float c, float d, float rr) { return D2D1::RoundedRect(D2D1::RectF(a, t2, c, d), rr, rr); };
    auto text = [&](const std::wstring& s, IDWriteTextFormat* fmt, float x0, float y0, float x1, float y1, float a) {
        if (!fmt || s.empty() || a < 0.01f) return;
        br->SetColor(D2D1::ColorF(1, 1, 1, a));
        rt_->PushAxisAlignedClip(rf(x0, y0, x1, y1), D2D1_ANTIALIAS_MODE_ALIASED);
        rt_->DrawText(s.c_str(), (UINT32)s.size(), fmt, rf(x0, y0, x1, y1), br);
        rt_->PopAxisAlignedClip();
    };
    auto iconBitmap = [&](Item& it) -> ID2D1Bitmap* {
        if (!it.iconBmp && it.iconPx.size() == 32u * 32u) {
            D2D1_BITMAP_PROPERTIES bp = D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
            rt_->CreateBitmap(D2D1::SizeU(32, 32), it.iconPx.data(), 32 * 4, &bp, it.iconBmp.GetAddressOf());
        }
        return it.iconBmp.Get();
    };
    auto drawIcon = [&](Item& it, float cx, float cy, float sz, float a) {      // the window's icon, or its first letter on a coloured disc
        if (ID2D1Bitmap* ib = iconBitmap(it)) {
            rt_->DrawBitmap(ib, rf(cx - sz / 2, cy - sz / 2, cx + sz / 2, cy + sz / 2), a, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
            return;
        }
        uint32_t hsh = 2166136261u; for (wchar_t c : it.title) hsh = (hsh ^ (uint32_t)c) * 16777619u;
        const float hr = 0.25f + 0.35f * ((hsh & 255) / 255.0f), hg = 0.30f + 0.35f * (((hsh >> 8) & 255) / 255.0f), hb = 0.45f + 0.40f * (((hsh >> 16) & 255) / 255.0f);
        br->SetColor(D2D1::ColorF(hr, hg, hb, a));
        rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), sz / 2, sz / 2), br);
        std::wstring ch = it.title.empty() ? L"?" : std::wstring(1, (wchar_t)towupper(it.title[0]));
        text(ch, sz >= 40.0f ? fBig_.Get() : fLabel_.Get(), cx - sz / 2, cy - sz / 2, cx + sz / 2, cy + sz / 2, a);
    };

    // ---- the popup body ----
    // While it opens / closes it is the BALLOON (Pull.h, balloonOf): the black circle you let go of is the skin, the content inflates
    // from its centre and pushes the black outwards until only the 2px outline is left. Once open it is the plain Settings look:
    // soft shadow, dark fill, solid black 2px outline (and, with a window inside, a hole in it).
    const bool holeNow = placed_ && e_.pos >= 0.999f && expandIdx_ >= 0 && expandIdx_ < n && !closing_;
    const float tOpen = t_.pos;
    const bool growing = tOpen < 0.995f && !holeNow;
    bool layerOn = false;
    const float contentA = clamp01(tOpen / 0.30f);                    // the content is simply there; this only softens its first pixels
    if (growing) {
        const pull::Balloon bal = pull::balloonOf(tOpen, fromX_, fromY_, 2.0f * pull::ISLAND_R, 2.0f * pull::ISLAND_R,
                                                  (l + r) / 2, (tp + b) / 2, r - l, b - tp, rad);
        const pull::BalloonRect& o = bal.outer;
        for (int k = 2; k >= 1; --k) {
            br->SetColor(D2D1::ColorF(0, 0, 0, 0.06f * clamp01(tOpen)));
            rt_->FillRoundedRectangle(roundRect(o.l - k * 3.0f, o.t - k * 1.5f + 5.0f, o.r + k * 3.0f, o.b + k * 3.0f + 5.0f, o.rad + k * 3.0f), br);
        }
        br->SetColor(D2D1::ColorF(0, 0, 0, 1.0f));                    // the black outline: one thickness from first frame to last
        rt_->FillRoundedRectangle(roundRect(o.l, o.t, o.r, o.b, o.rad), br);
        if (bal.hasFace) {                                            // inside it: the tile's glass and its liquid picture ...
            const pull::BalloonRect& fc = bal.face;
            const pullicon::GlassColors gc = pullicon::glassColors((int)pull::Tile::Spaces);
            D2D1_GRADIENT_STOP gs[2] = { { 0.0f, D2D1::ColorF(gc.tr, gc.tg, gc.tb, 1) }, { 1.0f, D2D1::ColorF(gc.br, gc.bg, gc.bb, 1) } };
            ComPtr<ID2D1GradientStopCollection> sco; ComPtr<ID2D1LinearGradientBrush> lb;
            rt_->CreateGradientStopCollection(gs, 2, sco.GetAddressOf());
            if (sco) rt_->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(D2D1::Point2F(0, fc.t), D2D1::Point2F(0, fc.b)), sco.Get(), lb.GetAddressOf());
            if (lb) rt_->FillRoundedRectangle(roundRect(fc.l, fc.t, fc.r, fc.b, fc.rad), lb.Get());
            const float pic = 1.0f - smooth(clamp01((tOpen - 0.12f) / 0.30f));
            const float cxf = (fc.l + fc.r) / 2, cyf = (fc.t + fc.b) / 2, rf = bal.circle / 2.0f;
            pullicon::drawGlassGlow(rt_.Get(), cxf, cyf, rf, pic);
            pullicon::drawTileIcon(rt_.Get(), icons_, (int)pull::Tile::Spaces, cxf, cyf, rf * 1.08f, pic);
            ComPtr<ID2D1RoundedRectangleGeometry> faceGeo;                 // the rim of the lens, carried along, easing away as it settles
            if (SUCCEEDED(d2d_->CreateRoundedRectangleGeometry(roundRect(fc.l, fc.t, fc.r, fc.b, fc.rad), faceGeo.GetAddressOf())))
                pullicon::drawGlassRim(rt_.Get(), fc.l, fc.t, fc.r, fc.b, faceGeo.Get(), 1.0f - smooth(clamp01((tOpen - 0.50f) / 0.50f)), 1.3f);
        }
        if (bal.hasCore) {                                            // ... pushed out by the content inflating from the centre
            const pull::BalloonRect& in = bal.core;
            br->SetColor(D2D1::ColorF(0.055f, 0.055f, 0.063f, 1.0f));
            rt_->FillRoundedRectangle(roundRect(in.l, in.t, in.r, in.b, in.rad), br);
            ComPtr<ID2D1RoundedRectangleGeometry> mask;
            if (SUCCEEDED(d2d_->CreateRoundedRectangleGeometry(roundRect(in.l, in.t, in.r, in.b, in.rad), mask.GetAddressOf())) &&
                (balloonLayer_ || SUCCEEDED(rt_->CreateLayer(nullptr, balloonLayer_.GetAddressOf())))) {
                D2D1_LAYER_PARAMETERS lp = D2D1::LayerParameters(D2D1::InfiniteRect(), mask.Get(), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::IdentityMatrix(), 1.0f);
                rt_->PushLayer(&lp, balloonLayer_.Get());
                layerOn = true;
                rt_->SetTransform(D2D1::Matrix3x2F::Scale(bal.contentScale, bal.contentScale, D2D1::Point2F((l + r) / 2, (tp + b) / 2)));
            }
        }
    } else {
        for (int k = 2; k >= 1; --k) {
            br->SetColor(D2D1::ColorF(0, 0, 0, 0.06f * ca));
            rt_->FillRoundedRectangle(roundRect(l - k * 3.0f, tp - k * 1.5f + 5.0f, r + k * 3.0f, b + k * 3.0f + 5.0f, rad + k * 3.0f), br);
        }
        br->SetColor(D2D1::ColorF(0.055f, 0.055f, 0.063f, ca));
        if (holeNow) {   // the body with a window-shaped hole (the Space window's region has the same hole, so the app below is fully live)
            const pull::Box h = holeLocal();
            ComPtr<ID2D1RoundedRectangleGeometry> gOut, gHole;
            ComPtr<ID2D1GeometryGroup> grp;
            d2d_->CreateRoundedRectangleGeometry(roundRect(l, tp, r, b, rad), gOut.GetAddressOf());
            d2d_->CreateRoundedRectangleGeometry(roundRect(h.l, h.t, h.r, h.b, HOLE_R), gHole.GetAddressOf());
            ID2D1Geometry* gs[2] = { gOut.Get(), gHole.Get() };
            if (gOut && gHole) d2d_->CreateGeometryGroup(D2D1_FILL_MODE_ALTERNATE, gs, 2, grp.GetAddressOf());
            if (grp) rt_->FillGeometry(grp.Get(), br); else rt_->FillRoundedRectangle(roundRect(l, tp, r, b, rad), br);
        } else {
            rt_->FillRoundedRectangle(roundRect(l, tp, r, b, rad), br);
        }
        br->SetColor(D2D1::ColorF(0, 0, 0, ca));
        rt_->DrawRoundedRectangle(roundRect(l + 1.0f, tp + 1.0f, r - 1.0f, b - 1.0f, rad), br, 2.0f);
    }

    // ---- header: red close dot + one icon chip per window ----
    {
        const pull::Box cb = closeBox(L);
        const float ccx = (cb.l + cb.r) / 2, ccy = (cb.t + cb.b) / 2;
        br->SetColor(D2D1::ColorF(0.78f, 0.22f, 0.20f, contentA));
        rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(ccx, ccy), pull::CLOSE_DOT_R + 0.7f, pull::CLOSE_DOT_R + 0.7f), br);
        br->SetColor(D2D1::ColorF(1.0f, 0.373f, 0.341f, contentA));
        rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(ccx, ccy), pull::CLOSE_DOT_R, pull::CLOSE_DOT_R), br);
        if (closeHot_) {
            br->SetColor(D2D1::ColorF(0.30f, 0.02f, 0.02f, 0.75f * contentA));
            rt_->DrawLine(D2D1::Point2F(ccx - 2.5f, ccy - 2.5f), D2D1::Point2F(ccx + 2.5f, ccy + 2.5f), br, 1.5f);
            rt_->DrawLine(D2D1::Point2F(ccx - 2.5f, ccy + 2.5f), D2D1::Point2F(ccx + 2.5f, ccy - 2.5f), br, 1.5f);
        }
        for (int i = 0; i < n; ++i) {
            const pull::Box c = chipBox(L, i);
            const bool on = (i == sel_), hot = (i == hotChip_) || (i == pressChip_);
            if (on)       br->SetColor(D2D1::ColorF(0.04f, 0.52f, 1.0f, 0.95f * contentA));
            else          br->SetColor(D2D1::ColorF(1, 1, 1, (hot ? 0.20f : 0.09f) * contentA));
            rt_->FillRoundedRectangle(roundRect(c.l, c.t, c.r, c.b, 9.0f), br);
            drawIcon(items_[i], (c.l + c.r) / 2, (c.t + c.b) / 2, 18.0f, (on ? 1.0f : 0.88f) * contentA);
        }
        br->SetColor(D2D1::ColorF(1, 1, 1, 0.07f * contentA));         // hairline under the strip
        rt_->FillRectangle(rf(l + 18.0f, tp + HDR - 3.0f, r - 18.0f, tp + HDR - 2.0f), br);
    }

    // thumbnail with a rounded shape. The picture is scaled to COVER the rect (a window that was not yet resized into the Space
    // is cropped a little, never distorted); once it was photographed at the Space's shape it simply fills it.
    auto drawThumb = [&](Item& it, const D2D1_RECT_F& rr, float a, float radius) {
        if (a < 0.01f) return;
        br->SetColor(D2D1::ColorF(0.11f, 0.11f, 0.125f, a));
        rt_->FillRoundedRectangle(D2D1::RoundedRect(rr, radius, radius), br);
        if (!it.bmp && !it.px.empty() && it.tw > 0) {
            D2D1_BITMAP_PROPERTIES bp = D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
            rt_->CreateBitmap(D2D1::SizeU((UINT32)it.tw, (UINT32)it.th), it.px.data(), (UINT32)it.tw * 4, &bp, it.bmp.GetAddressOf());
        }
        if (it.bmp) {
            const float bw = rr.right - rr.left, bh = rr.bottom - rr.top;
            const float s = std::max(bw / (float)it.tw, bh / (float)it.th);
            const float dx = rr.left + (bw - it.tw * s) / 2, dy = rr.top + (bh - it.th * s) / 2;
            ComPtr<ID2D1BitmapBrush> bb;
            rt_->CreateBitmapBrush(it.bmp.Get(), D2D1::BitmapBrushProperties(D2D1_EXTEND_MODE_CLAMP, D2D1_EXTEND_MODE_CLAMP, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR),
                                   D2D1::BrushProperties(a, D2D1::Matrix3x2F::Scale(s, s) * D2D1::Matrix3x2F::Translation(dx, dy)), bb.GetAddressOf());
            if (bb) rt_->FillRoundedRectangle(D2D1::RoundedRect(rr, radius, radius), bb.Get());
        } else {
            drawIcon(it, (rr.left + rr.right) / 2, (rr.top + rr.bottom) / 2, std::min(64.0f, (rr.bottom - rr.top) * 0.4f), a * 0.9f);
        }
    };

    // ---- the stage: the coverflow (collapsed), growing into the opened window's area (opened) ----
    if (!holeNow) {
        const D2D1_RECT_F stage = rf(L.content.l, L.content.t, L.content.r, L.content.b);
        br->SetColor(D2D1::ColorF(0.085f, 0.085f, 0.10f, contentA));
        rt_->FillRoundedRectangle(D2D1::RoundedRect(stage, 14.0f, 14.0f), br);

        if (n == 0) {
            const float cy = (stage.top + stage.bottom) / 2;
            br->SetColor(D2D1::ColorF(1, 1, 1, 0.16f * contentA));
            rt_->DrawRoundedRectangle(D2D1::RoundedRect(rf(stage.left + 8, stage.top + 8, stage.right - 8, stage.bottom - 8), 10.0f, 10.0f), br, 1.2f);
            text(L"Drag a window here", fTitle_.Get(), stage.left, cy - 16.0f, stage.right, cy + 12.0f, 0.8f * contentA);
        } else {
            std::vector<int> order((size_t)n);
            for (int i = 0; i < n; ++i) order[(size_t)i] = i;
            std::sort(order.begin(), order.end(), [&](int a, int c) { return std::fabs((float)a - selF_.pos) > std::fabs((float)c - selF_.pos); });   // far ones first
            rt_->PushAxisAlignedClip(stage, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
            for (int i : order) {
                D2D1_RECT_F cr; float ad, al;
                if (!cardPose(L, i, cr, ad, al)) continue;
                const float rr = lerpf(14.0f, HOLE_R, ee);
                const float aa = al * contentA;
                drawThumb(items_[i], cr, aa, rr);
                const float away = ad * (1.0f - ee);
                if (away > 0.01f) {                                                      // the ones waiting behind are dimmed
                    br->SetColor(D2D1::ColorF(0.055f, 0.055f, 0.063f, 0.52f * away * aa));
                    rt_->FillRoundedRectangle(D2D1::RoundedRect(cr, rr, rr), br);
                }
                br->SetColor(D2D1::ColorF(1, 1, 1, lerpf(0.16f, 0.30f, 1.0f - ad) * (1.0f - ee) * aa));
                rt_->DrawRoundedRectangle(D2D1::RoundedRect(rf(cr.left + 0.5f, cr.top + 0.5f, cr.right - 0.5f, cr.bottom - 0.5f), rr, rr), br, 1.0f);
            }
            rt_->PopAxisAlignedClip();
        }
    }

    // ---- a window is being dragged: the Space glows; over it, it grows and says so ----
    {
        const float hA = clamp01(hint_.pos) * contentA, oA = clamp01(over_.pos) * contentA;
        if (hA > 0.01f) {
            for (int k = 3; k >= 1; --k) {
                br->SetColor(D2D1::ColorF(0.04f, 0.52f, 1.0f, (0.05f + 0.07f * oA) * hA));
                rt_->DrawRoundedRectangle(roundRect(l - k * 2.0f, tp - k * 2.0f, r + k * 2.0f, b + k * 2.0f, rad + k * 2.0f), br, 3.0f);
            }
            br->SetColor(D2D1::ColorF(0.04f, 0.52f, 1.0f, (0.45f + 0.5f * oA) * hA));
            rt_->DrawRoundedRectangle(roundRect(l + 1.0f, tp + 1.0f, r - 1.0f, b - 1.0f, rad), br, 2.5f);
        }
        if (oA > 0.02f) {
            const D2D1_RECT_F c = rf(L.content.l, L.content.t, L.content.r, L.content.b);
            br->SetColor(D2D1::ColorF(0.03f, 0.10f, 0.22f, 0.80f * oA));
            rt_->FillRoundedRectangle(D2D1::RoundedRect(c, 14.0f, 14.0f), br);
            br->SetColor(D2D1::ColorF(0.04f, 0.52f, 1.0f, 0.85f * oA));
            rt_->DrawRoundedRectangle(D2D1::RoundedRect(rf(c.left + 6.0f, c.top + 6.0f, c.right - 6.0f, c.bottom - 6.0f), 10.0f, 10.0f), br, 1.5f);
            const float cy = (c.top + c.bottom) / 2;
            text(L"Drop to add", fTitle_.Get(), c.left + 12.0f, cy - 18.0f, c.right - 12.0f, cy + 8.0f, oA);
            text(dragTitle_, fSmall_.Get(), c.left + 16.0f, cy + 8.0f, c.right - 16.0f, cy + 30.0f, 0.55f * oA);
        }
    }

    if (layerOn) { rt_->SetTransform(D2D1::Matrix3x2F::Identity()); rt_->PopLayer(); }
    rt_->EndDraw();
    present();
}
