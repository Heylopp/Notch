#include "Terminal.h"
#include "NotchSettings.h"
#include "Squircle.h"
#include "Constants.h"
#include "AssistantOrb.h"
#include <windowsx.h>
#include <algorithm>
#include <cmath>
#include <cwchar>
#include <cwctype>

using Microsoft::WRL::ComPtr;

namespace {
constexpr int   MARGIN  = 28;                 // soft-shadow margin around the panel
constexpr float PW_N = 400.0f, PH_N = 580.0f; // normal size (a conversation is tall, like Messages)
constexpr float PW_L = 520.0f, PH_L = 700.0f; // the green light's "bigger"
constexpr int   MAX_WIN_W = (int)PW_L + 2 * MARGIN;
constexpr int   MAX_WIN_H = (int)PH_L + 2 * MARGIN;
constexpr float HDR_H   = 66.0f;
constexpr float RADIUS  = 26.0f;
constexpr float CAP_W   = termdock::W, CAP_H = termdock::H;   // the capsule hanging from the top edge, with the orb in it
constexpr float CAP_EXT = 14.0f;              // the capsule's top is carried above the screen edge so it is flat there
constexpr float ORB_R   = 8.0f;
constexpr float NOTCH_Y = 16.0f;              // capsule centre, from the top edge
constexpr float SQUEEZE_FAR = 300.0f, SQUEEZE_NEAR = 70.0f;   // distance (px) from the notch where the pull starts / is complete
constexpr int   MAX_MSGS = 120;
constexpr wchar_t CLS[]     = L"NotchTerminalWndClass";
constexpr wchar_t DOT_CLS[] = L"NotchTerminalDotWndClass";
constexpr D2D1_DRAW_TEXT_OPTIONS TXT_OPT = (D2D1_DRAW_TEXT_OPTIONS)(D2D1_DRAW_TEXT_OPTIONS_CLIP | 4);   // 4 = coloured emoji

inline float clamp01(float v) { return std::clamp(v, 0.0f, 1.0f); }
inline float lerpf(float a, float b, float t) { return a + (b - a) * t; }
inline float smooth(float t) { t = clamp01(t); return t * t * (3.0f - 2.0f * t); }
inline float easeOutBack(float t) { t = clamp01(t); const float c1 = 1.70158f, c3 = c1 + 1.0f; const float u = t - 1.0f; return 1.0f + c3 * u * u * u + c1 * u * u; }
inline float easeOut(float t) { t = clamp01(t); const float u = 1.0f - t; return 1.0f - u * u * u; }
inline D2D1_RECT_F rf(float l, float t, float r, float b) { return D2D1::RectF(l, t, r, b); }
inline D2D1_COLOR_F col(float r, float g, float b, float a) { return D2D1::ColorF(r, g, b, a); }
inline D2D1_COLOR_F withA(D2D1_COLOR_F c, float a) { c.a *= a; return c; }
inline D2D1_COLOR_F mix(D2D1_COLOR_F a, D2D1_COLOR_F b, float t) { return col(lerpf(a.r, b.r, t), lerpf(a.g, b.g, t), lerpf(a.b, b.b, t), lerpf(a.a, b.a, t)); }
inline D2D1_ROUNDED_RECT rr(float l, float t, float r, float b, float rad) { return D2D1::RoundedRect(rf(l, t, r, b), rad, rad); }
inline D2D1_POINT_2F pt(float x, float y) { return D2D1::Point2F(x, y); }

// iMessage's blue, the system's red / yellow / green
const D2D1_COLOR_F BLUE_TOP = D2D1::ColorF(0.165f, 0.573f, 1.0f, 1.0f);
const D2D1_COLOR_F BLUE_BOT = D2D1::ColorF(0.039f, 0.486f, 1.0f, 1.0f);
const D2D1_COLOR_F BLUE     = D2D1::ColorF(0.039f, 0.518f, 1.0f, 1.0f);
const D2D1_COLOR_F LIGHT_RED = D2D1::ColorF(1.0f, 0.373f, 0.341f, 1.0f);       // #FF5F57
const D2D1_COLOR_F LIGHT_YEL = D2D1::ColorF(1.0f, 0.737f, 0.180f, 1.0f);       // #FEBC2E
const D2D1_COLOR_F LIGHT_GRN = D2D1::ColorF(0.157f, 0.784f, 0.251f, 1.0f);     // #28C840
constexpr float LIGHT_R = 6.5f;

// squircle outline -> Direct2D (same adapter the notch renderer uses)
struct D2DSink {
    ID2D1GeometrySink* sink;
    void begin(float x, float y) { sink->BeginFigure(D2D1::Point2F(x, y), D2D1_FIGURE_BEGIN_FILLED); }
    void line(float x, float y) { sink->AddLine(D2D1::Point2F(x, y)); }
    void bezier(float x1, float y1, float x2, float y2, float x3, float y3) {
        sink->AddBezier(D2D1::BezierSegment(D2D1::Point2F(x1, y1), D2D1::Point2F(x2, y2), D2D1::Point2F(x3, y3)));
    }
    void arc(float x, float y, float r) {
        sink->AddArc(D2D1::ArcSegment(D2D1::Point2F(x, y), D2D1::SizeF(r, r), 0.0f, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
    }
    void close() { sink->EndFigure(D2D1_FIGURE_END_CLOSED); }
};

pull::Box lightsBox(const pull::Box& P) { return { P.l + 12.0f, P.t + 12.0f, P.l + 84.0f, P.t + 40.0f }; }
D2D1_POINT_2F lightC(const pull::Box& P, int i) { return pt(P.l + 24.0f + 20.0f * (float)i, P.t + 26.0f); }
pull::Box themeBox(const pull::Box& P) { return { P.r - 44.0f, P.t + 12.0f, P.r - 16.0f, P.t + 40.0f }; }
pull::Box headerBox(const pull::Box& P) { return { P.l, P.t, P.r, P.t + HDR_H }; }
pull::Box inputBox(const pull::Box& P) { return { P.l + 16.0f, P.b - 16.0f - 38.0f, P.r - 16.0f, P.b - 16.0f }; }
pull::Box sendBox(const pull::Box& I) { const float cy = (I.t + I.b) / 2; return { I.r - 33.0f, cy - 13.0f, I.r - 7.0f, cy + 13.0f }; }
pull::Box transcriptBox(const pull::Box& P) { const pull::Box I = inputBox(P); return { P.l + 14.0f, P.t + HDR_H + 4.0f, P.r - 14.0f, I.t - 10.0f }; }

const wchar_t* const CHIPS[3] = { L"Remind me to stretch in 30 minutes", L"What's 15% of 80?", L"Set the volume to 40" };
pull::Box chipBox(const pull::Box& P, int i) {
    const float w = std::min(300.0f, (P.r - P.l) - 60.0f), cx = (P.l + P.r) / 2, y0 = (P.t + P.b) / 2 + 38.0f + 42.0f * (float)i;
    return { cx - w / 2, y0, cx + w / 2, y0 + 34.0f };
}

bool systemIsDark() {
    DWORD v = 0, sz = sizeof(v);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &v, &sz) == ERROR_SUCCESS) return v == 0;
    return true;
}
}

// ======================================================================================================================
//  surfaces
// ======================================================================================================================
bool Terminal::Surf::init(ID2D1Factory* f, int w_, int h_) {
    w = w_; h = h_;
    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        0, 0, D2D1_RENDER_TARGET_USAGE_NONE, D2D1_FEATURE_LEVEL_DEFAULT);
    if (FAILED(f->CreateDCRenderTarget(&props, rt.GetAddressOf()))) return false;
    rt->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0, 1), br.GetAddressOf());
    rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);        // ClearType needs an opaque background
    HDC sdc = GetDC(nullptr);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w; bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    bm = CreateDIBSection(sdc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    dc = CreateCompatibleDC(sdc);
    ReleaseDC(nullptr, sdc);
    if (!bm || !dc) return false;
    old = SelectObject(dc, bm);
    return true;
}
void Terminal::Surf::release() {
    shapeLayer.Reset(); orbLayer.Reset(); br.Reset(); rt.Reset();
    if (dc) { if (old) SelectObject(dc, old); DeleteDC(dc); dc = nullptr; }
    if (bm) { DeleteObject(bm); bm = nullptr; }
    old = nullptr; bits = nullptr;
}

LRESULT CALLBACK Terminal::WndProcStatic(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    Terminal* self;
    if (msg == WM_NCCREATE) {
        self = reinterpret_cast<Terminal*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)self);
    } else {
        self = reinterpret_cast<Terminal*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self) return self->wndProc(hwnd, msg, wp, lp);
    return DefWindowProcW(hwnd, msg, wp, lp);
}

float Terminal::pw() const { return large_ ? PW_L : PW_N; }
float Terminal::ph() const { return large_ ? PH_L : PH_N; }
int Terminal::winW() const { return (int)pw() + 2 * MARGIN; }
int Terminal::winH() const { return (int)ph() + 2 * MARGIN; }
POINT Terminal::notchPoint() const { return { GetSystemMetrics(SM_CXSCREEN) / 2, (int)NOTCH_Y }; }

bool Terminal::initD2D() {
    if (d2dOk_) return true;
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d_.GetAddressOf()))) return false;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(dw_.GetAddressOf())))) return false;
    if (!main_.init(d2d_.Get(), MAX_WIN_W, MAX_WIN_H)) return false;

    // Segoe UI Variable (Windows 11) is the closest thing to SF; older systems get Segoe UI
    ComPtr<IDWriteFontCollection> fc;
    dw_->GetSystemFontCollection(fc.GetAddressOf(), FALSE);
    auto has = [&](const wchar_t* fam) { UINT32 i = 0; BOOL ex = FALSE; return fc && SUCCEEDED(fc->FindFamilyName(fam, &i, &ex)) && ex; };
    const wchar_t* text = has(L"Segoe UI Variable Text") ? L"Segoe UI Variable Text" : L"Segoe UI";
    const wchar_t* disp = has(L"Segoe UI Variable Display") ? L"Segoe UI Variable Display" : L"Segoe UI";
    auto mk = [&](const wchar_t* fam, DWRITE_FONT_WEIGHT w, float sz, DWRITE_TEXT_ALIGNMENT al, DWRITE_PARAGRAPH_ALIGNMENT pa, DWRITE_WORD_WRAPPING wrap, ComPtr<IDWriteTextFormat>& out) {
        dw_->CreateTextFormat(fam, nullptr, w, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, sz, L"en-us", out.GetAddressOf());
        if (out) { out->SetTextAlignment(al); out->SetParagraphAlignment(pa); out->SetWordWrapping(wrap); }
    };
    using A = DWRITE_TEXT_ALIGNMENT; using P = DWRITE_PARAGRAPH_ALIGNMENT; using W = DWRITE_WORD_WRAPPING;
    mk(text, DWRITE_FONT_WEIGHT_SEMI_BOLD, 11.5f, A(DWRITE_TEXT_ALIGNMENT_CENTER),  P(DWRITE_PARAGRAPH_ALIGNMENT_NEAR),   W(DWRITE_WORD_WRAPPING_NO_WRAP), fName_);
    mk(text, DWRITE_FONT_WEIGHT_NORMAL,    14.5f, A(DWRITE_TEXT_ALIGNMENT_LEADING), P(DWRITE_PARAGRAPH_ALIGNMENT_NEAR),   W(DWRITE_WORD_WRAPPING_WRAP),    fBody_);
    mk(text, DWRITE_FONT_WEIGHT_NORMAL,    14.5f, A(DWRITE_TEXT_ALIGNMENT_LEADING), P(DWRITE_PARAGRAPH_ALIGNMENT_CENTER), W(DWRITE_WORD_WRAPPING_NO_WRAP), fInput_);
    mk(text, DWRITE_FONT_WEIGHT_NORMAL,    10.5f, A(DWRITE_TEXT_ALIGNMENT_TRAILING),P(DWRITE_PARAGRAPH_ALIGNMENT_NEAR),   W(DWRITE_WORD_WRAPPING_NO_WRAP), fSmall_);
    mk(text, DWRITE_FONT_WEIGHT_SEMI_BOLD, 11.0f, A(DWRITE_TEXT_ALIGNMENT_CENTER),  P(DWRITE_PARAGRAPH_ALIGNMENT_NEAR),   W(DWRITE_WORD_WRAPPING_NO_WRAP), fStamp_);
    mk(disp, DWRITE_FONT_WEIGHT_SEMI_BOLD, 20.0f, A(DWRITE_TEXT_ALIGNMENT_CENTER),  P(DWRITE_PARAGRAPH_ALIGNMENT_NEAR),   W(DWRITE_WORD_WRAPPING_NO_WRAP), fTitle_);
    mk(text, DWRITE_FONT_WEIGHT_NORMAL,    13.0f, A(DWRITE_TEXT_ALIGNMENT_CENTER),  P(DWRITE_PARAGRAPH_ALIGNMENT_CENTER), W(DWRITE_WORD_WRAPPING_NO_WRAP), fChip_);

    sq_.tune(0.20f, 0.88f); sq_.snap(0.0f);
    fly_.tune(0.26f, 0.86f); fly_.snap(0.0f);
    sendT_.tune(0.16f, 0.75f); sendT_.snap(0.0f);
    if (!prefsLoaded_) {
        prefsLoaded_ = true;
        const std::wstring ini = notchsettings::iniPath();
        themeMode_ = std::clamp((int)GetPrivateProfileIntW(L"terminal", L"theme", 0, ini.c_str()), 0, 2);
        large_ = GetPrivateProfileIntW(L"terminal", L"large", 0, ini.c_str()) != 0;
    }
    refreshTheme(true);
    d2dOk_ = true;
    return true;
}

bool Terminal::ensureWindows() {
    if (hwnd_) return true;
    HINSTANCE inst = GetModuleHandleW(nullptr);
    if (!classReg_) {
        WNDCLASSEXW wc{ sizeof(wc) };
        wc.lpfnWndProc = WndProcStatic; wc.hInstance = inst; wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = CLS; RegisterClassExW(&wc);
        classReg_ = true;
    }
    // an ordinary (activatable) tool window: it has to take the keyboard
    hwnd_ = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW, CLS, L"Notch Assistant", WS_POPUP, 0, 0, MAX_WIN_W, MAX_WIN_H, nullptr, nullptr, inst, this);
    if (!hwnd_) return false;
    return initD2D();
}

void Terminal::shutdown() {
    if (hwnd_) { DestroyWindow(hwnd_); hwnd_ = nullptr; }
    state_ = State::Hidden;
    fName_.Reset(); fBody_.Reset(); fInput_.Reset(); fSmall_.Reset(); fStamp_.Reset(); fTitle_.Reset(); fChip_.Reset();
    main_.release();
    dw_.Reset(); d2d_.Reset();
    d2dOk_ = false;
}

float Terminal::textWidth(IDWriteTextFormat* fmt, const std::wstring& s) const {
    if (!dw_ || !fmt || s.empty()) return 0.0f;
    ComPtr<IDWriteTextLayout> lay;
    if (FAILED(dw_->CreateTextLayout(s.c_str(), (UINT32)s.size(), fmt, 4000.0f, 100.0f, lay.GetAddressOf())) || !lay) return (float)s.size() * 7.5f;
    DWRITE_TEXT_METRICS tm{};
    lay->GetMetrics(&tm);
    return tm.widthIncludingTrailingWhitespace;
}

// ======================================================================================================================
//  theme
// ======================================================================================================================
void Terminal::refreshTheme(bool force) {
    const bool d = systemIsDark();
    if (d != sysDark_ || force) { sysDark_ = d; dirty_ = true; }
}

Terminal::Pal Terminal::palette() const {
    const bool dark = themeMode_ == 2 || (themeMode_ == 0 && sysDark_);
    Pal p{};
    p.dark = dark;
    if (dark) {
        p.win = col(0.043f, 0.043f, 0.051f, 1.0f);   p.line = col(1, 1, 1, 0.09f);
        p.text = col(1, 1, 1, 0.96f);               p.sec = col(1, 1, 1, 0.48f);
        p.other = col(0.149f, 0.149f, 0.169f, 1.0f); p.field = col(1, 1, 1, 0.06f);
        p.fieldLine = col(1, 1, 1, 0.16f);          p.chip = col(1, 1, 1, 0.09f);
    } else {
        p.win = col(1, 1, 1, 1);                     p.line = col(0, 0, 0, 0.10f);
        p.text = col(0, 0, 0, 0.92f);               p.sec = col(0, 0, 0, 0.45f);
        p.other = col(0.914f, 0.914f, 0.922f, 1.0f); p.field = col(0, 0, 0, 0.025f);
        p.fieldLine = col(0, 0, 0, 0.16f);          p.chip = col(0, 0, 0, 0.055f);
    }
    return p;
}

void Terminal::cycleTheme() {
    themeMode_ = (themeMode_ + 1) % 3;
    WritePrivateProfileStringW(L"terminal", L"theme", std::to_wstring(themeMode_).c_str(), notchsettings::iniPath().c_str());
    dirty_ = true;
}

void Terminal::toggleSize() {
    const float ow = pw(), oh = ph();
    large_ = !large_;
    WritePrivateProfileStringW(L"terminal", L"large", large_ ? L"1" : L"0", notchsettings::iniPath().c_str());
    basePos_.x -= (int)((pw() - ow) / 2); basePos_.y -= (int)((ph() - oh) / 2);
    MONITORINFO mi{ sizeof(mi) };
    GetMonitorInfoW(MonitorFromPoint({ basePos_.x + winW() / 2, basePos_.y + winH() / 2 }, MONITOR_DEFAULTTONEAREST), &mi);
    basePos_.x = std::clamp((int)basePos_.x, (int)mi.rcWork.left - MARGIN, std::max((int)mi.rcWork.left - MARGIN, (int)mi.rcWork.right - winW() + MARGIN));
    basePos_.y = std::clamp((int)basePos_.y, (int)mi.rcWork.top - MARGIN, std::max((int)mi.rcWork.top - MARGIN, (int)mi.rcWork.bottom - winH() + MARGIN));
    scroll_ = 0; dirty_ = true;
}

// ======================================================================================================================
//  open / close / dock
// ======================================================================================================================
void Terminal::focusMain() {
    if (!hwnd_) return;
    const HWND fg = GetForegroundWindow();
    const DWORD fgThread = fg ? GetWindowThreadProcessId(fg, nullptr) : 0, me = GetCurrentThreadId();
    bool att = false;
    if (fgThread && fgThread != me) att = AttachThreadInput(me, fgThread, TRUE) != FALSE;
    SetForegroundWindow(hwnd_);
    SetFocus(hwnd_);
    if (att) AttachThreadInput(me, fgThread, FALSE);
}

void Terminal::open(int cx, int cy) {
    if (!ensureWindows()) return;
    if (state_ == State::Docked) { openFromDot(); return; }
    if (state_ == State::Open || state_ == State::Docking) {
        state_ = State::Open; sq_.target = 0.0f; dirty_ = true;
        SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
        focusMain();
        return;
    }
    POINT c{ cx, cy };
    MONITORINFO mi{ sizeof(mi) };
    GetMonitorInfoW(MonitorFromPoint(c, MONITOR_DEFAULTTONEAREST), &mi);
    const RECT wa = mi.rcWork;
    const int PWi = (int)pw(), PHi = (int)ph();
    const int loX = wa.left + PWi / 2 + 10, hiX = wa.right - PWi / 2 - 10, loY = wa.top + PHi / 2 + 10, hiY = wa.bottom - PHi / 2 - 10;
    const int px = hiX >= loX ? std::clamp(cx, loX, hiX) : (wa.left + wa.right) / 2;
    const int py = hiY >= loY ? std::clamp(cy, loY, hiY) : (wa.top + wa.bottom) / 2;
    basePos_ = { px - MARGIN - PWi / 2, py - MARGIN - PHi / 2 };
    blobC_ = c; blobW_ = blobH_ = 34.0f; dockBlob_ = false;      // it grows out of the circle that was let go
    grab_ = pt(MARGIN + pw() / 2.0f, MARGIN + ph() / 2.0f);
    sq_.snap(1.0f); sq_.target = 0.0f; fly_.snap(1.0f); fly_.target = 0.0f;
    state_ = State::Open; dragging_ = false;
    dirty_ = true;
    renderMain();
    SetWindowPos(hwnd_, HWND_TOPMOST, pos_.x, pos_.y, 0, 0, SWP_NOSIZE | SWP_SHOWWINDOW);
    focusMain();
}

void Terminal::openFromDot() {
    if (!ensureWindows()) return;
    const POINT np = notchPoint();
    basePos_ = { np.x - winW() / 2, 46 - MARGIN };                // right under the notch
    blobC_ = np; blobW_ = CAP_W; blobH_ = CAP_H; dockBlob_ = true;
    grab_ = pt(MARGIN + pw() / 2.0f, (float)MARGIN);                // it drops out of the notch: top-centre first
    blobFade_ = 0.0f;
    sq_.snap(1.0f); sq_.target = 0.0f; fly_.snap(1.0f); fly_.target = 0.0f;
    state_ = State::Open; dragging_ = false;
    dirty_ = true;
    renderMain();
    SetWindowPos(hwnd_, HWND_TOPMOST, pos_.x, pos_.y, 0, 0, SWP_NOSIZE | SWP_SHOWWINDOW);
    focusMain();
}

void Terminal::close() {
    if (state_ == State::Hidden || state_ == State::Closing) return;
    if (GetCapture() == hwnd_) ReleaseCapture();
    dragging_ = false;
    if (state_ == State::Docked) { state_ = State::Hidden; blobFade_ = 0.0f; ShowWindow(hwnd_, SW_HIDE); return; }
    grab_ = pt(MARGIN + pw() / 2.0f, MARGIN + ph() / 2.0f);
    blobC_ = { basePos_.x + MARGIN + (int)(pw() / 2), basePos_.y + MARGIN + (int)(ph() / 2) }; blobW_ = blobH_ = 12.0f; dockBlob_ = false;
    fly_.snap(0.0f);
    state_ = State::Closing; sq_.target = 1.0f; dirty_ = true;
}

void Terminal::dock() {
    if (state_ != State::Open) return;
    if (GetCapture() == hwnd_) ReleaseCapture();
    dragging_ = false;
    blobC_ = notchPoint(); blobW_ = CAP_W; blobH_ = CAP_H; dockBlob_ = true;
    state_ = State::Docking; sq_.target = 1.0f; fly_.target = 1.0f; dirty_ = true;       // shrinks where it is held, then flies into the notch
}

bool Terminal::animating() const {
    if (state_ == State::Open) return dragging_ || !sq_.settled(0.004f) || !fly_.settled(0.004f) || pending_ || asyncWait_ || !sendT_.settled(0.01f) || (!msgs_.empty() && clock_ - msgs_.back().born < 0.45);
    return state_ == State::Docking || (state_ == State::Docked && blobFade_ > 0.0f) || state_ == State::Closing;
}

void Terminal::keepOnTop() {
    if ((state_ == State::Open || state_ == State::Docking) && hwnd_) SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

bool Terminal::onEscape() {
    if (state_ == State::Open && hwnd_ && GetForegroundWindow() == hwnd_) { close(); return true; }
    return false;
}

// Dragging: how far the window is from the notch decides how much it is pulled in and squeezed (0 = free, 1 = the capsule).
void Terminal::applyDragSqueeze() {
    const POINT np = notchPoint();
    const float tx = (float)(basePos_.x + MARGIN) + pw() / 2.0f, ty = (float)(basePos_.y + MARGIN);       // top-centre of the panel
    const float d = std::sqrt((tx - np.x) * (tx - np.x) + (ty - np.y) * (ty - np.y));
    const float k = clamp01((SQUEEZE_FAR - d) / (SQUEEZE_FAR - SQUEEZE_NEAR));
    blobC_ = np; blobW_ = CAP_W; blobH_ = CAP_H; dockBlob_ = true;
    fly_.snap(0.0f);                                  // the window stays in the hand: it only shrinks towards it
    sq_.target = smooth(k);
}

void Terminal::tick(double dt) {
    if (state_ == State::Hidden || !hwnd_) return;
    const float fdt = (float)dt;
    clock_ += dt;
    themePoll_ += dt;
    if (themePoll_ >= 1.0) { themePoll_ = 0; refreshTheme(false); }
    if (pending_ && clock_ >= pendingDue_) { pending_ = false; addMsg(false, pendingText_); pendingText_.clear(); }

    if (state_ == State::Open || state_ == State::Docking || state_ == State::Closing) {
        sq_.step(fdt); fly_.step(fdt);
        sendT_.target = input_.empty() ? 0.0f : 1.0f;
        sendT_.step(fdt);
        if (!sq_.settled(0.004f) || !fly_.settled(0.004f) || !sendT_.settled(0.01f) || pending_ || asyncWait_) dirty_ = true;
        if (state_ == State::Docking && sq_.pos > 0.985f && fly_.pos > 0.985f) {
            state_ = State::Docked;                    // from here on the assistant is the orb inside the notch (drawn by Renderer)
            blobFade_ = 1.0f;                          // the blob lingers a moment while the notch opens under it
            if (onDocked_) onDocked_();
            renderMain();
            return;
        }
        if (state_ == State::Closing && sq_.pos > 0.97f) {
            ShowWindow(hwnd_, SW_HIDE);
            state_ = State::Hidden;
            return;
        }
        caretT_ += dt;
        if (caretT_ >= 0.53) { caretT_ = 0; caret_ = !caret_; if (GetForegroundWindow() == hwnd_) dirty_ = true; }
        orbRedraw_ += dt;
        if (orbRedraw_ >= 1.0 / 30.0) { orbRedraw_ = 0; dirty_ = true; }          // the orb in the header is alive
        if (!msgs_.empty() && clock_ - msgs_.back().born < 0.45) dirty_ = true;     // a bubble is popping in
        if (dirty_) { dirty_ = false; renderMain(); }
    } else if (state_ == State::Docked && blobFade_ > 0.0f) {
        blobFade_ -= fdt / 0.28f;
        if (blobFade_ <= 0.0f) { blobFade_ = 0.0f; ShowWindow(hwnd_, SW_HIDE); }
        else renderMain();
    }
}

// ======================================================================================================================
//  chat
// ======================================================================================================================
void Terminal::addMsg(bool user, const std::wstring& text) {
    msgs_.push_back({ user, text, clock_, std::time(nullptr) });
    if ((int)msgs_.size() > MAX_MSGS) msgs_.erase(msgs_.begin(), msgs_.begin() + ((int)msgs_.size() - MAX_MSGS));
    scroll_ = 0; dirty_ = true;
}

void Terminal::send() { sendText(input_); }

void Terminal::reply(const std::wstring& text, bool done) {
    if (!text.empty()) {
        if (liveIdx_ < 0 || liveIdx_ >= (int)msgs_.size() || msgs_[liveIdx_].user) { addMsg(false, text); liveIdx_ = (int)msgs_.size() - 1; }
        else { const bool atEnd = scroll_ < 8.0f; msgs_[liveIdx_].text = text; if (atEnd) scroll_ = 0; }
    } else if (done && liveIdx_ < 0) addMsg(false, L"Done.");
    if (done) { asyncWait_ = false; liveIdx_ = -1; }
    dirty_ = true;
}

void Terminal::sendText(const std::wstring& raw) {
    if (asyncWait_) return;                          // Claude is still answering: keep what was typed, send it when the answer is in
    size_t a = raw.find_first_not_of(L" \t"), b = raw.find_last_not_of(L" \t");
    const std::wstring text = (a == std::wstring::npos) ? L"" : raw.substr(a, b - a + 1);
    input_.clear(); histPos_ = -1; dirty_ = true;
    if (text.empty()) return;
    history_.push_back(text);
    if (history_.size() > 50) history_.erase(history_.begin());
    std::wstring l = text;
    std::transform(l.begin(), l.end(), l.begin(), [](wchar_t ch) { return (wchar_t)towlower(ch); });
    if (l == L"clear" || l == L"clear chat" || l == L"cls") { msgs_.clear(); pending_ = false; scroll_ = 0; if (onClear_) onClear_(); return; }
    if (pending_) { pending_ = false; addMsg(false, pendingText_); }       // a second question while the first answer is "typing"
    addMsg(true, text);
    renderMain();                                    // show the message before the (possibly slow) work
    if (async_) {
        asyncWait_ = true; liveIdx_ = -1;            // set first: the handler may answer at once (reply(..., true) clears it again)
        bool taken = false;
        try { taken = async_(text); } catch (...) { taken = false; }
        if (taken) { dirty_ = true; return; }
        asyncWait_ = false;
    }
    std::wstring reply;
    try { reply = handler_ ? handler_(text) : L"The assistant isn't connected."; } catch (...) { reply = L"Something went wrong."; }
    if (reply.empty()) reply = L"Done.";
    pending_ = true; pendingText_ = reply;           // the answer arrives like a person typing it
    pendingDue_ = clock_ + 0.40 + std::min(0.7, (double)reply.size() * 0.008);
    dirty_ = true;
}

void Terminal::paste() {
    if (!OpenClipboard(hwnd_)) return;
    if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
        if (const wchar_t* p = static_cast<const wchar_t*>(GlobalLock(h))) {
            for (; *p; ++p) { if (*p == L'\r' || *p == L'\n') break; if (*p >= 32) input_.push_back(*p); }
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
    dirty_ = true;
}

// ======================================================================================================================
//  input
// ======================================================================================================================
LRESULT Terminal::wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_ERASEBKGND: return 1;
        case WM_LBUTTONDOWN: {
            if (state_ != State::Open || sq_.pos > 0.06f) return 0;
            const float x = (float)GET_X_LPARAM(lp), y = (float)GET_Y_LPARAM(lp);
            const pull::Box P{ (float)MARGIN, (float)MARGIN, (float)MARGIN + pw(), (float)MARGIN + ph() };
            for (int i = 0; i < 3; ++i) {
                const D2D1_POINT_2F c = lightC(P, i);
                if ((x - c.x) * (x - c.x) + (y - c.y) * (y - c.y) <= 10.0f * 10.0f) {
                    if (i == 0) close(); else if (i == 1) { grab_ = c; dock(); } else toggleSize();
                    return 0;
                }
            }
            if (themeBox(P).contains(x, y)) { cycleTheme(); return 0; }
            if (!input_.empty() && sendBox(inputBox(P)).contains(x, y)) { send(); return 0; }
            if (msgs_.empty() && !pending_)
                for (int i = 0; i < 3; ++i) if (chipBox(P, i).contains(x, y)) { sendText(CHIPS[i]); return 0; }
            if (headerBox(P).contains(x, y)) {
                POINT cp; GetCursorPos(&cp);
                dragOff_ = { cp.x - basePos_.x, cp.y - basePos_.y };
                grab_ = pt(x, y);
                dragging_ = true;
                SetCapture(hwnd);
            }
            return 0;
        }
        case WM_MOUSEMOVE: {
            if (state_ != State::Open) return 0;
            if (dragging_) {
                POINT cp; GetCursorPos(&cp);
                basePos_ = { cp.x - dragOff_.x, cp.y - dragOff_.y };
                applyDragSqueeze();
                dirty_ = true;
                return 0;
            }
            const float x = (float)GET_X_LPARAM(lp), y = (float)GET_Y_LPARAM(lp);
            const pull::Box P{ (float)MARGIN, (float)MARGIN, (float)MARGIN + pw(), (float)MARGIN + ph() };
            const bool l = lightsBox(P).contains(x, y), t = themeBox(P).contains(x, y), s = !input_.empty() && sendBox(inputBox(P)).contains(x, y);
            int ch = -1;
            if (msgs_.empty() && !pending_) for (int i = 0; i < 3; ++i) if (chipBox(P, i).contains(x, y)) ch = i;
            if (l != lightsHot_ || t != themeHot_ || s != sendHot_ || ch != chipHot_) { lightsHot_ = l; themeHot_ = t; sendHot_ = s; chipHot_ = ch; dirty_ = true; }
            TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd, 0 };
            TrackMouseEvent(&tme);
            return 0;
        }
        case WM_MOUSELEAVE:
            lightsHot_ = themeHot_ = sendHot_ = false; chipHot_ = -1; dirty_ = true;
            return 0;
        case WM_LBUTTONUP:
        case WM_CAPTURECHANGED: {
            if (dragging_) {
                dragging_ = false;
                if (GetCapture() == hwnd) ReleaseCapture();
                if (msg == WM_LBUTTONUP && sq_.target > 0.55f) dock();       // let go while it is squeezed: it stays in the notch
                else sq_.target = 0.0f;                                      // otherwise it simply opens up where it is
                dirty_ = true;
            }
            return 0;
        }
        case WM_MOUSEWHEEL: {
            scroll_ = std::clamp(scroll_ + (float)GET_WHEEL_DELTA_WPARAM(wp) / 120.0f * 48.0f, 0.0f, std::max(0.0f, contentH_ - viewH_));
            dirty_ = true;
            return 0;
        }
        case WM_SETFOCUS: case WM_KILLFOCUS: caret_ = true; dirty_ = true; return 0;
        case WM_CHAR: {
            const wchar_t ch = (wchar_t)wp;
            if (state_ != State::Open) return 0;
            if (ch == 13) send();
            else if (ch == 8) { if (!input_.empty()) input_.pop_back(); dirty_ = true; }
            else if (ch == 22) paste();                                  // Ctrl+V
            else if (ch >= 32 && ch != 127) { if (input_.size() < 400) input_.push_back(ch); dirty_ = true; }
            caret_ = true; caretT_ = 0;
            return 0;
        }
        case WM_KEYDOWN: {
            if (wp == VK_UP && !history_.empty()) {
                histPos_ = histPos_ < 0 ? (int)history_.size() - 1 : std::max(0, histPos_ - 1);
                input_ = history_[histPos_]; dirty_ = true;
            } else if (wp == VK_DOWN && histPos_ >= 0) {
                histPos_++;
                if (histPos_ >= (int)history_.size()) { histPos_ = -1; input_.clear(); } else input_ = history_[histPos_];
                dirty_ = true;
            } else if (wp == VK_PRIOR || wp == VK_NEXT) {
                scroll_ = std::clamp(scroll_ + (wp == VK_PRIOR ? 160.0f : -160.0f), 0.0f, std::max(0.0f, contentH_ - viewH_));
                dirty_ = true;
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
void Terminal::presentMain() {
    SIZE sz{ winW(), winH() };
    POINT src{ 0, 0 };
    BLENDFUNCTION blend{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    UpdateLayeredWindow(hwnd_, nullptr, &pos_, &sz, main_.dc, &src, 0, &blend, ULW_ALPHA);
}
ComPtr<ID2D1PathGeometry> Terminal::squircleGeo(float l, float t, float r, float b, float radius) {
    ComPtr<ID2D1PathGeometry> geo;
    if (!d2d_ || FAILED(d2d_->CreatePathGeometry(geo.GetAddressOf()))) return nullptr;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(geo->Open(sink.GetAddressOf()))) return nullptr;
    D2DSink ds{ sink.Get() };
    squircle::trace(ds, l, t, r, b, radius, SQUIRCLE_SMOOTHING);
    sink->Close();
    return geo;
}

// A message bubble; the last of a run gets the little tail of iMessage (a curl into the corner on its own side).
ComPtr<ID2D1PathGeometry> Terminal::bubbleGeo(float x, float y, float w, float h, bool mine, bool tail) {
    ComPtr<ID2D1PathGeometry> geo;
    if (!d2d_ || FAILED(d2d_->CreatePathGeometry(geo.GetAddressOf()))) return nullptr;
    ComPtr<ID2D1GeometrySink> sk;
    if (FAILED(geo->Open(sk.GetAddressOf()))) return nullptr;
    const float R = std::min(18.0f, h / 2.0f), l = x, r = x + w, t = y, b = y + h;
    auto P = [](float a, float c) { return D2D1::Point2F(a, c); };
    auto arc = [&](float ex, float ey) { sk->AddArc(D2D1::ArcSegment(P(ex, ey), D2D1::SizeF(R, R), 0.0f, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL)); };
    auto bez = [&](float a1, float b1, float a2, float b2, float a3, float b3) { sk->AddBezier(D2D1::BezierSegment(P(a1, b1), P(a2, b2), P(a3, b3))); };
    sk->BeginFigure(P(l + R, t), D2D1_FIGURE_BEGIN_FILLED);
    sk->AddLine(P(r - R, t)); arc(r, t + R);
    if (mine) {
        if (tail) {
            sk->AddLine(P(r, b - 16)); bez(r, b - 7, r + 1.5f, b - 2.2f, r + 6.5f, b - 0.6f);
            bez(r + 1.5f, b + 0.6f, r - 5.0f, b + 0.4f, r - 11.0f, b - 1.2f);
            sk->AddLine(P(r - 11.0f, b));
        } else { sk->AddLine(P(r, b - R)); arc(r - R, b); }
        sk->AddLine(P(l + R, b)); arc(l, b - R);
        sk->AddLine(P(l, t + R)); arc(l + R, t);
    } else {
        sk->AddLine(P(r, b - R)); arc(r - R, b);
        if (tail) {
            sk->AddLine(P(l + 11.0f, b)); sk->AddLine(P(l + 11.0f, b - 1.2f));
            bez(l + 5.0f, b + 0.4f, l - 1.5f, b + 0.6f, l - 6.5f, b - 0.6f);
            bez(l - 1.5f, b - 2.2f, l, b - 7, l, b - 16);
        } else { sk->AddLine(P(l + R, b)); arc(l, b - R); }
        sk->AddLine(P(l, t + R)); arc(l + R, t);
    }
    sk->EndFigure(D2D1_FIGURE_END_CLOSED);
    sk->Close();
    return geo;
}

void Terminal::drawOrb(ID2D1RenderTarget* rt, Surf& s, float cx, float cy, float r, double time, float alpha) {
    assistant_orb::draw(d2d_.Get(), rt, s.br.Get(), s.orbLayer, cx, cy, r, time, alpha);      // the same orb the notch draws (AssistantOrb.h)
}

void Terminal::renderMain() {
    if (!hwnd_ || !main_.rt || !d2dOk_ || state_ == State::Hidden || (state_ == State::Docked && blobFade_ <= 0.0f)) return;
    ID2D1DCRenderTarget* rt = main_.rt.Get();
    ID2D1SolidColorBrush* br = main_.br.Get();
    const Pal pal = palette();
    const float e = clamp01(sq_.pos);                 // 0 = the window, 1 = the blob it grows out of / squeezes into
    const bool closing = state_ == State::Closing;

    // where the window is: it glides towards the blob as it squeezes
    // The shape shrinks towards the point it is held by (grab_), so it never slides out of the hand; only after let-go (fly_) does it
    // travel to the blob (the notch). Shape centre in window coordinates: (cxS, cyS), screen position follows from it.
    const float fl = clamp01(fly_.pos);
    const float cxS = lerpf(MARGIN + pw() / 2.0f, grab_.x, e), cyS = lerpf(MARGIN + ph() / 2.0f, grab_.y, e);
    {
        const float sx = lerpf((float)basePos_.x + cxS, (float)blobC_.x, fl), sy = lerpf((float)basePos_.y + cyS, (float)blobC_.y, fl);
        pos_ = { (int)std::lround(sx - cxS), (int)std::lround(sy - cyS) };
    }

    RECT rc{ 0, 0, winW(), winH() };
    rt->BindDC(main_.dc, &rc);
    rt->BeginDraw();
    rt->Clear(col(0, 0, 0, 0));

    const float sw = lerpf(pw(), blobW_, e), sh = lerpf(ph(), blobH_, e);
    const float ext = dockBlob_ ? CAP_EXT * e : 0.0f;
    const float L = cxS - sw / 2, R_ = cxS + sw / 2, T = cyS - sh / 2 - ext, B = cyS + sh / 2;
    const float rad = lerpf(RADIUS, std::min(sw, sh) / 2.0f, clamp01(e * 1.25f));
    const float fade = closing ? 1.0f - clamp01((e - 0.35f) / 0.65f) : (state_ == State::Docked ? clamp01(blobFade_) : 1.0f);        // closing: it shrinks and melts away

    if (fade < 0.01f) { rt->EndDraw(); presentMain(); return; }

    for (int k = 4; k >= 1; --k) {                                                   // soft shadow
        br->SetColor(col(0, 0, 0.02f, (pal.dark ? 0.10f : 0.055f) * (1.0f - e) * fade));
        rt->FillRoundedRectangle(rr(L - k * 3.0f, T - k * 1.5f + 9.0f, R_ + k * 3.0f, B + k * 3.0f + 9.0f, rad + k * 3.0f), br);
    }
    const D2D1_COLOR_F body = withA(mix(pal.win, col(0, 0, 0, 1), clamp01(e * 1.6f)), fade);
    ComPtr<ID2D1PathGeometry> shape = squircleGeo(L, T, R_, B, rad);
    if (shape) { br->SetColor(body); rt->FillGeometry(shape.Get(), br); } else { br->SetColor(body); rt->FillRoundedRectangle(rr(L, T, R_, B, rad), br); }
    br->SetColor(withA(pal.dark ? col(1, 1, 1, 0.13f) : col(0, 0, 0, 0.12f), (1.0f - e) * fade));      // hairline edge
    rt->DrawRoundedRectangle(rr(L + 0.5f, T + 0.5f, R_ - 0.5f, B - 0.5f, rad), br, 1.0f);

    // everything inside the window is clipped to the shape while it is squeezed, scaled down, and fades out first
    const float ca = clamp01(1.0f - e * 2.4f) * fade;
    bool clipped = false;
    if (e > 0.003f && shape) {
        if (!main_.shapeLayer) rt->CreateLayer(nullptr, main_.shapeLayer.GetAddressOf());
        if (main_.shapeLayer) {
            rt->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), shape.Get(), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::IdentityMatrix(), 1.0f), main_.shapeLayer.Get());
            clipped = true;
        }
    }
    if (dockBlob_ && e > 0.45f) drawOrb(rt, main_, cxS, cyS, ORB_R, clock_, clamp01((e - 0.45f) / 0.45f) * fade);
    rt->SetTransform(D2D1::Matrix3x2F::Scale(1.0f - 0.45f * e, 1.0f - 0.45f * e, pt(cxS, cyS)));

    if (ca > 0.01f) {
        const pull::Box P{ (float)MARGIN, (float)MARGIN, (float)MARGIN + pw(), (float)MARGIN + ph() };
        auto text = [&](const std::wstring& s, IDWriteTextFormat* fmt, D2D1_RECT_F r, D2D1_COLOR_F c) {
            if (!fmt || s.empty() || c.a * ca < 0.01f) return;
            br->SetColor(withA(c, ca));
            rt->DrawText(s.c_str(), (UINT32)s.size(), fmt, r, br, TXT_OPT);
        };
        const bool focused = hwnd_ && GetForegroundWindow() == hwnd_;

        // ---- header: traffic lights (left), the assistant like a contact (centre), theme (right) --------------------------
        br->SetColor(withA(pal.line, ca));
        rt->FillRectangle(rf(P.l, P.t + HDR_H, P.r, P.t + HDR_H + 1.0f), br);
        for (int i = 0; i < 3; ++i) {
            const D2D1_POINT_2F c = lightC(P, i);
            const D2D1_COLOR_F full = i == 0 ? LIGHT_RED : i == 1 ? LIGHT_YEL : LIGHT_GRN;
            const bool on = focused || lightsHot_;
            const D2D1_COLOR_F idle = pal.dark ? col(1, 1, 1, 0.18f) : col(0, 0, 0, 0.14f);          // an inactive window's lights are grey
            br->SetColor(withA(mix(col(full.r * 0.78f, full.g * 0.78f, full.b * 0.78f, 1), idle, on ? 0.0f : 1.0f), ca));
            rt->FillEllipse(D2D1::Ellipse(c, LIGHT_R + 0.6f, LIGHT_R + 0.6f), br);
            br->SetColor(withA(on ? full : idle, ca));
            rt->FillEllipse(D2D1::Ellipse(c, LIGHT_R, LIGHT_R), br);
            if (lightsHot_) {                                                                       // glyphs appear while the pointer is on the lights
                br->SetColor(withA(col(0.15f, 0.05f, 0.03f, 0.72f), ca));
                if (i == 0) { rt->DrawLine(pt(c.x - 2.5f, c.y - 2.5f), pt(c.x + 2.5f, c.y + 2.5f), br, 1.4f); rt->DrawLine(pt(c.x - 2.5f, c.y + 2.5f), pt(c.x + 2.5f, c.y - 2.5f), br, 1.4f); }
                else if (i == 1) rt->DrawLine(pt(c.x - 3.0f, c.y), pt(c.x + 3.0f, c.y), br, 1.4f);
                else { rt->DrawLine(pt(c.x - 3.0f, c.y), pt(c.x + 3.0f, c.y), br, 1.4f); rt->DrawLine(pt(c.x, c.y - 3.0f), pt(c.x, c.y + 3.0f), br, 1.4f); }
            }
        }
        const float mid = (P.l + P.r) / 2;
        drawOrb(rt, main_, mid, P.t + 24.0f, 14.0f, clock_, ca);
        text(L"Notch", fName_.Get(), rf(mid - 60, P.t + 43.0f, mid + 60, P.t + 60.0f), pal.text);
        {   // theme: a half-filled disc (auto), sun (light), moon (dark)
            const pull::Box tb = themeBox(P);
            const D2D1_POINT_2F c = pt((tb.l + tb.r) / 2, (tb.t + tb.b) / 2);
            br->SetColor(withA(pal.chip, (themeHot_ ? 1.6f : 1.0f) * ca));
            rt->FillEllipse(D2D1::Ellipse(c, 13.0f, 13.0f), br);
            br->SetColor(withA(pal.sec, ca * 1.25f));
            if (themeMode_ == 0) {
                rt->DrawEllipse(D2D1::Ellipse(c, 5.2f, 5.2f), br, 1.4f);
                ComPtr<ID2D1PathGeometry> hg; ComPtr<ID2D1GeometrySink> hs;
                if (SUCCEEDED(d2d_->CreatePathGeometry(hg.GetAddressOf())) && SUCCEEDED(hg->Open(hs.GetAddressOf()))) {
                    hs->BeginFigure(pt(c.x, c.y - 5.2f), D2D1_FIGURE_BEGIN_FILLED);
                    hs->AddArc(D2D1::ArcSegment(pt(c.x, c.y + 5.2f), D2D1::SizeF(5.2f, 5.2f), 0.0f, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
                    hs->EndFigure(D2D1_FIGURE_END_CLOSED); hs->Close();
                    rt->FillGeometry(hg.Get(), br);
                }
            } else if (themeMode_ == 1) {
                rt->DrawEllipse(D2D1::Ellipse(c, 3.6f, 3.6f), br, 1.4f);
                for (int k = 0; k < 8; ++k) {
                    const float a = (float)k * 0.785398f, ca_ = std::cos(a), sa = std::sin(a);
                    rt->DrawLine(pt(c.x + ca_ * 6.0f, c.y + sa * 6.0f), pt(c.x + ca_ * 8.0f, c.y + sa * 8.0f), br, 1.3f);
                }
            } else {
                ComPtr<ID2D1PathGeometry> mg; ComPtr<ID2D1GeometrySink> ms;
                if (SUCCEEDED(d2d_->CreatePathGeometry(mg.GetAddressOf())) && SUCCEEDED(mg->Open(ms.GetAddressOf()))) {
                    ms->BeginFigure(pt(c.x + 1.5f, c.y - 6.0f), D2D1_FIGURE_BEGIN_FILLED);
                    ms->AddArc(D2D1::ArcSegment(pt(c.x + 1.5f, c.y + 6.0f), D2D1::SizeF(6.0f, 6.0f), 0.0f, D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE, D2D1_ARC_SIZE_LARGE));
                    ms->AddArc(D2D1::ArcSegment(pt(c.x + 1.5f, c.y - 6.0f), D2D1::SizeF(4.6f, 4.6f), 0.0f, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
                    ms->EndFigure(D2D1_FIGURE_END_CLOSED); ms->Close();
                    rt->FillGeometry(mg.Get(), br);
                }
            }
        }

        // ---- conversation ---------------------------------------------------------------------------------------------
        const pull::Box Tb = transcriptBox(P);
        viewH_ = Tb.b - Tb.t;
        struct Row { int kind; bool user, tail; ComPtr<IDWriteTextLayout> lay; float w, h, gap; double born; std::wstring text; };   // 0 stamp, 1 bubble, 2 status, 3 typing
        std::vector<Row> rows;
        rows.reserve(msgs_.size() + 6);
        const float maxW = (Tb.r - Tb.l) * 0.74f;
        auto stampText = [](time_t t) {
            std::tm tmv{}; localtime_s(&tmv, &t);
            std::time_t now = std::time(nullptr); std::tm nw{}; localtime_s(&nw, &now);
            wchar_t b[48];
            if (tmv.tm_year == nw.tm_year && tmv.tm_yday == nw.tm_yday) { wcsftime(b, 48, L"%H:%M", &tmv); return std::wstring(L"Today ") + b; }
            wcsftime(b, 48, L"%d %b, %H:%M", &tmv);
            return std::wstring(b);
        };
        int lastUser = -1;
        for (int i = 0; i < (int)msgs_.size(); ++i) if (msgs_[i].user) lastUser = i;
        for (int i = 0; i < (int)msgs_.size(); ++i) {
            const Msg& m = msgs_[i];
            const bool newStamp = i == 0 || (m.when - msgs_[i - 1].when) > 30 * 60;
            if (newStamp) rows.push_back({ 0, false, false, nullptr, 0, 18.0f, i == 0 ? 6.0f : 16.0f, 0, stampText(m.when) });
            Row r{}; r.kind = 1; r.user = m.user; r.born = m.born; r.text = m.text;
            r.tail = (i + 1 >= (int)msgs_.size()) || msgs_[i + 1].user != m.user || (msgs_[i + 1].when - m.when) > 30 * 60;
            dw_->CreateTextLayout(m.text.c_str(), (UINT32)m.text.size(), fBody_.Get(), maxW - 26.0f, 8000.0f, r.lay.GetAddressOf());
            DWRITE_TEXT_METRICS tm{};
            if (r.lay) r.lay->GetMetrics(&tm);
            r.w = std::max(34.0f, std::ceil(tm.width) + 27.0f); r.h = std::max(34.0f, std::ceil(tm.height) + 16.0f);
            const Row* prev = rows.empty() ? nullptr : &rows.back();
            r.gap = !prev ? 0.0f : prev->kind == 0 ? 6.0f : prev->kind == 2 ? 8.0f : (prev->user == m.user ? 2.0f : 10.0f);
            rows.push_back(std::move(r));
            if (i == lastUser) rows.push_back({ 2, true, false, nullptr, 0, 14.0f, 2.0f, 0, (i + 1 < (int)msgs_.size()) ? L"Read" : L"Delivered" });
        }
        if (pending_ || (asyncWait_ && liveIdx_ < 0)) {      // "typing...": also while Claude has not written anything yet
            Row r{}; r.kind = 3; r.user = false; r.tail = true; r.w = 58.0f; r.h = 34.0f; r.born = pending_ ? pendingDue_ : clock_;
            r.gap = rows.empty() ? 0.0f : rows.back().kind == 2 ? 8.0f : (rows.back().kind == 1 && !rows.back().user) ? 2.0f : 10.0f;
            rows.push_back(std::move(r));
        }
        float total = 0;
        for (const Row& r : rows) total += r.h + r.gap;
        contentH_ = total + 6.0f;
        scroll_ = std::clamp(scroll_, 0.0f, std::max(0.0f, contentH_ - viewH_));

        if (rows.empty()) {   // a new conversation: the orb big, a name, and three things to try
            const float cy = (P.t + P.b) / 2;
            drawOrb(rt, main_, mid, cy - 74.0f, 34.0f, clock_, ca);
            text(L"Notch", fTitle_.Get(), rf(mid - 120, cy - 28.0f, mid + 120, cy + 2.0f), pal.text);
            text(L"Ask me to do something.", fName_.Get(), rf(mid - 160, cy + 6.0f, mid + 160, cy + 24.0f), pal.sec);
            for (int i = 0; i < 3; ++i) {
                const pull::Box c = chipBox(P, i);
                br->SetColor(withA(pal.chip, (chipHot_ == i ? 1.7f : 1.0f) * ca));
                rt->FillRoundedRectangle(rr(c.l, c.t, c.r, c.b, 17.0f), br);
                text(CHIPS[i], fChip_.Get(), rf(c.l, c.t, c.r, c.b), pal.text);
            }
        } else {
            rt->PushAxisAlignedClip(rf(Tb.l - 12, Tb.t, Tb.r + 12, Tb.b), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
            // the user's blue is one gradient per bubble (lighter at the top)
            ComPtr<ID2D1GradientStopCollection> bsc; ComPtr<ID2D1LinearGradientBrush> blue;
            D2D1_GRADIENT_STOP gs[2] = { { 0.0f, BLUE_TOP }, { 1.0f, BLUE_BOT } };
            rt->CreateGradientStopCollection(gs, 2, bsc.GetAddressOf());
            if (bsc) rt->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(pt(0, 0), pt(0, 1)), bsc.Get(), blue.GetAddressOf());
            float yb = Tb.b + scroll_ - 4.0f;
            for (int i = (int)rows.size() - 1; i >= 0 && yb > Tb.t - 600.0f; --i) {
                const Row& r = rows[i];
                const float y0 = yb - r.h;
                yb = y0 - r.gap;
                if (y0 > Tb.b + 4.0f || y0 + r.h < Tb.t - 4.0f) continue;
                if (r.kind == 0) { text(r.text, fStamp_.Get(), rf(Tb.l, y0, Tb.r, y0 + r.h), pal.sec); continue; }
                if (r.kind == 2) { text(r.text, fSmall_.Get(), rf(Tb.l, y0, Tb.r - 8.0f, y0 + r.h), pal.sec); continue; }
                const float x0 = r.user ? Tb.r - 8.0f - r.w : Tb.l + 8.0f;
                const float age = r.kind == 3 ? 1.0f : (float)((clock_ - r.born) / 0.32);       // a new bubble pops in from its own corner
                const float pa = clamp01(age * 3.0f), ps = 0.82f + 0.18f * easeOutBack(age), pyo = (1.0f - easeOut(age)) * 12.0f;
                const D2D1_POINT_2F anchor = pt(r.user ? x0 + r.w : x0, y0 + r.h);
                rt->SetTransform(D2D1::Matrix3x2F::Translation(0, pyo) * D2D1::Matrix3x2F::Scale(ps, ps, pt(anchor.x, anchor.y + pyo)) * D2D1::Matrix3x2F::Scale(1.0f - 0.45f * e, 1.0f - 0.45f * e, pt(cxS, cyS)));
                ComPtr<ID2D1PathGeometry> bg = bubbleGeo(x0, y0, r.w, r.h, r.user, r.tail);
                if (r.user && blue) { blue->SetStartPoint(pt(0, y0)); blue->SetEndPoint(pt(0, y0 + r.h)); blue->SetOpacity(pa * ca); if (bg) rt->FillGeometry(bg.Get(), blue.Get()); }
                else { br->SetColor(withA(r.user ? BLUE : pal.other, pa * ca)); if (bg) rt->FillGeometry(bg.Get(), br); else rt->FillRoundedRectangle(rr(x0, y0, x0 + r.w, y0 + r.h, 17.0f), br); }
                if (r.kind == 3) {       // "typing...": three dots rising one after another
                    for (int k = 0; k < 3; ++k) {
                        const float ph_ = std::sin((float)clock_ * 7.0f - (float)k * 0.9f) * 0.5f + 0.5f;
                        br->SetColor(withA(pal.dark ? col(1, 1, 1, 0.30f + 0.45f * ph_) : col(0, 0, 0, 0.20f + 0.45f * ph_), ca));
                        rt->FillEllipse(D2D1::Ellipse(pt(x0 + 19.0f + 10.0f * (float)k, y0 + r.h / 2 - 2.5f * ph_), 3.0f, 3.0f), br);
                    }
                } else if (r.lay) {
                    br->SetColor(withA(r.user ? col(1, 1, 1, 1) : pal.text, pa * ca));
                    rt->DrawTextLayout(pt(x0 + 13.0f, y0 + 8.0f), r.lay.Get(), br, TXT_OPT);
                }
                rt->SetTransform(D2D1::Matrix3x2F::Scale(1.0f - 0.45f * e, 1.0f - 0.45f * e, pt(cxS, cyS)));
            }
            rt->PopAxisAlignedClip();
        }

        // ---- composer: a capsule, a blue send button that appears with the first letter ------------------------------------
        const pull::Box I = inputBox(P);
        br->SetColor(withA(pal.field, ca));
        rt->FillRoundedRectangle(rr(I.l, I.t, I.r, I.b, 19.0f), br);
        br->SetColor(withA(focused ? col(BLUE.r, BLUE.g, BLUE.b, 0.55f) : pal.fieldLine, ca));
        rt->DrawRoundedRectangle(rr(I.l + 0.5f, I.t + 0.5f, I.r - 0.5f, I.b - 0.5f, 18.5f), br, focused ? 1.4f : 1.0f);
        const float sp = clamp01(sendT_.pos);
        const float tx0 = I.l + 16.0f, tx1 = I.r - 14.0f - 30.0f * sp;
        const float tw = textWidth(fInput_.Get(), input_), avail = tx1 - tx0, off = tw > avail ? tw - avail : 0.0f;
        rt->PushAxisAlignedClip(rf(tx0, I.t, tx1 + 4.0f, I.b), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        if (input_.empty()) text(L"Message", fInput_.Get(), rf(tx0, I.t, tx1, I.b), withA(pal.sec, 0.9f));
        else text(input_, fInput_.Get(), rf(tx0 - off, I.t, tx0 - off + std::max(tw + 24.0f, avail), I.b), pal.text);
        if (focused && caret_) { br->SetColor(withA(BLUE, ca)); const float cx = tx0 - off + tw + 1.0f; rt->DrawLine(pt(cx, I.t + 10.0f), pt(cx, I.b - 10.0f), br, 1.5f); }
        rt->PopAxisAlignedClip();
        if (sp > 0.02f) {
            const pull::Box sb = sendBox(I);
            const D2D1_POINT_2F c = pt((sb.l + sb.r) / 2, (sb.t + sb.b) / 2);
            const float k = 0.55f + 0.45f * easeOutBack(sp) * (sendHot_ ? 1.06f : 1.0f);
            br->SetColor(withA(BLUE, sp * ca));
            rt->FillEllipse(D2D1::Ellipse(c, 13.0f * k, 13.0f * k), br);
            br->SetColor(withA(col(1, 1, 1, 1), sp * ca));                                          // the arrow
            rt->DrawLine(pt(c.x, c.y + 5.5f * k), pt(c.x, c.y - 5.5f * k), br, 2.0f);
            rt->DrawLine(pt(c.x - 5.0f * k, c.y - 0.5f * k), pt(c.x, c.y - 5.5f * k), br, 2.0f);
            rt->DrawLine(pt(c.x + 5.0f * k, c.y - 0.5f * k), pt(c.x, c.y - 5.5f * k), br, 2.0f);
        }
    }

    rt->SetTransform(D2D1::Matrix3x2F::Identity());
    if (clipped) rt->PopLayer();
    rt->EndDraw();
    presentMain();
}
