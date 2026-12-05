// Reminders for Windows - a native Win32 + GDI+ replica of the macOS / iOS Reminders app.
// Frameless squircle window, traffic-light buttons, custom macOS-style menus and animations.
//
// BUILT INTO NOTCH: this file is compiled into the single Notch exe (like Mission Control). It is NOT a separate program any
// more -- there is no wWinMain here. Everything lives in `namespace reminders` so its names can't clash with Notch's or
// Mission Control's, and the outside world gets three C-style functions at the bottom of the file:
//     int  reminders_run(HINSTANCE)   -- started once, on its own thread (root main.cpp); owns the window + message loop
//     void reminders_show()           -- open / bring forward the window (callable from any thread)
//     bool reminders_visible()        -- is the window on screen right now
// Process-wide setup (DPI awareness, GDI+ startup, admin) is done once by the root main.cpp, so it is NOT done here.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <ole2.h>      // IUnknown etc.: <gdiplus.h> needs it, and the root build defines WIN32_LEAN_AND_MEAN (which drops it from windows.h)
#include <windowsx.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <propsys.h>
#include <propidl.h>
#include <uxtheme.h>
#include <dwmapi.h>
#include <algorithm>
using std::min;
using std::max;
#include <gdiplus.h>
#include <atomic>
#include <cmath>
#include <cwchar>
#include <map>
#include <memory>
#include <string>
#include <vector>
#include "Model.h"

#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

namespace reminders {

namespace G = Gdiplus;

// true  = custom squircle window shape (loses the system drop shadow)
// false = Windows 11 built-in rounded corners (keeps the shadow)
static const bool kSquircleWindow = true;

// ============================================================================
// Constants
// ============================================================================
enum { IDC_EDIT = 1001, IDC_SEARCH = 1002 };
enum { WM_COMMIT_EDIT = WM_APP + 1, WM_CANCEL_EDIT = WM_APP + 2, WM_TRAY = WM_APP + 3,
       WM_REM_SHOW = WM_APP + 4 };      // WM_REM_SHOW: posted by reminders_show() from another thread (Notch's Apps panel)
enum { TIMER_DUE = 1, TIMER_ANIM = 2, TIMER_TRAYGONE = 3 };
#ifndef NIN_BALLOONUSERCLICK
#define NIN_BALLOONUSERCLICK (WM_USER + 5)
#endif
enum {
    IDM_INFO = 100, IDM_DONE = 101, IDM_FLAG = 102, IDM_DELETE = 103,
    IDM_PRI0 = 110,
    IDM_DUE_TODAY = 120, IDM_DUE_TOMORROW = 121, IDM_DUE_WEEK = 122, IDM_DUE_NONE = 123,
    IDM_MOVE = 200,
    IDM_RENAME = 400, IDM_DELLIST = 401, IDM_COLOR = 410,
    IDM_TRAY_OPEN = 500, IDM_TRAY_QUIT = 501
};
enum ViewKind { V_TODAY, V_SCHEDULED, V_ALL, V_FLAGGED, V_COMPLETED, V_LIST };
enum EditMode { EM_NONE, EM_REMINDER, EM_LIST };
enum Glyph { GL_TODAY, GL_SCHED, GL_ALL, GL_FLAG, GL_DONE, GL_LIST };

// hover keys (for animated hover states)
enum { HK_TILE = 10, HK_LIGHTS = 9000, HK_ADDLIST = 9100, HK_LIST = 1000, HK_ROW = 100000 };

static const COLORREF kBlue = RGB(10, 132, 255);
static const COLORREF kRed = RGB(255, 59, 48);
static const COLORREF kOrange = RGB(255, 149, 0);
static const COLORREF kPalette[8] = {
    RGB(255, 59, 48), RGB(255, 149, 0), RGB(255, 204, 0), RGB(52, 199, 89),
    RGB(10, 132, 255), RGB(175, 82, 222), RGB(255, 45, 85), RGB(162, 132, 94)
};
static const wchar_t* kPaletteNames[8] = {
    L"Red", L"Orange", L"Yellow", L"Green", L"Blue", L"Purple", L"Pink", L"Brown"
};
static const ViewKind kSmartKinds[5] = { V_TODAY, V_SCHEDULED, V_ALL, V_FLAGGED, V_COMPLETED };
static const wchar_t* kSmartNames[5] = { L"Today", L"Scheduled", L"All", L"Flagged", L"Completed" };
static const COLORREF kSmartColors[5] = {
    RGB(10, 132, 255), RGB(255, 59, 48), RGB(99, 99, 102), RGB(255, 149, 0), RGB(142, 142, 147)
};
static const Glyph kSmartGlyphs[5] = { GL_TODAY, GL_SCHED, GL_ALL, GL_FLAG, GL_DONE };

// ============================================================================
// Globals
// ============================================================================
static HINSTANCE g_inst;
static HWND g_hwnd, g_search, g_edit;
static HFONT g_hfEdit;
static HBRUSH g_brBg, g_brTile, g_brField;
static HICON g_iconBig, g_iconSmall;
static int g_dpi = 96;
static Store g_store;
static std::atomic<HWND> g_hwndShared{ nullptr };   // set once the window exists; read by reminders_show() on other threads

static ViewKind g_view = V_LIST;
static int g_viewList = 0;
static bool g_showCompleted = false;
static bool g_tracking = false;
static bool g_quitting = false;
static bool g_active = true;
static std::wstring g_query;
static int g_selected = 0;
static int g_scrollY = 0, g_scrollTarget = 0, g_listScroll = 0;
static EditMode g_editMode = EM_NONE;
static int g_editId = 0, g_editGen = 0;
static RECT g_linkRect = {};

// animation state
static int g_drawAlpha = 255;                    // global alpha multiplier used by Col()
static ULONGLONG g_viewT0 = 0, g_lastScrollT = 0, g_lastTick = 0;
static std::map<int, float> g_hoverAmt;
static int g_hoverKey = 0;
static std::map<int, ULONGLONG> g_checkT0;
struct Linger { int id; ULONGLONG t0; };
static std::vector<Linger> g_linger;             // completed rows that stay briefly, then collapse
static bool g_animTimer = false;

struct Theme {
    bool dark;
    COLORREF bg, side, tile, text, sub, sep, field, sel;
};
static Theme g_th;

struct SubLine { std::wstring text; COLORREF color; };
struct Row { int id; int y; int h; float alpha; std::vector<SubLine> lines; };
static std::vector<Row> g_rows;
static int g_contentH = 0;

static std::unique_ptr<G::Font> fTitle, fRow, fSub, fSide, fTileN, fTileL, fSec, fSmallB, fMenu;

// forward declarations
static void CommitEdit(bool createNext);
static void CancelEdit();
static void StartEdit(EditMode mode, int id, const std::wstring& text);
static void Refresh(bool save);
static bool ShowDetails(Reminder& r);
static void NewReminder();
static void NewList();
static void SetView(ViewKind k, int listId = 0);
static void PositionEdit();
static void StartAnim();

// ============================================================================
// Small helpers
// ============================================================================
static int S(int v) { return MulDiv(v, g_dpi, 96); }
static float Sf(float v) { return v * (float)g_dpi / 96.0f; }
static G::Color Col(COLORREF c, BYTE a = 255) {
    int aa = (int)a * g_drawAlpha / 255;
    return G::Color((BYTE)aa, GetRValue(c), GetGValue(c), GetBValue(c));
}
static RECT MkRect(int l, int t, int r, int b) { RECT x = { l, t, r, b }; return x; }
static ULONGLONG Now() { return GetTickCount64(); }
static float Clamp01(float v) { return v < 0 ? 0.f : (v > 1 ? 1.f : v); }
static float Ease(float t) { t = Clamp01(t); float u = 1 - t; return 1 - u * u * u; }
static COLORREF Mix(COLORREF a, COLORREF b, float t) {
    t = Clamp01(t);
    return RGB((int)(GetRValue(a) + (GetRValue(b) - GetRValue(a)) * t),
               (int)(GetGValue(a) + (GetGValue(b) - GetGValue(a)) * t),
               (int)(GetBValue(a) + (GetBValue(b) - GetBValue(a)) * t));
}
static float HoverAmt(int key) {
    auto it = g_hoverAmt.find(key);
    return it == g_hoverAmt.end() ? 0.f : it->second;
}

static std::wstring Trim(const std::wstring& s) {
    size_t a = s.find_first_not_of(L" \t\r\n");
    if (a == std::wstring::npos) return L"";
    size_t b = s.find_last_not_of(L" \t\r\n");
    return s.substr(a, b - a + 1);
}
static std::wstring Lower(std::wstring s) {
    if (!s.empty()) CharLowerBuffW(&s[0], (DWORD)s.size());
    return s;
}
static std::wstring FirstLine(const std::wstring& s) {
    size_t p = s.find(L'\n');
    return p == std::wstring::npos ? s : s.substr(0, p);
}
static std::wstring GetText(HWND e) {
    int n = GetWindowTextLengthW(e);
    std::wstring s((size_t)n + 1, L'\0');
    GetWindowTextW(e, &s[0], n + 1);
    s.resize((size_t)n);
    return s;
}
static void SetNotesText(HWND e, const std::wstring& s) {
    std::wstring t;
    for (wchar_t ch : s) {
        if (ch == L'\n') t += L"\r\n";
        else if (ch != L'\r') t += ch;
    }
    SetWindowTextW(e, t.c_str());
}
static int ClientW() { RECT rc; GetClientRect(g_hwnd, &rc); return rc.right; }
static int ClientH() { RECT rc; GetClientRect(g_hwnd, &rc); return rc.bottom; }

// ============================================================================
// Theme
// ============================================================================
static void ApplyTheme() {
    DWORD v = 1, sz = sizeof v;
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                 L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &v, &sz);
    g_th.dark = (v == 0);
    if (g_th.dark) {
        g_th.bg = RGB(30, 30, 30);    g_th.side = RGB(38, 38, 40);  g_th.tile = RGB(58, 58, 60);
        g_th.text = RGB(255, 255, 255); g_th.sub = RGB(152, 152, 157); g_th.sep = RGB(56, 56, 58);
        g_th.field = RGB(58, 58, 60); g_th.sel = RGB(50, 50, 54);
    } else {
        g_th.bg = RGB(255, 255, 255); g_th.side = RGB(242, 242, 247); g_th.tile = RGB(255, 255, 255);
        g_th.text = RGB(28, 28, 30);  g_th.sub = RGB(142, 142, 147); g_th.sep = RGB(229, 229, 234);
        g_th.field = RGB(228, 228, 233); g_th.sel = RGB(238, 238, 243);
    }
    if (g_brBg) DeleteObject(g_brBg);
    if (g_brTile) DeleteObject(g_brTile);
    if (g_brField) DeleteObject(g_brField);
    g_brBg = CreateSolidBrush(g_th.bg);
    g_brTile = CreateSolidBrush(g_th.tile);
    g_brField = CreateSolidBrush(g_th.field);
    if (g_hwnd) {
        BOOL d = g_th.dark ? TRUE : FALSE;
        DwmSetWindowAttribute(g_hwnd, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &d, sizeof d);
    }
}

// ============================================================================
// Fonts + GDI+ drawing helpers
// ============================================================================
static void MakeFonts() {
    // closest thing to SF Pro that ships with Windows 11; falls back to Segoe UI on older systems
    const wchar_t* fam = G::FontFamily(L"Segoe UI Variable Text").IsAvailable() ? L"Segoe UI Variable Text" : L"Segoe UI";
    fTitle.reset(new G::Font(fam, Sf(32), G::FontStyleBold, G::UnitPixel));
    fRow.reset(new G::Font(fam, Sf(15), G::FontStyleRegular, G::UnitPixel));
    fSub.reset(new G::Font(fam, Sf(12.5f), G::FontStyleRegular, G::UnitPixel));
    fSide.reset(new G::Font(fam, Sf(14.5f), G::FontStyleRegular, G::UnitPixel));
    fTileN.reset(new G::Font(fam, Sf(26), G::FontStyleBold, G::UnitPixel));
    fTileL.reset(new G::Font(fam, Sf(13.5f), G::FontStyleBold, G::UnitPixel));
    fSec.reset(new G::Font(fam, Sf(18), G::FontStyleBold, G::UnitPixel));
    fSmallB.reset(new G::Font(fam, Sf(12.5f), G::FontStyleBold, G::UnitPixel));
    fMenu.reset(new G::Font(fam, Sf(14), G::FontStyleRegular, G::UnitPixel));
    g_hfEdit = CreateFontW(-S(15), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                           OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                           DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
}

static void Text(G::Graphics& g, const std::wstring& s, G::Font* f, COLORREF c,
                 float x, float y, float w, float h,
                 G::StringAlignment ha = G::StringAlignmentNear,
                 G::StringAlignment va = G::StringAlignmentCenter) {
    if (s.empty()) return;
    G::StringFormat sf(G::StringFormat::GenericTypographic());
    sf.SetAlignment(ha);
    sf.SetLineAlignment(va);
    sf.SetTrimming(G::StringTrimmingEllipsisCharacter);
    sf.SetFormatFlags(G::StringFormatFlagsNoWrap);
    G::SolidBrush b(Col(c));
    g.DrawString(s.c_str(), -1, f, G::RectF(x, y, w, h), &sf, &b);
}

static float MeasureW(G::Graphics& g, const std::wstring& s, G::Font* f) {
    G::StringFormat sf(G::StringFormat::GenericTypographic());
    sf.SetFormatFlags(G::StringFormatFlagsMeasureTrailingSpaces | G::StringFormatFlagsNoWrap);
    G::RectF box;
    g.MeasureString(s.c_str(), -1, f, G::PointF(0, 0), &sf, &box);
    return box.Width;
}

static void RRPath(G::GraphicsPath& p, float x, float y, float w, float h, float r) {
    float d = r * 2;
    p.AddArc(x, y, d, d, 180, 90);
    p.AddArc(x + w - d, y, d, d, 270, 90);
    p.AddArc(x + w - d, y + h - d, d, d, 0, 90);
    p.AddArc(x, y + h - d, d, d, 90, 90);
    p.CloseFigure();
}
static void FillRR(G::Graphics& g, COLORREF c, float x, float y, float w, float h, float r, BYTE a = 255) {
    G::GraphicsPath p;
    RRPath(p, x, y, w, h, r);
    G::SolidBrush b(Col(c, a));
    g.FillPath(&b, &p);
}
static void StrokeRR(G::Graphics& g, COLORREF c, float pw, float x, float y, float w, float h, float r) {
    G::GraphicsPath p;
    RRPath(p, x, y, w, h, r);
    G::Pen pen(Col(c), pw);
    g.DrawPath(&pen, &p);
}

// Superellipse ("squircle") outline: straight edges joined by n=5 continuous corners.
static void Squircle(std::vector<G::PointF>& out, float W, float H, float r, int steps = 24) {
    const double e = 2.0 / 5.0, hp = 1.5707963267948966;
    out.clear();
    for (int k = 0; k < 4; k++) {
        for (int i = 0; i <= steps; i++) {
            double t = hp * i / steps;
            double c = pow(cos(t), e), s = pow(sin(t), e);
            double x = 0, y = 0;
            switch (k) {
            case 0: x = r - r * c;         y = r - r * s;         break;   // top-left
            case 1: x = W - r + r * s;     y = r - r * c;         break;   // top-right
            case 2: x = W - r + r * c;     y = H - r + r * s;     break;   // bottom-right
            case 3: x = r - r * s;         y = H - r + r * c;     break;   // bottom-left
            }
            out.push_back(G::PointF((float)x, (float)y));
        }
    }
}

static void DrawFlagShape(G::Graphics& g, float cx, float cy, float s, COLORREF c, float penW) {
    G::Pen p(Col(c), penW);
    p.SetStartCap(G::LineCapRound);
    p.SetEndCap(G::LineCapRound);
    G::SolidBrush b(Col(c));
    g.DrawLine(&p, cx - s * 0.6f, cy - s, cx - s * 0.6f, cy + s);
    G::PointF pts[3] = {
        G::PointF(cx - s * 0.6f, cy - s),
        G::PointF(cx + s * 0.9f, cy - s * 0.35f),
        G::PointF(cx - s * 0.6f, cy + s * 0.3f)
    };
    g.FillPolygon(&b, pts, 3);
}

static void DrawGlyph(G::Graphics& g, Glyph k, float cx, float cy, float r) {
    const COLORREF white = RGB(255, 255, 255);
    G::Pen p(Col(white), r * 0.14f);
    p.SetStartCap(G::LineCapRound);
    p.SetEndCap(G::LineCapRound);
    p.SetLineJoin(G::LineJoinRound);
    G::SolidBrush wb(Col(white));
    switch (k) {
    case GL_TODAY: {
        SYSTEMTIME st;
        GetLocalTime(&st);
        wchar_t b[8];
        swprintf_s(b, L"%d", (int)st.wDay);
        Text(g, b, fSmallB.get(), white, cx - r, cy - r, 2 * r, 2 * r,
             G::StringAlignmentCenter, G::StringAlignmentCenter);
        break;
    }
    case GL_SCHED: {
        float w = r * 1.0f, h = r * 0.9f, x0 = cx - w / 2, y0 = cy - h / 2 + r * 0.05f;
        g.DrawRectangle(&p, x0, y0, w, h);
        g.DrawLine(&p, x0, y0 + h * 0.32f, x0 + w, y0 + h * 0.32f);
        break;
    }
    case GL_ALL:
        for (int i = -1; i <= 1; i++)
            g.DrawLine(&p, cx - r * 0.45f, cy + i * r * 0.32f, cx + r * 0.45f, cy + i * r * 0.32f);
        break;
    case GL_FLAG:
        DrawFlagShape(g, cx, cy, r * 0.5f, white, r * 0.14f);
        break;
    case GL_DONE: {
        G::PointF pts[3] = {
            G::PointF(cx - r * 0.4f, cy), G::PointF(cx - r * 0.1f, cy + r * 0.3f),
            G::PointF(cx + r * 0.45f, cy - r * 0.3f)
        };
        g.DrawLines(&p, pts, 3);
        break;
    }
    case GL_LIST:
        for (int i = -1; i <= 1; i++) {
            float yy = cy + i * r * 0.36f;
            g.FillEllipse(&wb, cx - r * 0.55f, yy - r * 0.07f, r * 0.14f, r * 0.14f);
            g.DrawLine(&p, cx - r * 0.25f, yy, cx + r * 0.5f, yy);
        }
        break;
    }
}

static HICON MakeAppIcon(int sz) {
    G::Bitmap bmp(sz, sz, PixelFormat32bppARGB);
    {
        G::Graphics g(&bmp);
        g.SetSmoothingMode(G::SmoothingModeAntiAlias);
        g.Clear(G::Color(0, 0, 0, 0));
        float s = (float)sz;
        FillRR(g, RGB(255, 255, 255), s * 0.04f, s * 0.04f, s * 0.92f, s * 0.92f, s * 0.22f);
        StrokeRR(g, RGB(200, 200, 205), max(1.0f, s * 0.02f), s * 0.04f, s * 0.04f, s * 0.92f, s * 0.92f, s * 0.22f);
        const COLORREF cols[3] = { kOrange, kBlue, RGB(52, 199, 89) };
        G::Pen lp(Col(RGB(200, 200, 205)), max(1.0f, s * 0.04f));
        lp.SetStartCap(G::LineCapRound);
        lp.SetEndCap(G::LineCapRound);
        for (int i = 0; i < 3; i++) {
            float cy = s * (0.28f + 0.22f * i);
            G::SolidBrush b(Col(cols[i]));
            g.FillEllipse(&b, s * 0.17f, cy - s * 0.07f, s * 0.14f, s * 0.14f);
            g.DrawLine(&lp, s * 0.42f, cy, s * 0.82f, cy);
        }
    }
    HICON h = nullptr;
    bmp.GetHICON(&h);
    return h;
}

// ============================================================================
// Dates
// ============================================================================
static SYSTEMTIME MakeST(int y, int m, int d, int hh = 0, int mm = 0) {
    SYSTEMTIME st = {};
    st.wYear = (WORD)y; st.wMonth = (WORD)m; st.wDay = (WORD)d;
    st.wHour = (WORD)hh; st.wMinute = (WORD)mm;
    FILETIME ft;
    if (SystemTimeToFileTime(&st, &ft)) FileTimeToSystemTime(&ft, &st);
    return st;
}

static std::wstring FormatDue(const Reminder& r) {
    int diff = DaysFromCivil(r.y, r.m, r.d) - TodayDays();
    std::wstring s;
    if (diff == 0) s = L"Today";
    else if (diff == 1) s = L"Tomorrow";
    else if (diff == -1) s = L"Yesterday";
    else {
        SYSTEMTIME st = MakeST(r.y, r.m, r.d), now;
        GetLocalTime(&now);
        wchar_t buf[64] = {};
        GetDateFormatW(LOCALE_USER_DEFAULT, 0, &st,
                       now.wYear == r.y ? L"ddd, MMM d" : L"MMM d, yyyy", buf, 64);
        s = buf;
    }
    if (r.hasTime) {
        SYSTEMTIME st = MakeST(r.y, r.m, r.d, r.hh, r.mm);
        wchar_t buf[32] = {};
        GetTimeFormatW(LOCALE_USER_DEFAULT, TIME_NOSECONDS, &st, nullptr, buf, 32);
        s += L", ";
        s += buf;
    }
    return s;
}

static bool IsOverdue(const Reminder& r) {
    if (r.done || !r.hasDue) return false;
    SYSTEMTIME n;
    GetLocalTime(&n);
    int td = DaysFromCivil(n.wYear, n.wMonth, n.wDay);
    int dd = DaysFromCivil(r.y, r.m, r.d);
    if (dd < td) return true;
    if (dd == td && r.hasTime) return r.hh * 60 + r.mm < n.wHour * 60 + n.wMinute;
    return false;
}

// ============================================================================
// View logic
// ============================================================================
static bool InView(const Reminder& r, ViewKind k, int listId) {
    int today = TodayDays();
    switch (k) {
    case V_TODAY:     return !r.done && r.hasDue && DaysFromCivil(r.y, r.m, r.d) <= today;
    case V_SCHEDULED: return !r.done && r.hasDue;
    case V_ALL:       return !r.done;
    case V_FLAGGED:   return !r.done && r.flagged;
    case V_COMPLETED: return r.done;
    case V_LIST:      return r.listId == listId && !r.done;
    }
    return false;
}

static int CountView(ViewKind k, int listId) {
    int n = 0;
    for (const auto& r : g_store.items) if (InView(r, k, listId)) n++;
    return n;
}

static bool IsVisibleQ(const Reminder& r, const std::wstring& q) {
    if (!q.empty())
        return Lower(r.title).find(q) != std::wstring::npos || Lower(r.notes).find(q) != std::wstring::npos;
    if (g_view == V_LIST) return r.listId == g_viewList && (!r.done || g_showCompleted);
    return InView(r, g_view, g_viewList);
}
static bool IsVisible(const Reminder& r) { return IsVisibleQ(r, Lower(g_query)); }
static bool Lingering(int id) {
    for (const auto& l : g_linger) if (l.id == id) return true;
    return false;
}

static std::vector<int> VisibleIds() {
    struct Item { int id; bool done; long long key; };
    std::vector<Item> v;
    std::wstring q = Lower(g_query);
    for (const auto& r : g_store.items) {
        if (!IsVisibleQ(r, q) && !Lingering(r.id)) continue;
        long long key = r.id;
        if (g_view == V_TODAY || g_view == V_SCHEDULED)
            key = r.hasDue ? (long long)DaysFromCivil(r.y, r.m, r.d) * 1440 + (r.hasTime ? r.hh * 60 + r.mm : 0)
                           : (1LL << 50) + r.id;
        if (g_view == V_COMPLETED) key = -(long long)r.id;
        // a row that just got completed keeps its place while it lingers
        bool doneForSort = r.done && !Lingering(r.id);
        v.push_back({ r.id, doneForSort, key });
    }
    std::stable_sort(v.begin(), v.end(), [](const Item& a, const Item& b) {
        if (a.done != b.done) return !a.done;
        return a.key < b.key;
    });
    std::vector<int> ids;
    for (auto& it : v) ids.push_back(it.id);
    return ids;
}

static void ViewTitle(std::wstring& t, COLORREF& c) {
    if (!g_query.empty()) { t = L"Search"; c = kBlue; return; }
    switch (g_view) {
    case V_TODAY:     t = kSmartNames[0]; c = kSmartColors[0]; break;
    case V_SCHEDULED: t = kSmartNames[1]; c = kSmartColors[1]; break;
    case V_ALL:       t = kSmartNames[2]; c = kSmartColors[2]; break;
    case V_FLAGGED:   t = kSmartNames[3]; c = kSmartColors[3]; break;
    case V_COMPLETED: t = kSmartNames[4]; c = kSmartColors[4]; break;
    case V_LIST: {
        ReminderList* l = g_store.FindList(g_viewList);
        t = l ? l->name : L"Reminders";
        c = l ? l->color : kBlue;
        break;
    }
    }
}

// ============================================================================
// Layout
// ============================================================================
static int SBW() { return S(280); }
static int TB() { return S(36); }                 // extra room for the traffic lights
static int RowsTop() { return S(112); }
static RECT SearchRect() { return MkRect(S(12), S(14) + TB(), SBW() - S(12), S(48) + TB()); }
static RECT TileRect(int i) {
    int tw = (SBW() - S(24) - S(10)) / 2, th = S(66);
    int c = i % 2, r = i / 2;
    int x = S(12) + c * (tw + S(10)), y = S(60) + TB() + r * (th + S(10));
    return MkRect(x, y, x + tw, y + th);
}
static int ListsTop() { return S(318) + TB(); }
static int ListsBottom(int H) { return H - S(54); }
static RECT ListRowRect(int i) {
    int y = ListsTop() + i * S(40) - g_listScroll;
    return MkRect(S(8), y, SBW() - S(8), y + S(38));
}
static RECT AddListRect(int H) { return MkRect(S(12), H - S(46), SBW() - S(12), H - S(10)); }

// traffic lights
static RECT LightsRect() { return MkRect(S(14), S(8), S(14) + S(72), S(36)); }
static float LightCX(int i) { return (float)(S(26) + i * S(20)); }
static float LightCY() { return (float)S(21); }
static int LightAt(int x, int y) {
    for (int i = 0; i < 3; i++) {
        float dx = x - LightCX(i), dy = y - LightCY();
        if (dx * dx + dy * dy <= (float)(S(9) * S(9))) return i;
    }
    return -1;
}

static bool ShowNewRow() { return g_query.empty() && g_view != V_COMPLETED; }
static int RowScreenY(const Row& r) { return RowsTop() - g_scrollY + r.y; }

static void BuildRows() {
    ULONGLONG now = Now();
    g_linger.erase(std::remove_if(g_linger.begin(), g_linger.end(),
                   [&](const Linger& l) { return now - l.t0 >= 950; }), g_linger.end());
    g_rows.clear();
    g_contentH = 0;
    std::vector<int> ids = VisibleIds();
    bool showList = (g_view != V_LIST) || !g_query.empty();
    for (int id : ids) {
        const Reminder* r = g_store.Find(id);
        if (!r) continue;
        Row row;
        row.id = id;
        row.y = g_contentH;
        row.alpha = 1.0f;
        if (!r->notes.empty()) row.lines.push_back({ FirstLine(r->notes), g_th.sub });
        if (r->hasDue) row.lines.push_back({ FormatDue(*r), IsOverdue(*r) ? kRed : g_th.sub });
        if (showList) {
            ReminderList* l = g_store.FindList(r->listId);
            if (l) row.lines.push_back({ l->name, l->color });
        }
        int full = row.lines.empty() ? S(44) : S(34) + (int)row.lines.size() * S(18) + S(8);
        float af = 1.0f;
        for (const auto& l : g_linger)
            if (l.id == id && now - l.t0 > 700) af = 1.0f - Ease((float)(now - l.t0 - 700) / 250.0f);
        row.alpha = af;
        row.h = (int)(full * af);
        g_contentH += row.h;
        g_rows.push_back(std::move(row));
    }
}

static int MaxScroll() {
    int vis = ClientH() - RowsTop();
    int content = g_contentH + (ShowNewRow() ? S(44) : 0) + S(16);
    return max(0, content - vis);
}

static void ClampScroll() {
    int mx = MaxScroll();
    g_scrollY = std::min(std::max(g_scrollY, 0), mx);
    g_scrollTarget = std::min(std::max(g_scrollTarget, 0), mx);
    int H = ClientH();
    int lmx = max(0, (int)g_store.lists.size() * S(40) - (ListsBottom(H) - ListsTop()));
    g_listScroll = std::min(std::max(g_listScroll, 0), lmx);
}

static void SetScrollNow(int v) { g_scrollY = g_scrollTarget = v; ClampScroll(); }

static void EnsureVisible(int id) {
    int vis = ClientH() - RowsTop();
    int v = g_scrollY;
    for (const auto& r : g_rows) {
        if (r.id != id) continue;
        if (r.y - v < 0) v = r.y;
        else if (r.y + r.h - v > vis) v = r.y + r.h - vis;
    }
    SetScrollNow(v);
}

static void EnsureListVisible(int idx) {
    int H = ClientH();
    int top = idx * S(40), bottom = top + S(38);
    int vis = ListsBottom(H) - ListsTop();
    if (top - g_listScroll < 0) g_listScroll = top;
    else if (bottom - g_listScroll > vis) g_listScroll = bottom - vis;
    ClampScroll();
}

static void Refresh(bool save) {
    if (save) g_store.Save();
    if (g_view == V_LIST && !g_store.FindList(g_viewList) && !g_store.lists.empty())
        g_viewList = g_store.lists[0].id;
    if (g_selected && !g_store.Find(g_selected)) g_selected = 0;
    BuildRows();
    ClampScroll();
    if (g_edit) PositionEdit();
    InvalidateRect(g_hwnd, nullptr, FALSE);
}

static const Row* RowAt(int x, int y, int* relY) {
    if (x <= SBW() || y < RowsTop()) return nullptr;
    int yy = y - RowsTop() + g_scrollY;
    for (const auto& r : g_rows) {
        if (yy >= r.y && yy < r.y + r.h) {
            if (relY) *relY = yy - r.y;
            return &r;
        }
    }
    return nullptr;
}

// ============================================================================
// Animation engine (one 15 ms timer that only runs while something is moving)
// ============================================================================
static void StartAnim() {
    if (!g_animTimer && g_hwnd) {
        SetTimer(g_hwnd, 2, 15, nullptr);
        g_animTimer = true;
        g_lastTick = Now();
    }
}

static void AnimTick() {
    ULONGLONG now = Now();
    float dt = (float)(now - g_lastTick);
    g_lastTick = now;
    if (dt > 50) dt = 50;
    if (dt < 1) dt = 1;
    bool active = false;

    for (auto& kv : g_hoverAmt) {                       // hover fades
        float tgt = (kv.first == g_hoverKey) ? 1.f : 0.f;
        float step = dt / 130.f;
        float& v = kv.second;
        if (v < tgt) v = std::min(tgt, v + step);
        else if (v > tgt) v = std::max(tgt, v - step);
        if (v != tgt) active = true;
    }
    for (auto it = g_checkT0.begin(); it != g_checkT0.end();) {   // checkbox fill
        if (now - it->second >= 260) it = g_checkT0.erase(it);
        else { active = true; ++it; }
    }
    if (!g_linger.empty()) {                            // completed rows collapsing
        BuildRows();
        ClampScroll();
        active = true;
    }
    if (now - g_viewT0 < 240) active = true;            // list switch fade
    if (g_scrollY != g_scrollTarget) {                  // smooth scrolling
        int d = g_scrollTarget - g_scrollY;
        int step = (int)(d * 0.3f);
        if (step == 0) step = d > 0 ? 1 : -1;
        g_scrollY += step;
        active = true;
    }
    if (now - g_lastScrollT < 1100) active = true;      // overlay scrollbar fade

    if (g_edit) PositionEdit();
    InvalidateRect(g_hwnd, nullptr, FALSE);
    if (!active) {
        KillTimer(g_hwnd, 2);
        g_animTimer = false;
    }
}

static void ToggleDone(int id) {
    Reminder* r = g_store.Find(id);
    if (!r) return;
    bool before = IsVisible(*r);
    r->done = !r->done;
    bool after = IsVisible(*r);
    g_linger.erase(std::remove_if(g_linger.begin(), g_linger.end(),
                   [&](const Linger& l) { return l.id == id; }), g_linger.end());
    if (before && !after) g_linger.push_back({ id, Now() });
    g_checkT0[id] = Now();
    Refresh(true);
    StartAnim();
}

// ============================================================================
// Painting
// ============================================================================
static void DrawLights(G::Graphics& g) {
    float hv = HoverAmt(HK_LIGHTS);
    float colorAmt = g_active ? 1.f : hv;
    const COLORREF base[3] = { RGB(255, 95, 87), RGB(254, 188, 46), RGB(40, 200, 64) };
    const COLORREF glyphCol[3] = { RGB(76, 0, 0), RGB(100, 64, 0), RGB(0, 70, 0) };
    COLORREF gray = g_th.dark ? RGB(84, 84, 88) : RGB(206, 206, 211);
    float rr = Sf(6.5f);
    for (int i = 0; i < 3; i++) {
        float cx = LightCX(i), cy = LightCY();
        COLORREF c = Mix(gray, base[i], colorAmt);
        { G::SolidBrush b(Col(c)); g.FillEllipse(&b, cx - rr, cy - rr, rr * 2, rr * 2); }
        { G::Pen bp(Col(Mix(c, RGB(0, 0, 0), 0.28f), 130), 1.0f);
          g.DrawEllipse(&bp, cx - rr + 0.5f, cy - rr + 0.5f, rr * 2 - 1, rr * 2 - 1); }
        if (hv > 0.02f) {
            BYTE a = (BYTE)(220 * hv);
            G::Pen gp(Col(glyphCol[i], a), Sf(1.4f));
            gp.SetStartCap(G::LineCapRound);
            gp.SetEndCap(G::LineCapRound);
            G::SolidBrush gb(Col(glyphCol[i], a));
            float k = rr * 0.42f;
            if (i == 0) {
                g.DrawLine(&gp, cx - k, cy - k, cx + k, cy + k);
                g.DrawLine(&gp, cx - k, cy + k, cx + k, cy - k);
            } else if (i == 1) {
                g.DrawLine(&gp, cx - k * 1.1f, cy, cx + k * 1.1f, cy);
            } else {
                G::PointF t1[3] = { G::PointF(cx + k, cy - k), G::PointF(cx - k * 0.2f, cy - k), G::PointF(cx + k, cy + k * 0.2f) };
                G::PointF t2[3] = { G::PointF(cx - k, cy + k), G::PointF(cx + k * 0.2f, cy + k), G::PointF(cx - k, cy - k * 0.2f) };
                g.FillPolygon(&gb, t1, 3);
                g.FillPolygon(&gb, t2, 3);
            }
        }
    }
}

static void DrawSidebar(G::Graphics& g, int W, int H) {
    (void)W;
    const int SB = SBW();
    { G::SolidBrush b(Col(g_th.side)); g.FillRectangle(&b, 0, 0, SB, H); }

    DrawLights(g);

    // search field
    RECT sr = SearchRect();
    FillRR(g, g_th.field, (float)sr.left, (float)sr.top, (float)(sr.right - sr.left), (float)(sr.bottom - sr.top), (float)S(9));
    {
        G::Pen mp(Col(g_th.sub), Sf(1.6f));
        mp.SetEndCap(G::LineCapRound);
        float mx = (float)(sr.left + S(11)), my = sr.top + (sr.bottom - sr.top) / 2.0f - S(6);
        g.DrawEllipse(&mp, mx, my, (float)S(10), (float)S(10));
        g.DrawLine(&mp, mx + S(9), my + S(9), mx + S(14), my + S(14));
    }

    // smart list tiles
    COLORREF tileHover = g_th.dark ? RGB(74, 74, 77) : RGB(234, 234, 240);
    for (int i = 0; i < 5; i++) {
        RECT t = TileRect(i);
        float tx = (float)t.left, ty = (float)t.top, tw = (float)(t.right - t.left), th = (float)(t.bottom - t.top);
        bool sel = g_query.empty() && g_view == kSmartKinds[i];
        FillRR(g, Mix(g_th.tile, tileHover, HoverAmt(HK_TILE + i)), tx, ty, tw, th, (float)S(10));
        if (sel) StrokeRR(g, kBlue, Sf(2), tx + 1, ty + 1, tw - 2, th - 2, (float)S(10));
        float d = (float)S(30);
        { G::SolidBrush b(Col(kSmartColors[i])); g.FillEllipse(&b, tx + S(10), ty + S(10), d, d); }
        DrawGlyph(g, kSmartGlyphs[i], tx + S(10) + d / 2, ty + S(10) + d / 2, d / 2);
        if (kSmartKinds[i] != V_COMPLETED)
            Text(g, std::to_wstring(CountView(kSmartKinds[i], 0)), fTileN.get(), g_th.text,
                 tx, ty + S(6), tw - S(12), (float)S(34), G::StringAlignmentFar, G::StringAlignmentCenter);
        Text(g, kSmartNames[i], fTileL.get(), g_th.sub, tx + S(12), ty + th - S(28), tw - S(16), (float)S(24));
    }

    // My Lists
    Text(g, L"My Lists", fSec.get(), g_th.text, (float)S(20), (float)(S(286) + TB()), (float)(SB - S(40)), (float)S(28));
    int lt = ListsTop(), lb = ListsBottom(H);
    g.SetClip(G::RectF(0, (float)lt, (float)SB, (float)(lb - lt)), G::CombineModeReplace);
    for (size_t i = 0; i < g_store.lists.size(); i++) {
        const ReminderList& l = g_store.lists[i];
        RECT lr = ListRowRect((int)i);
        if (lr.bottom < lt || lr.top > lb) continue;
        bool sel = g_query.empty() && g_view == V_LIST && g_viewList == l.id;
        float lx = (float)lr.left, ly = (float)lr.top, lw = (float)(lr.right - lr.left), lh = (float)(lr.bottom - lr.top);
        if (sel) FillRR(g, g_th.sel, lx, ly, lw, lh, (float)S(8));
        else {
            float hv = HoverAmt(HK_LIST + l.id);
            if (hv > 0.01f) FillRR(g, g_th.sel, lx, ly, lw, lh, (float)S(8), (BYTE)(255 * hv));
        }
        float d = (float)S(28);
        float ix = (float)(lr.left + S(10)), iy = (float)(lr.top + S(5));
        { G::SolidBrush b(Col(l.color)); g.FillEllipse(&b, ix, iy, d, d); }
        DrawGlyph(g, GL_LIST, ix + d / 2, iy + d / 2, d / 2);
        bool renaming = (g_editMode == EM_LIST && g_editId == l.id);
        if (!renaming)
            Text(g, l.name, fSide.get(), g_th.text, (float)(lr.left + S(50)), (float)lr.top,
                 (float)(lr.right - lr.left - S(90)), (float)(lr.bottom - lr.top));
        int cnt = CountView(V_LIST, l.id);
        if (cnt > 0 && !renaming)
            Text(g, std::to_wstring(cnt), fSide.get(), g_th.sub, (float)(lr.right - S(50)), (float)lr.top,
                 (float)S(40), (float)(lr.bottom - lr.top), G::StringAlignmentFar, G::StringAlignmentCenter);
        if (renaming) {
            float ex = (float)(lr.left + S(46)), ey = (float)(lr.top + S(5));
            FillRR(g, g_th.tile, ex, ey, (float)(lr.right - lr.left - S(54)), (float)S(28), (float)S(7));
            StrokeRR(g, kBlue, Sf(1.6f), ex, ey, (float)(lr.right - lr.left - S(54)), (float)S(28), (float)S(7));
        }
    }
    g.ResetClip();

    // add list
    RECT ar = AddListRect(H);
    { G::Pen sp(Col(g_th.sep), 1.0f); g.DrawLine(&sp, 0.0f, (float)(ar.top - S(4)), (float)SB, (float)(ar.top - S(4))); }
    Text(g, L"+  Add List", fSide.get(), Mix(Mix(g_th.side, kBlue, 0.78f), kBlue, HoverAmt(HK_ADDLIST)),
         (float)(ar.left + S(8)), (float)ar.top, (float)(ar.right - ar.left), (float)(ar.bottom - ar.top));
}

static void DrawMain(G::Graphics& g, int W, int H) {
    const int SB = SBW();
    ULONGLONG now = Now();
    float vp = Ease((float)(now - g_viewT0) / 220.0f);        // list-switch fade/slide
    int yoff = (int)((1.0f - vp) * S(10));

    std::wstring title;
    COLORREF tc;
    ViewTitle(title, tc);

    // header
    g_drawAlpha = (int)(255 * vp);
    Text(g, title, fTitle.get(), tc, (float)(SB + S(24)), (float)S(24), (float)(W - SB - S(150)), (float)S(52));
    int shown = 0;
    for (const auto& row : g_rows) {
        const Reminder* r = g_store.Find(row.id);
        if (r && (!r->done || g_view == V_COMPLETED) && !Lingering(row.id)) shown++;
    }
    Text(g, std::to_wstring(shown), fTitle.get(), tc, (float)(W - S(24) - S(110)), (float)S(24),
         (float)S(110), (float)S(52), G::StringAlignmentFar, G::StringAlignmentCenter);

    // completed toggle (user lists only)
    SetRectEmpty(&g_linkRect);
    if (g_view == V_LIST && g_query.empty()) {
        int n = 0;
        for (const auto& r : g_store.items) if (r.listId == g_viewList && r.done) n++;
        if (n > 0) {
            std::wstring a = std::to_wstring(n) + L" Completed  \u00B7  ";
            std::wstring b = g_showCompleted ? L"Hide" : L"Show";
            float x = (float)(SB + S(24)), y = (float)S(76);
            float aw = MeasureW(g, a, fSub.get()), bw = MeasureW(g, b, fSub.get());
            Text(g, a, fSub.get(), g_th.sub, x, y, aw + 4, (float)S(22));
            Text(g, b, fSub.get(), kBlue, x + aw, y, bw + 4, (float)S(22));
            g_linkRect = MkRect((int)x, (int)y, (int)(x + aw + bw + 4), (int)y + S(22));
        }
    }
    g_drawAlpha = 255;

    // rows
    const int top = RowsTop();
    G::RectF rowsClip((float)SB, (float)top, (float)(W - SB), (float)(H - top));
    g.SetClip(rowsClip, G::CombineModeReplace);
    for (const auto& row : g_rows) {
        if (row.h <= 0) continue;
        int ry = RowScreenY(row) + yoff;
        if (ry + row.h < top || ry > H) continue;
        const Reminder* r = g_store.Find(row.id);
        if (!r) continue;
        ReminderList* l = g_store.FindList(r->listId);
        COLORREF lc = l ? l->color : RGB(142, 142, 147);
        bool editing = (g_editMode == EM_REMINDER && g_editId == row.id);

        g_drawAlpha = (int)(255 * vp * row.alpha);
        bool collapsing = row.alpha < 0.999f;
        if (collapsing)
            g.SetClip(G::RectF((float)SB, (float)ry, (float)(W - SB), (float)row.h), G::CombineModeIntersect);

        if (row.id == g_selected && !editing)
            FillRR(g, g_th.sel, (float)(SB + S(10)), (float)(ry + S(2)), (float)(W - SB - S(20)), (float)(row.h - S(4)), (float)S(8));

        // checkbox circle (animated fill)
        float cr = (float)S(11), cx = (float)(SB + S(24)) + cr, cy = (float)(ry + S(22));
        float fill = r->done ? 1.f : 0.f;
        auto ci = g_checkT0.find(row.id);
        if (ci != g_checkT0.end()) {
            float p = Ease((float)(now - ci->second) / 220.0f);
            fill = r->done ? p : 1.0f - p;
        }
        {
            G::Pen rp(Col(lc), Sf(1.8f));
            g.DrawEllipse(&rp, cx - cr + 1, cy - cr + 1, cr * 2 - 2, cr * 2 - 2);
        }
        if (fill > 0.01f) {
            float fr = cr * fill;
            G::SolidBrush b(Col(lc));
            g.FillEllipse(&b, cx - fr, cy - fr, fr * 2, fr * 2);
            G::Pen cp(Col(RGB(255, 255, 255), (BYTE)(255 * fill)), Sf(2.0f));
            cp.SetStartCap(G::LineCapRound);
            cp.SetEndCap(G::LineCapRound);
            cp.SetLineJoin(G::LineJoinRound);
            G::PointF pts[3] = { G::PointF(cx - cr * 0.4f, cy), G::PointF(cx - cr * 0.1f, cy + cr * 0.32f), G::PointF(cx + cr * 0.45f, cy - cr * 0.32f) };
            g.DrawLines(&cp, pts, 3);
        }

        // title
        float tx = (float)(SB + S(58));
        float tw = (float)(W - SB - S(58) - S(100));
        if (!editing) {
            float px = 0;
            if (r->priority > 0) {
                std::wstring pre(r->priority, L'!');
                pre += L" ";
                px = MeasureW(g, pre, fRow.get());
                Text(g, pre, fRow.get(), lc, tx, (float)(ry + S(8)), px + 4, (float)S(28));
            }
            Text(g, r->title, fRow.get(), r->done ? g_th.sub : g_th.text, tx + px, (float)(ry + S(8)), tw - px, (float)S(28));
        }

        // sub lines
        for (size_t i = 0; i < row.lines.size(); i++)
            Text(g, row.lines[i].text, fSub.get(), row.lines[i].color, tx, (float)(ry + S(34) + (int)i * S(18)), tw, (float)S(18));

        // flag + info button (fades in on hover)
        float infoX = (float)(W - S(24) - S(22));
        if (r->flagged)
            DrawFlagShape(g, infoX - S(20), cy, (float)S(7), kOrange, Sf(1.5f));
        float ia = std::max(HoverAmt(HK_ROW + row.id), row.id == g_selected ? 1.f : 0.f);
        if (ia > 0.01f) {
            int save = g_drawAlpha;
            g_drawAlpha = (int)(save * ia);
            G::Pen ip(Col(kBlue), Sf(1.6f));
            g.DrawEllipse(&ip, infoX, (float)(ry + S(11)), (float)S(22), (float)S(22));
            Text(g, L"i", fSmallB.get(), kBlue, infoX, (float)(ry + S(11)), (float)S(22), (float)S(22),
                 G::StringAlignmentCenter, G::StringAlignmentCenter);
            g_drawAlpha = save;
        }

        // separator
        G::Pen sp(Col(g_th.sep), 1.0f);
        g.DrawLine(&sp, tx, (float)(ry + row.h - 1), (float)(W - S(24)), (float)(ry + row.h - 1));

        if (collapsing) g.SetClip(rowsClip, G::CombineModeReplace);
    }

    // "New Reminder" row
    g_drawAlpha = (int)(255 * vp);
    if (ShowNewRow()) {
        int ny = RowsTop() - g_scrollY + g_contentH + yoff;
        if (ny < H && ny + S(44) > top) {
            G::Pen dp(Col(g_th.sub), Sf(1.4f));
            dp.SetDashStyle(G::DashStyleDot);
            g.DrawEllipse(&dp, (float)(SB + S(24)), (float)(ny + S(11)), (float)S(22), (float)S(22));
            Text(g, L"New Reminder", fRow.get(), g_th.sub, (float)(SB + S(58)), (float)(ny + S(8)),
                 (float)(W - SB - S(100)), (float)S(28));
        }
    }
    g_drawAlpha = 255;

    // overlay scrollbar (fades out like macOS)
    int mx = MaxScroll();
    if (mx > 0) {
        float since = (float)(now - g_lastScrollT);
        float a = since < 700 ? 1.0f : (since < 1000 ? 1.0f - (since - 700) / 300.0f : 0.0f);
        if (a > 0.01f) {
            float track = (float)(H - top - S(10));
            float vis = (float)(H - top);
            float thumb = std::max((float)S(32), track * vis / (vis + mx));
            float ty = top + S(5) + (track - thumb) * ((float)g_scrollY / (float)mx);
            FillRR(g, g_th.dark ? RGB(255, 255, 255) : RGB(0, 0, 0), (float)(W - S(10)), ty, (float)S(5), thumb, Sf(2.5f),
                   (BYTE)(95 * a));
        }
    }
    g.ResetClip();
}

static void OnPaint(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(hwnd, &ps);
    RECT rc;
    GetClientRect(hwnd, &rc);
    int W = rc.right, H = rc.bottom;
    if (W > 0 && H > 0) {
        HDC mdc = CreateCompatibleDC(hdc);
        HBITMAP bmp = CreateCompatibleBitmap(hdc, W, H);
        HGDIOBJ old = SelectObject(mdc, bmp);
        {
            G::Graphics g(mdc);
            g.SetSmoothingMode(G::SmoothingModeAntiAlias);
            g.SetTextRenderingHint(G::TextRenderingHintClearTypeGridFit);
            g_drawAlpha = 255;
            { G::SolidBrush b(Col(g_th.bg)); g.FillRectangle(&b, 0, 0, W, H); }
            DrawSidebar(g, W, H);
            DrawMain(g, W, H);
            { G::Pen sp(Col(g_th.sep), 1.0f);
              g.DrawLine(&sp, (float)SBW(), 0.0f, (float)SBW(), (float)H); }
            if (kSquircleWindow && !IsZoomed(hwnd)) {      // soft anti-aliased edge over the clipped region
                std::vector<G::PointF> pts;
                Squircle(pts, (float)(W - 1), (float)(H - 1), (float)S(18));
                g.TranslateTransform(0.5f, 0.5f);
                G::GraphicsPath gp;
                gp.AddPolygon(pts.data(), (int)pts.size());
                G::Pen bp(Col(g_th.dark ? RGB(255, 255, 255) : RGB(0, 0, 0), g_th.dark ? 46 : 40), 1.0f);
                g.DrawPath(&bp, &gp);
                g.ResetTransform();
            }
        }
        BitBlt(hdc, 0, 0, W, H, mdc, 0, 0, SRCCOPY);
        SelectObject(mdc, old);
        DeleteObject(bmp);
        DeleteDC(mdc);
    }
    EndPaint(hwnd, &ps);
}

// Window shape: squircle region (or Windows 11 rounded corners)
static void ApplyWindowShape(HWND hwnd) {
    if (!kSquircleWindow) return;
    if (IsZoomed(hwnd) || IsIconic(hwnd)) { SetWindowRgn(hwnd, nullptr, TRUE); return; }
    RECT rc;
    GetWindowRect(hwnd, &rc);
    int W = rc.right - rc.left, H = rc.bottom - rc.top;
    std::vector<G::PointF> pf;
    Squircle(pf, (float)W, (float)H, (float)S(18));
    std::vector<POINT> pts;
    for (const auto& p : pf) { POINT q = { (LONG)lroundf(p.X), (LONG)lroundf(p.Y) }; pts.push_back(q); }
    HRGN rgn = CreatePolygonRgn(pts.data(), (int)pts.size(), WINDING);
    SetWindowRgn(hwnd, rgn, TRUE);        // the system owns rgn after this call
}

// ============================================================================
// Inline editing
// ============================================================================
static LRESULT CALLBACK EditProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR gen) {
    switch (m) {
    case WM_KEYDOWN:
        if (w == VK_RETURN) { PostMessageW(g_hwnd, WM_COMMIT_EDIT, (WPARAM)gen, 1); return 0; }
        if (w == VK_ESCAPE) { PostMessageW(g_hwnd, WM_CANCEL_EDIT, (WPARAM)gen, 0); return 0; }
        break;
    case WM_CHAR:
        if (w == VK_RETURN || w == VK_ESCAPE) return 0;
        break;
    case WM_KILLFOCUS:
        PostMessageW(g_hwnd, WM_COMMIT_EDIT, (WPARAM)gen, 0);
        break;
    case WM_NCDESTROY:
        RemoveWindowSubclass(h, EditProc, id);
        break;
    }
    return DefSubclassProc(h, m, w, l);
}

static LRESULT CALLBACK SearchProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR) {
    if (m == WM_KEYDOWN && (w == VK_ESCAPE || w == VK_RETURN)) {
        if (w == VK_ESCAPE) SetWindowTextW(h, L"");
        SetFocus(g_hwnd);
        return 0;
    }
    if (m == WM_CHAR && (w == VK_RETURN || w == VK_ESCAPE)) return 0;
    if (m == WM_NCDESTROY) RemoveWindowSubclass(h, SearchProc, id);
    return DefSubclassProc(h, m, w, l);
}

static void PositionEdit() {
    if (!g_edit) return;
    int W = ClientW();
    if (g_editMode == EM_REMINDER) {
        for (const auto& r : g_rows) {
            if (r.id != g_editId) continue;
            int ry = RowScreenY(r);
            int x = SBW() + S(58);
            int w = W - S(100) - x;
            MoveWindow(g_edit, x, ry + S(11), max(w, S(40)), S(22), TRUE);
            return;
        }
    } else if (g_editMode == EM_LIST) {
        int idx = g_store.ListIndex(g_editId);
        if (idx < 0) return;
        RECT r = ListRowRect(idx);
        MoveWindow(g_edit, r.left + S(54), r.top + S(8), r.right - r.left - S(54) - S(16), S(22), TRUE);
    }
}

static void StartEdit(EditMode mode, int id, const std::wstring& text) {
    if (g_editMode != EM_NONE) CommitEdit(false);
    g_editMode = mode;
    g_editId = id;
    ++g_editGen;
    g_edit = CreateWindowExW(0, L"EDIT", text.c_str(), WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                             0, 0, 10, 10, g_hwnd, (HMENU)(INT_PTR)IDC_EDIT, g_inst, nullptr);
    SendMessageW(g_edit, WM_SETFONT, (WPARAM)g_hfEdit, TRUE);
    SendMessageW(g_edit, EM_LIMITTEXT, 500, 0);
    SetWindowSubclass(g_edit, EditProc, 1, (DWORD_PTR)g_editGen);
    PositionEdit();
    SetFocus(g_edit);
    SendMessageW(g_edit, EM_SETSEL, 0, -1);
    InvalidateRect(g_hwnd, nullptr, FALSE);
}

static void CommitEdit(bool createNext) {
    if (g_editMode == EM_NONE || !g_edit) return;
    std::wstring text = Trim(GetText(g_edit));
    EditMode mode = g_editMode;
    int id = g_editId;
    HWND e = g_edit;
    g_editMode = EM_NONE;
    g_editId = 0;
    g_edit = nullptr;
    DestroyWindow(e);

    bool keepGoing = false;
    if (mode == EM_REMINDER) {
        Reminder* r = g_store.Find(id);
        if (r) {
            if (text.empty()) {
                g_store.DeleteReminder(id);
                if (g_selected == id) g_selected = 0;
            } else {
                r->title = text;
                keepGoing = createNext;
            }
        }
    } else if (mode == EM_LIST) {
        ReminderList* l = g_store.FindList(id);
        if (l && !text.empty()) l->name = text;
    }
    Refresh(true);
    if (keepGoing) NewReminder();
}

static void CancelEdit() {
    if (g_editMode == EM_NONE || !g_edit) return;
    EditMode mode = g_editMode;
    int id = g_editId;
    HWND e = g_edit;
    g_editMode = EM_NONE;
    g_editId = 0;
    g_edit = nullptr;
    DestroyWindow(e);
    if (mode == EM_REMINDER) {
        Reminder* r = g_store.Find(id);
        if (r && r->title.empty()) {
            g_store.DeleteReminder(id);
            if (g_selected == id) g_selected = 0;
        }
    }
    Refresh(true);
}

// ============================================================================
// Actions
// ============================================================================
static void SetView(ViewKind k, int listId) {
    if (g_editMode != EM_NONE) CommitEdit(false);
    g_view = k;
    if (k == V_LIST) g_viewList = listId;
    g_scrollY = g_scrollTarget = 0;
    g_selected = 0;
    g_linger.clear();
    g_viewT0 = Now();
    if (!g_query.empty()) SetWindowTextW(g_search, L"");   // EN_CHANGE clears the query
    Refresh(false);
    StartAnim();
}

static void NewReminder() {
    if (g_editMode != EM_NONE) CommitEdit(false);
    if (!g_query.empty() || g_view == V_COMPLETED || g_store.lists.empty()) return;
    int listId = (g_view == V_LIST) ? g_viewList : g_store.lists[0].id;
    int id = g_store.AddReminder(listId);
    Reminder* r = g_store.Find(id);
    SYSTEMTIME n;
    GetLocalTime(&n);
    if (g_view == V_TODAY || g_view == V_SCHEDULED) {
        r->hasDue = true; r->y = n.wYear; r->m = n.wMonth; r->d = n.wDay;
    }
    if (g_view == V_FLAGGED) r->flagged = true;
    g_selected = id;
    Refresh(false);
    EnsureVisible(id);
    StartEdit(EM_REMINDER, id, L"");
}

static void NewList() {
    if (g_editMode != EM_NONE) CommitEdit(false);
    int id = g_store.AddList(L"New List", kPalette[g_store.lists.size() % 8]);
    SetView(V_LIST, id);
    g_store.Save();
    EnsureListVisible((int)g_store.lists.size() - 1);
    StartEdit(EM_LIST, id, L"New List");
}

// ============================================================================
// macOS-style popup menu (custom drawn, rounded, accent-colored hover, submenus)
// ============================================================================
struct MenuItem {
    std::wstring text;
    int id = 0;
    bool checked = false, disabled = false, sep = false;
    std::vector<MenuItem> sub;
};
static MenuItem MI(const std::wstring& t, int id, bool chk = false, bool dis = false) {
    MenuItem m; m.text = t; m.id = id; m.checked = chk; m.disabled = dis; return m;
}
static MenuItem MSep() { MenuItem m; m.sep = true; return m; }
static MenuItem MSub(const std::wstring& t, const std::vector<MenuItem>& sub) {
    MenuItem m; m.text = t; m.sub = sub; return m;
}

struct MenuLevel {
    HWND hwnd = nullptr;
    const std::vector<MenuItem>* items = nullptr;
    std::vector<int> tops;
    int w = 0, h = 0;
    int hover = -1;
    bool tracking = false;
};
static std::vector<std::unique_ptr<MenuLevel>> g_menus;
static int g_menuResult = 0;
static bool g_menuDone = false;

static int ItemH(const MenuItem& m) { return m.sep ? S(11) : S(26); }

static void MeasureLevel(MenuLevel& lv) {
    lv.tops.clear();
    int y = S(6);
    float maxw = 0;
    HDC sdc = GetDC(nullptr);
    {
        G::Graphics g(sdc);
        for (const auto& it : *lv.items) {
            lv.tops.push_back(y);
            y += ItemH(it);
            if (!it.sep) maxw = std::max(maxw, MeasureW(g, it.text, fMenu.get()));
        }
    }
    ReleaseDC(nullptr, sdc);
    lv.h = y + S(6);
    lv.w = std::max(S(190), (int)maxw + S(30) + S(34));
}

static int LevelIndex(const MenuLevel* lv) {
    for (size_t i = 0; i < g_menus.size(); i++) if (g_menus[i].get() == lv) return (int)i;
    return -1;
}
static bool IsMenuWnd(HWND h) {
    for (const auto& m : g_menus) if (m->hwnd == h) return true;
    return false;
}
static int ItemAtY(const MenuLevel* lv, int y) {
    for (size_t i = 0; i < lv->items->size(); i++) {
        const MenuItem& it = (*lv->items)[i];
        if (it.sep) continue;
        if (y >= lv->tops[i] && y < lv->tops[i] + ItemH(it)) return (int)i;
    }
    return -1;
}
static void CloseAbove(int li) {
    while ((int)g_menus.size() > li + 1) {
        DestroyWindow(g_menus.back()->hwnd);
        g_menus.pop_back();
    }
}

static void PaintMenu(HWND hw, MenuLevel* lv) {
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(hw, &ps);
    int W = lv->w, H = lv->h;
    HDC mdc = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, W, H);
    HGDIOBJ old = SelectObject(mdc, bmp);
    {
        G::Graphics g(mdc);
        g.SetSmoothingMode(G::SmoothingModeAntiAlias);
        g.SetTextRenderingHint(G::TextRenderingHintClearTypeGridFit);
        g_drawAlpha = 255;
        COLORREF bg = g_th.dark ? RGB(46, 46, 48) : RGB(250, 250, 252);
        COLORREF fg = g_th.dark ? RGB(255, 255, 255) : RGB(28, 28, 30);
        COLORREF dis = g_th.dark ? RGB(110, 110, 114) : RGB(170, 170, 175);
        { G::SolidBrush b(Col(bg)); g.FillRectangle(&b, 0, 0, W, H); }
        for (size_t i = 0; i < lv->items->size(); i++) {
            const MenuItem& it = (*lv->items)[i];
            float y = (float)lv->tops[i];
            if (it.sep) {
                G::Pen sp(Col(g_th.dark ? RGB(80, 80, 84) : RGB(220, 220, 225)), 1.0f);
                g.DrawLine(&sp, (float)S(12), y + S(5), (float)(W - S(12)), y + S(5));
                continue;
            }
            bool hot = ((int)i == lv->hover) && !it.disabled;
            if (hot) FillRR(g, kBlue, (float)S(5), y, (float)(W - S(10)), (float)S(26), (float)S(5));
            COLORREF tc = it.disabled ? dis : (hot ? RGB(255, 255, 255) : fg);
            Text(g, it.text, fMenu.get(), tc, (float)S(30), y, (float)(W - S(30) - S(30)), (float)S(26));
            float cy = y + S(13);
            if (it.checked) {
                G::Pen cp(Col(tc), Sf(1.7f));
                cp.SetStartCap(G::LineCapRound);
                cp.SetEndCap(G::LineCapRound);
                cp.SetLineJoin(G::LineJoinRound);
                float cx = (float)S(16);
                G::PointF pts[3] = { G::PointF(cx - S(4), cy), G::PointF(cx - S(1), cy + Sf(3.5f)), G::PointF(cx + S(5), cy - S(4)) };
                g.DrawLines(&cp, pts, 3);
            }
            if (!it.sub.empty()) {
                G::Pen ap(Col(tc), Sf(1.6f));
                ap.SetStartCap(G::LineCapRound);
                ap.SetEndCap(G::LineCapRound);
                float ax = (float)(W - S(16));
                G::PointF pts[3] = { G::PointF(ax - Sf(2.5f), cy - Sf(4.5f)), G::PointF(ax + Sf(2.5f), cy), G::PointF(ax - Sf(2.5f), cy + Sf(4.5f)) };
                g.DrawLines(&ap, pts, 3);
            }
        }
        std::vector<G::PointF> pts;
        Squircle(pts, (float)(W - 1), (float)(H - 1), (float)S(10), 16);
        g.TranslateTransform(0.5f, 0.5f);
        G::GraphicsPath gp;
        gp.AddPolygon(pts.data(), (int)pts.size());
        G::Pen bp(Col(g_th.dark ? RGB(255, 255, 255) : RGB(0, 0, 0), g_th.dark ? 60 : 55), 1.0f);
        g.DrawPath(&bp, &gp);
        g.ResetTransform();
    }
    BitBlt(hdc, 0, 0, W, H, mdc, 0, 0, SRCCOPY);
    SelectObject(mdc, old);
    DeleteObject(bmp);
    DeleteDC(mdc);
    EndPaint(hw, &ps);
}

static MenuLevel* CreateLevel(const std::vector<MenuItem>* items, int x, int y, int altX);

static void OpenSubmenu(int li, int idx) {
    MenuLevel* lv = g_menus[li].get();
    RECT wr;
    GetWindowRect(lv->hwnd, &wr);
    CreateLevel(&(*lv->items)[idx].sub, wr.right - S(4), wr.top + lv->tops[idx] - S(6), wr.left + S(4));
}

static void MenuMouseMove(MenuLevel* lv, int y) {
    int li = LevelIndex(lv);
    if (li < 0) return;
    int idx = ItemAtY(lv, y);
    if (idx == lv->hover) return;
    CloseAbove(li);
    lv->hover = idx;
    if (idx >= 0) {
        const MenuItem& it = (*lv->items)[idx];
        if (!it.sub.empty() && !it.disabled) OpenSubmenu(li, idx);
    }
    InvalidateRect(lv->hwnd, nullptr, FALSE);
}

static void MenuClick(MenuLevel* lv, int y) {
    int li = LevelIndex(lv);
    int idx = ItemAtY(lv, y);
    if (li < 0 || idx < 0) return;
    const MenuItem& it = (*lv->items)[idx];
    if (it.disabled) return;
    if (!it.sub.empty()) {
        if ((int)g_menus.size() == li + 1) OpenSubmenu(li, idx);
        return;
    }
    g_menuResult = it.id;
    g_menuDone = true;
}

static LRESULT CALLBACK MenuProc(HWND hw, UINT m, WPARAM w, LPARAM l) {
    MenuLevel* lv = (MenuLevel*)GetWindowLongPtrW(hw, GWLP_USERDATA);
    switch (m) {
    case WM_NCCREATE:
        SetWindowLongPtrW(hw, GWLP_USERDATA, (LONG_PTR)((CREATESTRUCTW*)l)->lpCreateParams);
        break;
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        if (lv) PaintMenu(hw, lv);
        return 0;
    case WM_MOUSEMOVE:
        if (lv) {
            if (!lv->tracking) {
                TRACKMOUSEEVENT t = { sizeof t, TME_LEAVE, hw, 0 };
                TrackMouseEvent(&t);
                lv->tracking = true;
            }
            MenuMouseMove(lv, GET_Y_LPARAM(l));
        }
        return 0;
    case WM_MOUSELEAVE:
        if (lv) {
            lv->tracking = false;
            int li = LevelIndex(lv);
            if (li >= 0 && li + 1 >= (int)g_menus.size() && lv->hover != -1) {
                lv->hover = -1;
                InvalidateRect(hw, nullptr, FALSE);
            }
        }
        return 0;
    case WM_LBUTTONUP:
        if (lv) MenuClick(lv, GET_Y_LPARAM(l));
        return 0;
    case WM_TIMER: {
        HWND fg = GetForegroundWindow();
        if (fg) {
            DWORD pid = 0;
            GetWindowThreadProcessId(fg, &pid);
            if (pid != GetCurrentProcessId()) g_menuDone = true;
        }
        return 0;
    }
    }
    return DefWindowProcW(hw, m, w, l);
}

static MenuLevel* CreateLevel(const std::vector<MenuItem>* items, int x, int y, int altX) {
    auto lvp = std::make_unique<MenuLevel>();
    MenuLevel* lv = lvp.get();
    lv->items = items;
    MeasureLevel(*lv);

    POINT pt = { x, y };
    MONITORINFO mi = {};
    mi.cbSize = sizeof mi;
    GetMonitorInfoW(MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST), &mi);
    if (x + lv->w > mi.rcWork.right) x = std::max((int)mi.rcWork.left, altX - lv->w);
    if (y + lv->h > mi.rcWork.bottom) y = std::max((int)mi.rcWork.top, (int)mi.rcWork.bottom - lv->h);

    lv->hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_LAYERED,
                               L"RemindersMenu", L"", WS_POPUP, x, y, lv->w, lv->h,
                               g_hwnd, nullptr, g_inst, lv);
    if (!lv->hwnd) return nullptr;
    g_menus.push_back(std::move(lvp));

    std::vector<G::PointF> pf;
    Squircle(pf, (float)lv->w, (float)lv->h, (float)S(10), 16);
    std::vector<POINT> pts;
    for (const auto& p : pf) { POINT q = { (LONG)lroundf(p.X), (LONG)lroundf(p.Y) }; pts.push_back(q); }
    SetWindowRgn(lv->hwnd, CreatePolygonRgn(pts.data(), (int)pts.size(), WINDING), TRUE);

    SetLayeredWindowAttributes(lv->hwnd, 0, 0, LWA_ALPHA);
    ShowWindow(lv->hwnd, SW_SHOWNOACTIVATE);
    UpdateWindow(lv->hwnd);
    for (int a = 70; a < 255; a += 62) {            // quick fade-in
        SetLayeredWindowAttributes(lv->hwnd, 0, (BYTE)a, LWA_ALPHA);
        Sleep(9);
    }
    SetLayeredWindowAttributes(lv->hwnd, 0, 255, LWA_ALPHA);
    return lv;
}

static void MenuKeyNav(int dir) {
    if (g_menus.empty()) return;
    MenuLevel* lv = g_menus.back().get();
    int n = (int)lv->items->size();
    if (n == 0) return;
    int idx = lv->hover >= 0 ? lv->hover : (dir > 0 ? -1 : 0);
    for (int k = 0; k < n; k++) {
        idx = (idx + dir + n) % n;
        const MenuItem& it = (*lv->items)[idx];
        if (!it.sep && !it.disabled) { lv->hover = idx; break; }
    }
    InvalidateRect(lv->hwnd, nullptr, FALSE);
}

static void MenuKey(WPARAM key) {
    if (g_menus.empty()) return;
    MenuLevel* lv = g_menus.back().get();
    int li = (int)g_menus.size() - 1;
    switch (key) {
    case VK_ESCAPE: g_menuDone = true; break;
    case VK_DOWN:   MenuKeyNav(1); break;
    case VK_UP:     MenuKeyNav(-1); break;
    case VK_LEFT:
        if (li > 0) { CloseAbove(li - 1); }
        break;
    case VK_RIGHT:
        if (lv->hover >= 0 && !(*lv->items)[lv->hover].sub.empty() && !(*lv->items)[lv->hover].disabled) {
            OpenSubmenu(li, lv->hover);
            MenuKeyNav(1);
        }
        break;
    case VK_RETURN:
        if (lv->hover >= 0) {
            const MenuItem& it = (*lv->items)[lv->hover];
            if (it.disabled) break;
            if (!it.sub.empty()) { OpenSubmenu(li, lv->hover); MenuKeyNav(1); }
            else { g_menuResult = it.id; g_menuDone = true; }
        }
        break;
    }
}

// Shows the menu at a screen point and returns the chosen item id (0 = dismissed).
static int ShowMacMenu(POINT sp, const std::vector<MenuItem>& items) {
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc = {};
        wc.cbSize = sizeof wc;
        wc.lpfnWndProc = MenuProc;
        wc.hInstance = g_inst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = L"RemindersMenu";
        RegisterClassExW(&wc);
        registered = true;
    }
    g_menuResult = 0;
    g_menuDone = false;
    MenuLevel* root = CreateLevel(&items, sp.x, sp.y, sp.x);
    if (!root) return 0;
    SetTimer(root->hwnd, 1, 150, nullptr);

    MSG msg;
    while (!g_menuDone) {
        BOOL got = GetMessageW(&msg, nullptr, 0, 0);
        if (got <= 0) {
            if (got == 0) PostQuitMessage((int)msg.wParam);
            break;
        }
        bool onMenu = IsMenuWnd(msg.hwnd);
        switch (msg.message) {
        case WM_LBUTTONDOWN: case WM_RBUTTONDOWN: case WM_MBUTTONDOWN: case WM_LBUTTONDBLCLK:
        case WM_NCLBUTTONDOWN: case WM_NCRBUTTONDOWN:
            if (!onMenu) { g_menuDone = true; continue; }       // click outside dismisses, click is swallowed
            break;
        case WM_LBUTTONUP: case WM_RBUTTONUP: case WM_MBUTTONUP:
            if (!onMenu) continue;
            break;
        case WM_MOUSEWHEEL:
            continue;
        case WM_KEYDOWN: case WM_SYSKEYDOWN:
            MenuKey(msg.wParam);
            continue;
        case WM_KEYUP: case WM_SYSKEYUP: case WM_CHAR:
            continue;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    KillTimer(root->hwnd, 1);
    CloseAbove(-1);
    g_menus.clear();
    return g_menuResult;
}

// ============================================================================
// Details popover -- custom drawn, macOS Reminders "Details" look (cards, switches, inline calendar,
// segmented time field, segmented priority). No stock Win32 controls except the two borderless text edits.
// ============================================================================
namespace pop {
enum { H_SWDATE = 1, H_SWTIME, H_SWFLAG, H_PREV, H_NEXT, H_TODAY, H_UP, H_DN, H_LIST,
       H_SEG = 10, H_PRI = 20, H_DAY = 100, H_OK = 200, H_CANCEL = 201 };
}
struct DetailsCtx {
    Reminder* r = nullptr;
    bool accepted = false, closed = false;
    HWND hw = nullptr, title = nullptr, notes = nullptr;
    HFONT fTitleEdit = nullptr;
    HBRUSH brCard = nullptr;
    std::vector<int> listIds;
    // state
    bool dateOn = false, timeOn = false, flag = false, h24 = false;
    int y = 0, m = 1, d = 1, vy = 0, vm = 1, hh = 9, mm = 0, pri = 0, listIdx = 0, seg = -1;
    std::wstring digits;
    float sw[3] = { 0, 0, 0 };
    int hot = -1, rep = 0;          // rep: stepper button being held (auto-repeat)
    bool tracking = false;
    // layout
    int W = 0, H = 0;
    RECT card1, card2, card3, calR, cells0;
    int cellW = 0, cellH = 0, calRows = 0, firstDow = 0, dim = 0;
    std::vector<std::pair<RECT, int>> hits;
    RECT rTitle, rNotes, rDateRow, rTimeRow, rFlagRow, rPriRow, rListRow, rSwitch[3], rPill, rCalHead;
};

static int DaysIn(int y, int m) {
    static const int dm[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if (m == 2 && ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0)) return 29;
    return dm[(m - 1) % 12];
}
static int DowOf(int y, int m, int d) { return ((DaysFromCivil(y, m, d) % 7) + 7 + 4) % 7; }   // 0 = Sunday
static bool LocaleIs24h() {
    wchar_t b[8] = {};
    GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_ITIME, b, 8);
    return b[0] == L'1';
}
static int NSeg(const DetailsCtx* c) { return c->h24 ? 2 : 3; }

static void PopLayout(DetailsCtx* c) {
    c->hits.clear();
    const int pad = S(16), cp = S(14);
    c->W = S(360);
    int cw = c->W - 2 * pad, y = pad;
    auto add = [&](RECT r, int id) { c->hits.push_back({ r, id }); };

    // card 1: title + notes
    c->card1 = MkRect(pad, y, pad + cw, y + S(132));
    c->rTitle = MkRect(pad + cp, y + S(8), pad + cw - cp, y + S(38));
    c->rNotes = MkRect(pad + cp, y + S(46), pad + cw - cp, y + S(124));
    y = c->card1.bottom + S(14);

    // card 2: date (+calendar) + time
    int top2 = y;
    int dateH = c->dateOn ? S(58) : S(46);
    c->rDateRow = MkRect(pad, y, pad + cw, y + dateH);
    c->rSwitch[0] = MkRect(pad + cw - cp - S(40), y + dateH / 2 - S(12), pad + cw - cp, y + dateH / 2 + S(12));
    add(c->rSwitch[0], pop::H_SWDATE);
    y += dateH;
    if (c->dateOn) {
        c->firstDow = DowOf(c->vy, c->vm, 1);
        c->dim = DaysIn(c->vy, c->vm);
        c->calRows = (c->firstDow + c->dim + 6) / 7;
        c->cellW = (cw - 2 * S(10)) / 7;
        c->cellH = S(34);
        int hx = pad + S(10);
        c->rCalHead = MkRect(hx, y + S(2), pad + cw - S(10), y + S(34));
        // prev / today / next buttons at the right of the month header
        int bx = pad + cw - S(10);
        add(MkRect(bx - S(28), y + S(4), bx, y + S(32)), pop::H_NEXT);
        add(MkRect(bx - S(54), y + S(4), bx - S(28), y + S(32)), pop::H_TODAY);
        add(MkRect(bx - S(84), y + S(4), bx - S(56), y + S(32)), pop::H_PREV);
        int gy = y + S(34) + S(20);
        c->cells0 = MkRect(hx, gy, hx + c->cellW, gy + c->cellH);
        for (int i = 0; i < c->dim; i++) {
            int cell = c->firstDow + i, col = cell % 7, row = cell / 7;
            add(MkRect(hx + col * c->cellW, gy + row * c->cellH, hx + (col + 1) * c->cellW, gy + (row + 1) * c->cellH),
                pop::H_DAY + i);
        }
        y = gy + c->calRows * c->cellH + S(8);
    }
    c->rTimeRow = MkRect(pad, y, pad + cw, y + S(46));
    c->rSwitch[1] = MkRect(pad + cw - cp - S(40), y + S(11), pad + cw - cp, y + S(35));
    add(c->rSwitch[1], pop::H_SWTIME);
    if (c->timeOn) {
        int ns = NSeg(c);
        int sw = S(34), pw = ns == 3 ? S(34) + S(34) + S(36) + S(20) : S(34) + S(34) + S(14) + S(20);
        int px = c->rSwitch[1].left - S(14) - S(20) - pw;       // stepper sits to the right of the pill
        c->rPill = MkRect(px, y + S(9), px + pw, y + S(37));
        int sx = px + S(6);
        int ws[3] = { sw, sw, S(38) };
        for (int i = 0; i < ns; i++) {
            RECT r = MkRect(sx, c->rPill.top + S(3), sx + ws[i] - (i < 2 ? S(2) : 0), c->rPill.bottom - S(3));
            add(r, pop::H_SEG + i);
            sx += ws[i] + (i == 0 ? S(8) : (i == 1 && ns == 3 ? S(2) : 0));
        }
        int stx = c->rPill.right + S(6);
        add(MkRect(stx, y + S(7), stx + S(18), y + S(23)), pop::H_UP);
        add(MkRect(stx, y + S(23), stx + S(18), y + S(39)), pop::H_DN);
    }
    y += S(46);
    c->card2 = MkRect(pad, top2, pad + cw, y);
    y += S(14);

    // card 3: flag / priority / list
    int top3 = y;
    c->rFlagRow = MkRect(pad, y, pad + cw, y + S(46));
    c->rSwitch[2] = MkRect(pad + cw - cp - S(40), y + S(11), pad + cw - cp, y + S(35));
    add(c->rSwitch[2], pop::H_SWFLAG);
    y += S(46);
    c->rPriRow = MkRect(pad, y, pad + cw, y + S(46));
    {
        int sw = S(48), x0 = pad + cw - cp - 4 * sw;
        for (int i = 0; i < 4; i++) add(MkRect(x0 + i * sw, y + S(9), x0 + (i + 1) * sw, y + S(37)), pop::H_PRI + i);
    }
    y += S(46);
    c->rListRow = MkRect(pad, y, pad + cw, y + S(46));
    add(MkRect(pad + cw - cp - S(190), y + S(8), pad + cw - cp, y + S(38)), pop::H_LIST);
    y += S(46);
    c->card3 = MkRect(pad, top3, pad + cw, y);
    y += S(16);

    add(MkRect(pad + cw - S(96) - S(88) - S(8), y, pad + cw - S(96) - S(8), y + S(30)), pop::H_CANCEL);
    add(MkRect(pad + cw - S(96), y, pad + cw, y + S(30)), pop::H_OK);
    y += S(30) + pad;
    c->H = y;
}

static int PopHit(DetailsCtx* c, int x, int y) {
    POINT p = { x, y };
    for (int i = (int)c->hits.size() - 1; i >= 0; i--) if (PtInRect(&c->hits[i].first, p)) return c->hits[i].second;
    return -1;
}

static void PopApplySize(DetailsCtx* c) {
    PopLayout(c);
    RECT rc;
    GetWindowRect(c->hw, &rc);
    SetWindowPos(c->hw, nullptr, rc.left, rc.top, c->W, c->H, SWP_NOZORDER | SWP_NOACTIVATE);
    std::vector<G::PointF> pf;
    Squircle(pf, (float)c->W, (float)c->H, (float)S(14), 16);
    std::vector<POINT> pts;
    for (const auto& p : pf) { POINT q = { (LONG)lroundf(p.X), (LONG)lroundf(p.Y) }; pts.push_back(q); }
    SetWindowRgn(c->hw, CreatePolygonRgn(pts.data(), (int)pts.size(), WINDING), TRUE);
    // text edits follow the layout
    MoveWindow(c->title, c->rTitle.left, c->rTitle.top + S(3), c->rTitle.right - c->rTitle.left, S(24), TRUE);
    MoveWindow(c->notes, c->rNotes.left, c->rNotes.top, c->rNotes.right - c->rNotes.left, c->rNotes.bottom - c->rNotes.top, TRUE);
    InvalidateRect(c->hw, nullptr, FALSE);
}

static std::wstring PopDateText(const DetailsCtx* c) {
    SYSTEMTIME st = MakeST(c->y, c->m, c->d);
    wchar_t b[64] = {};
    GetDateFormatW(LOCALE_USER_DEFAULT, 0, &st, L"dddd, MMMM d, yyyy", b, 64);
    return b;
}

static void PopSwitch(G::Graphics& g, const RECT& r, float t) {
    float x = (float)r.left, y = (float)r.top, w = (float)(r.right - r.left), h = (float)(r.bottom - r.top);
    COLORREF off = g_th.dark ? RGB(88, 88, 92) : RGB(209, 209, 214);
    FillRR(g, Mix(off, kBlue, t), x, y, w, h, h / 2);
    float k = h - S(4), kx = x + S(2) + t * (w - k - S(4));
    { G::SolidBrush sh(G::Color(40, 0, 0, 0)); g.FillEllipse(&sh, kx, y + S(2) + 1.0f, k, k); }
    G::SolidBrush b(Col(RGB(255, 255, 255)));
    g.FillEllipse(&b, kx, y + S(2), k, k);
}

static void PopTimeParts(const DetailsCtx* c, std::wstring out[3]) {
    wchar_t b[8];
    int h = c->h24 ? c->hh : (c->hh % 12 == 0 ? 12 : c->hh % 12);
    swprintf(b, 8, c->h24 ? L"%02d" : L"%d", h); out[0] = b;
    swprintf(b, 8, L"%02d", c->mm); out[1] = b;
    out[2] = c->hh >= 12 ? L"PM" : L"AM";
}

static void PopPaint(DetailsCtx* c) {
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(c->hw, &ps);
    HDC mdc = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, c->W, c->H);
    HGDIOBJ old = SelectObject(mdc, bmp);
    {
        G::Graphics g(mdc);
        g.SetSmoothingMode(G::SmoothingModeAntiAlias);
        g.SetTextRenderingHint(G::TextRenderingHintClearTypeGridFit);
        g_drawAlpha = 255;
        const bool dk = g_th.dark;
        COLORREF winBg = dk ? RGB(36, 36, 38) : RGB(236, 236, 240);
        COLORREF card = dk ? RGB(58, 58, 60) : RGB(255, 255, 255);
        COLORREF line = dk ? RGB(78, 78, 82) : RGB(226, 226, 231);
        COLORREF txt = g_th.text, sub = g_th.sub;
        { G::SolidBrush b(Col(winBg)); g.FillRectangle(&b, 0, 0, c->W, c->H); }
        auto drawCard = [&](const RECT& r) {
            FillRR(g, card, (float)r.left, (float)r.top, (float)(r.right - r.left), (float)(r.bottom - r.top), (float)S(10));
        };
        auto hair = [&](int x0, int x1, int y) { G::Pen p(Col(line), 1.0f); g.DrawLine(&p, (float)x0, (float)y, (float)x1, (float)y); };
        drawCard(c->card1); drawCard(c->card2); drawCard(c->card3);
        if (!dk) {   // faint card outline for light mode
            for (const RECT* r : { &c->card1, &c->card2, &c->card3 })
                StrokeRR(g, RGB(220, 220, 226), 1.0f, (float)r->left + .5f, (float)r->top + .5f, (float)(r->right - r->left) - 1, (float)(r->bottom - r->top) - 1, (float)S(10));
        }
        const int pad = S(16), cp = S(14);
        hair(c->card1.left + cp, c->card1.right, c->rTitle.bottom + S(4));

        // ---- date row
        {
            RECT r = c->rDateRow;
            float ic = (float)S(26);
            FillRR(g, kRed, (float)r.left + cp, (float)(r.top + (r.bottom - r.top) / 2) - ic / 2, ic, ic, (float)S(6));
            DrawGlyph(g, GL_SCHED, (float)r.left + cp + ic / 2, (float)(r.top + (r.bottom - r.top) / 2), ic * 0.42f);
            float tx = (float)r.left + cp + ic + S(10);
            if (c->dateOn) {
                Text(g, L"Date", fMenu.get(), txt, tx, (float)r.top + S(8), (float)S(200), (float)S(22));
                Text(g, PopDateText(c), fSub.get(), kBlue, tx, (float)r.top + S(29), (float)S(220), (float)S(18));
            } else Text(g, L"Date", fMenu.get(), txt, tx, (float)r.top, (float)S(200), (float)(r.bottom - r.top));
            PopSwitch(g, c->rSwitch[0], c->sw[0]);
        }
        // ---- calendar
        if (c->dateOn) {
            hair(c->card2.left + cp, c->card2.right, c->rDateRow.bottom);
            static const wchar_t* mn[12] = { L"January", L"February", L"March", L"April", L"May", L"June", L"July",
                                             L"August", L"September", L"October", L"November", L"December" };
            wchar_t hd[48];
            swprintf(hd, 48, L"%s %d", mn[c->vm - 1], c->vy);
            Text(g, hd, fSmallB.get(), txt, (float)c->rCalHead.left + S(4), (float)c->rCalHead.top, (float)S(170), (float)(c->rCalHead.bottom - c->rCalHead.top));
            const wchar_t* dn[7] = { L"S", L"M", L"T", L"W", L"T", L"F", L"S" };
            for (int i = 0; i < 7; i++)
                Text(g, dn[i], fSub.get(), sub, (float)(c->cells0.left + i * c->cellW), (float)(c->cells0.top - S(20)), (float)c->cellW, (float)S(18),
                     G::StringAlignmentCenter);
            // header buttons
            for (auto& h : c->hits) {
                if (h.second != pop::H_PREV && h.second != pop::H_NEXT && h.second != pop::H_TODAY) continue;
                const RECT& r = h.first;
                if (c->hot == h.second) FillRR(g, dk ? RGB(78, 78, 82) : RGB(238, 238, 243), (float)r.left, (float)r.top, (float)(r.right - r.left), (float)(r.bottom - r.top), (float)S(6));
                float cx = (r.left + r.right) / 2.0f, cy = (r.top + r.bottom) / 2.0f;
                G::Pen p(Col(kBlue), Sf(1.8f));
                p.SetLineJoin(G::LineJoinRound); p.SetStartCap(G::LineCapRound); p.SetEndCap(G::LineCapRound);
                if (h.second == pop::H_TODAY) { G::SolidBrush b(Col(kBlue)); g.FillEllipse(&b, cx - S(4), cy - S(4), (float)S(8), (float)S(8)); }
                else {
                    float s = h.second == pop::H_PREV ? -1.f : 1.f;
                    g.DrawLine(&p, cx - s * S(2), cy - S(5), cx + s * S(2.5f), cy);
                    g.DrawLine(&p, cx + s * S(2.5f), cy, cx - s * S(2), cy + S(5));
                }
            }
            SYSTEMTIME now; GetLocalTime(&now);
            for (int i = 0; i < c->dim; i++) {
                int cell = c->firstDow + i, col = cell % 7, row = cell / 7;
                float cx = (float)(c->cells0.left + col * c->cellW + c->cellW / 2), cy = (float)(c->cells0.top + row * c->cellH + c->cellH / 2);
                bool sel = c->vy == c->y && c->vm == c->m && i + 1 == c->d;
                bool today = c->vy == now.wYear && c->vm == now.wMonth && i + 1 == now.wDay;
                float rad = (float)S(14);
                if (sel) { G::SolidBrush b(Col(kBlue)); g.FillEllipse(&b, cx - rad, cy - rad, rad * 2, rad * 2); }
                else if (c->hot == pop::H_DAY + i) { G::SolidBrush b(Col(dk ? RGB(78, 78, 82) : RGB(236, 236, 241))); g.FillEllipse(&b, cx - rad, cy - rad, rad * 2, rad * 2); }
                wchar_t nb[4]; swprintf(nb, 4, L"%d", i + 1);
                Text(g, nb, (today && !sel) ? fSmallB.get() : fMenu.get(), sel ? RGB(255, 255, 255) : (today ? kBlue : txt),
                     cx - rad, cy - rad, rad * 2, rad * 2, G::StringAlignmentCenter);
            }
            hair(c->card2.left + cp, c->card2.right, c->rTimeRow.top);
        } else hair(c->card2.left + cp, c->card2.right, c->rTimeRow.top);

        // ---- time row
        {
            RECT r = c->rTimeRow;
            float ic = (float)S(26);
            FillRR(g, kBlue, (float)r.left + cp, (float)(r.top + S(10)), ic, ic, (float)S(6));
            { G::Pen p(Col(RGB(255, 255, 255)), Sf(1.6f)); float cx = r.left + cp + ic / 2, cy = (float)(r.top + S(10)) + ic / 2;
              g.DrawEllipse(&p, cx - ic * .28f, cy - ic * .28f, ic * .56f, ic * .56f);
              g.DrawLine(&p, cx, cy, cx, cy - ic * .18f); g.DrawLine(&p, cx, cy, cx + ic * .14f, cy); }
            Text(g, L"Time", fMenu.get(), txt, (float)r.left + cp + ic + S(10), (float)r.top, (float)S(80), (float)(r.bottom - r.top));
            PopSwitch(g, c->rSwitch[1], c->sw[1]);
            if (c->timeOn) {
                FillRR(g, dk ? RGB(78, 78, 82) : RGB(238, 238, 243), (float)c->rPill.left, (float)c->rPill.top,
                       (float)(c->rPill.right - c->rPill.left), (float)(c->rPill.bottom - c->rPill.top), (float)S(7));
                std::wstring parts[3]; PopTimeParts(c, parts);
                int ns = NSeg(c);
                for (int i = 0; i < ns; i++) {
                    RECT sr = {};
                    for (auto& h : c->hits) if (h.second == pop::H_SEG + i) sr = h.first;
                    bool on = c->seg == i;
                    if (on) FillRR(g, kBlue, (float)sr.left, (float)sr.top, (float)(sr.right - sr.left), (float)(sr.bottom - sr.top), (float)S(5));
                    Text(g, parts[i], fMenu.get(), on ? RGB(255, 255, 255) : txt, (float)sr.left, (float)sr.top, (float)(sr.right - sr.left),
                         (float)(sr.bottom - sr.top), G::StringAlignmentCenter);
                    if (i == 0) Text(g, L":", fMenu.get(), txt, (float)sr.right, (float)sr.top, (float)S(8), (float)(sr.bottom - sr.top), G::StringAlignmentCenter);
                }
                {
                    RECT up = {}, dn = {};
                    for (auto& h : c->hits) { if (h.second == pop::H_UP) up = h.first; if (h.second == pop::H_DN) dn = h.first; }
                    FillRR(g, dk ? RGB(78, 78, 82) : RGB(238, 238, 243), (float)up.left, (float)up.top, (float)(up.right - up.left), (float)(dn.bottom - up.top), (float)S(6));
                    G::Pen dv(Col(dk ? RGB(100, 100, 104) : RGB(214, 214, 220)), 1.0f);
                    g.DrawLine(&dv, (float)up.left + S(3), (float)up.bottom, (float)up.right - S(3), (float)up.bottom);
                }
                for (auto& h : c->hits) {
                    if (h.second != pop::H_UP && h.second != pop::H_DN) continue;
                    const RECT& sr = h.first;
                    float cx = (sr.left + sr.right) / 2.0f, cy = (sr.top + sr.bottom) / 2.0f, s = h.second == pop::H_UP ? -1.f : 1.f;
                    G::Pen p(Col(c->hot == h.second ? kBlue : sub), Sf(1.7f));
                    p.SetStartCap(G::LineCapRound); p.SetEndCap(G::LineCapRound);
                    g.DrawLine(&p, cx - S(4), cy + s * S(1.5f), cx, cy - s * S(1.5f));
                    g.DrawLine(&p, cx, cy - s * S(1.5f), cx + S(4), cy + s * S(1.5f));
                }
            }
        }

        // ---- flag / priority / list
        hair(c->card3.left + cp, c->card3.right, c->rPriRow.top);
        hair(c->card3.left + cp, c->card3.right, c->rListRow.top);
        {
            RECT r = c->rFlagRow; float ic = (float)S(26);
            FillRR(g, kOrange, (float)r.left + cp, (float)(r.top + S(10)), ic, ic, (float)S(6));
            DrawFlagShape(g, r.left + cp + ic / 2, (float)(r.top + S(10)) + ic / 2, ic * 0.5f, RGB(255, 255, 255), Sf(1.6f));
            Text(g, L"Flag", fMenu.get(), txt, (float)r.left + cp + ic + S(10), (float)r.top, (float)S(120), (float)(r.bottom - r.top));
            PopSwitch(g, c->rSwitch[2], c->sw[2]);
            r = c->rPriRow;
            Text(g, L"Priority", fMenu.get(), txt, (float)r.left + cp, (float)r.top, (float)S(100), (float)(r.bottom - r.top));
            const wchar_t* pn[4] = { L"None", L"!", L"!!", L"!!!" };
            RECT first = {}, last = {};
            for (auto& h : c->hits) { if (h.second == pop::H_PRI) first = h.first; if (h.second == pop::H_PRI + 3) last = h.first; }
            FillRR(g, dk ? RGB(78, 78, 82) : RGB(238, 238, 243), (float)first.left, (float)first.top, (float)(last.right - first.left),
                   (float)(first.bottom - first.top), (float)S(7));
            for (int i = 0; i < 4; i++) {
                RECT sr = {}; for (auto& h : c->hits) if (h.second == pop::H_PRI + i) sr = h.first;
                bool on = c->pri == i;
                if (on) FillRR(g, dk ? RGB(110, 110, 116) : RGB(255, 255, 255), (float)sr.left + S(2), (float)sr.top + S(2),
                               (float)(sr.right - sr.left) - S(4), (float)(sr.bottom - sr.top) - S(4), (float)S(5));
                Text(g, pn[i], on ? fSmallB.get() : fSub.get(), on ? txt : sub, (float)sr.left, (float)sr.top, (float)(sr.right - sr.left),
                     (float)(sr.bottom - sr.top), G::StringAlignmentCenter);
            }
            r = c->rListRow;
            Text(g, L"List", fMenu.get(), txt, (float)r.left + cp, (float)r.top, (float)S(100), (float)(r.bottom - r.top));
            RECT pr = {}; for (auto& h : c->hits) if (h.second == pop::H_LIST) pr = h.first;
            if (c->hot == pop::H_LIST) FillRR(g, dk ? RGB(78, 78, 82) : RGB(238, 238, 243), (float)pr.left, (float)pr.top, (float)(pr.right - pr.left), (float)(pr.bottom - pr.top), (float)S(7));
            if (c->listIdx >= 0 && c->listIdx < (int)g_store.lists.size()) {
                const ReminderList& li = g_store.lists[c->listIdx];
                float dy = (float)(pr.top + pr.bottom) / 2;
                { G::SolidBrush b(Col(li.color)); g.FillEllipse(&b, (float)pr.right - S(190) + S(18), dy - S(5), (float)S(10), (float)S(10)); }
                Text(g, li.name, fMenu.get(), txt, (float)pr.left + S(34), (float)pr.top, (float)S(122), (float)(pr.bottom - pr.top));
                float cx = (float)pr.right - S(16);
                G::Pen p(Col(sub), Sf(1.6f)); p.SetStartCap(G::LineCapRound); p.SetEndCap(G::LineCapRound);
                g.DrawLine(&p, cx - S(3), dy - S(5), cx, dy - S(8)); g.DrawLine(&p, cx, dy - S(8), cx + S(3), dy - S(5));
                g.DrawLine(&p, cx - S(3), dy + S(5), cx, dy + S(8)); g.DrawLine(&p, cx, dy + S(8), cx + S(3), dy + S(5));
            }
        }

        // ---- buttons
        for (auto& h : c->hits) {
            if (h.second != pop::H_OK && h.second != pop::H_CANCEL) continue;
            const RECT& r = h.first;
            bool ok = h.second == pop::H_OK, hot = c->hot == h.second;
            COLORREF bg = ok ? (hot ? RGB(40, 150, 255) : kBlue) : (dk ? (hot ? RGB(96, 96, 100) : RGB(78, 78, 82)) : (hot ? RGB(246, 246, 249) : RGB(255, 255, 255)));
            FillRR(g, bg, (float)r.left, (float)r.top, (float)(r.right - r.left), (float)(r.bottom - r.top), (float)S(7));
            if (!ok && !dk) StrokeRR(g, RGB(214, 214, 220), 1.0f, (float)r.left + .5f, (float)r.top + .5f, (float)(r.right - r.left) - 1, (float)(r.bottom - r.top) - 1, (float)S(7));
            Text(g, ok ? L"Done" : L"Cancel", ok ? fSmallB.get() : fMenu.get(), ok ? RGB(255, 255, 255) : txt, (float)r.left, (float)r.top,
                 (float)(r.right - r.left), (float)(r.bottom - r.top), G::StringAlignmentCenter);
        }
        StrokeRR(g, dk ? RGB(90, 90, 94) : RGB(200, 200, 206), 1.0f, 0.5f, 0.5f, (float)c->W - 1, (float)c->H - 1, (float)S(14));
    }
    BitBlt(hdc, 0, 0, c->W, c->H, mdc, 0, 0, SRCCOPY);
    SelectObject(mdc, old); DeleteObject(bmp); DeleteDC(mdc);
    EndPaint(c->hw, &ps);
}

static void PopSwitchTo(DetailsCtx* c, int which, bool on) {
    (void)which; (void)on;
    SetTimer(c->hw, 1, 15, nullptr);
}

static void PopAdjust(DetailsCtx* c, int seg, int delta) {
    if (seg == 0) c->hh = c->h24 ? (c->hh + delta + 24) % 24 : ((c->hh % 12 + delta + 12) % 12) + (c->hh >= 12 ? 12 : 0);
    else if (seg == 1) c->mm = (c->mm + delta + 60) % 60;
    else if (seg == 2) c->hh = (c->hh + 12) % 24;
}

static void PopType(DetailsCtx* c, wchar_t ch) {
    if (!c->timeOn || c->seg < 0 || c->seg > 1 || ch < L'0' || ch > L'9') return;
    c->digits += ch;
    int v = _wtoi(c->digits.c_str());
    bool done = c->digits.size() >= 2;
    if (c->seg == 0) {
        int mx = c->h24 ? 23 : 12;
        if (v > mx) { v = ch - L'0'; c->digits = std::wstring(1, ch); }
        done = done || v * 10 > mx;
        if (c->h24) c->hh = v;
        else { int h12 = v % 12; c->hh = h12 + (c->hh >= 12 ? 12 : 0); if (v == 0) done = false; }
    } else {
        if (v > 59) { v = ch - L'0'; c->digits = std::wstring(1, ch); }
        done = done || v > 5;
        c->mm = v;
    }
    if (done) { c->digits.clear(); if (c->seg + 1 < NSeg(c)) c->seg++; }
    InvalidateRect(c->hw, nullptr, FALSE);
}

static void PopClick(DetailsCtx* c, int id) {
    using namespace pop;
    if (id == H_SWDATE) {
        c->dateOn = !c->dateOn;
        if (c->dateOn && c->y == 0) { SYSTEMTIME n; GetLocalTime(&n); c->y = c->vy = n.wYear; c->m = c->vm = n.wMonth; c->d = n.wDay; }
        if (!c->dateOn) c->timeOn = false;
        PopSwitchTo(c, 0, c->dateOn); PopApplySize(c);
    } else if (id == H_SWTIME) {
        c->timeOn = !c->timeOn;
        if (c->timeOn) {
            if (!c->dateOn) { c->dateOn = true; c->sw[0] = 0; }
            if (c->y == 0) { SYSTEMTIME n; GetLocalTime(&n); c->y = c->vy = n.wYear; c->m = c->vm = n.wMonth; c->d = n.wDay; }
            SYSTEMTIME n; GetLocalTime(&n); c->hh = (n.wHour + 1) % 24; c->mm = 0; c->seg = 0; c->digits.clear();
        } else c->seg = -1;
        PopSwitchTo(c, 1, c->timeOn); PopApplySize(c);
    } else if (id == H_SWFLAG) { c->flag = !c->flag; PopSwitchTo(c, 2, c->flag); }
    else if (id == H_PREV) { if (--c->vm < 1) { c->vm = 12; c->vy--; } PopApplySize(c); }
    else if (id == H_NEXT) { if (++c->vm > 12) { c->vm = 1; c->vy++; } PopApplySize(c); }
    else if (id == H_TODAY) { SYSTEMTIME n; GetLocalTime(&n); c->y = c->vy = n.wYear; c->m = c->vm = n.wMonth; c->d = n.wDay; PopApplySize(c); }
    else if (id >= H_DAY && id < H_DAY + 40) { c->y = c->vy; c->m = c->vm; c->d = id - H_DAY + 1; InvalidateRect(c->hw, nullptr, FALSE); }
    else if (id >= H_PRI && id < H_PRI + 4) { c->pri = id - H_PRI; InvalidateRect(c->hw, nullptr, FALSE); }
    else if (id >= H_SEG && id < H_SEG + 3) { c->seg = id - H_SEG; c->digits.clear(); SetFocus(c->hw); InvalidateRect(c->hw, nullptr, FALSE); }
    else if (id == H_UP || id == H_DN) { PopAdjust(c, c->seg < 0 ? 0 : c->seg, id == H_UP ? 1 : -1); InvalidateRect(c->hw, nullptr, FALSE); }
    else if (id == H_LIST) {
        RECT pr = {}; for (auto& h : c->hits) if (h.second == H_LIST) pr = h.first;
        POINT sp = { pr.left, pr.bottom + S(2) }; ClientToScreen(c->hw, &sp);
        std::vector<MenuItem> items;
        for (size_t i = 0; i < g_store.lists.size(); i++) items.push_back(MI(g_store.lists[i].name, 1 + (int)i, (int)i == c->listIdx));
        int res = ShowMacMenu(sp, items);
        if (res > 0) { c->listIdx = res - 1; InvalidateRect(c->hw, nullptr, FALSE); }
    }
    else if (id == H_CANCEL) c->closed = true;
    else if (id == H_OK) {
        Reminder& r = *c->r;
        std::wstring t = Trim(GetText(c->title));
        if (!t.empty()) r.title = t;
        std::wstring n = GetText(c->notes), nn;
        for (wchar_t ch : n) if (ch != L'\r') nn += ch;
        r.notes = Trim(nn);
        r.hasDue = c->dateOn; if (c->dateOn) { r.y = c->y; r.m = c->m; r.d = c->d; }
        r.hasTime = c->dateOn && c->timeOn; if (r.hasTime) { r.hh = c->hh; r.mm = c->mm; }
        r.priority = c->pri; r.flagged = c->flag;
        if (c->listIdx >= 0 && c->listIdx < (int)c->listIds.size()) r.listId = c->listIds[c->listIdx];
        r.notified = false;
        c->accepted = true; c->closed = true;
    }
}

static LRESULT CALLBACK DetailsProc(HWND hw, UINT m, WPARAM w, LPARAM l) {
    DetailsCtx* c = (DetailsCtx*)GetWindowLongPtrW(hw, GWLP_USERDATA);
    switch (m) {
    case WM_NCCREATE:
        SetWindowLongPtrW(hw, GWLP_USERDATA, (LONG_PTR)((CREATESTRUCTW*)l)->lpCreateParams);
        break;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: if (c) { PopPaint(c); return 0; } break;
    case WM_CTLCOLOREDIT:
        if (c) {
            HDC dc = (HDC)w;
            COLORREF card = g_th.dark ? RGB(58, 58, 60) : RGB(255, 255, 255);
            SetTextColor(dc, g_th.text); SetBkColor(dc, card);
            return (LRESULT)c->brCard;
        }
        break;
    case WM_MOUSEMOVE:
        if (c) {
            if (!c->tracking) { TRACKMOUSEEVENT t = { sizeof t, TME_LEAVE, hw, 0 }; TrackMouseEvent(&t); c->tracking = true; }
            int h = PopHit(c, GET_X_LPARAM(l), GET_Y_LPARAM(l));
            if (h != c->hot) { c->hot = h; InvalidateRect(hw, nullptr, FALSE); }
            SetCursor(LoadCursorW(nullptr, h >= 0 ? IDC_HAND : IDC_ARROW));
        }
        return 0;
    case WM_MOUSELEAVE: if (c) { c->tracking = false; c->hot = -1; InvalidateRect(hw, nullptr, FALSE); } return 0;
    case WM_LBUTTONDOWN:
        if (c) {
            SetFocus(hw);
            int h = PopHit(c, GET_X_LPARAM(l), GET_Y_LPARAM(l));
            if (h >= 0) PopClick(c, h);
            if (h == pop::H_UP || h == pop::H_DN) { c->rep = h; SetCapture(hw); SetTimer(hw, 2, 420, nullptr); }
        }
        return 0;
    case WM_LBUTTONUP:
        if (c && c->rep) { c->rep = 0; KillTimer(hw, 2); ReleaseCapture(); }
        return 0;
    case WM_MOUSEWHEEL:
        if (c && c->timeOn && c->seg >= 0) { PopAdjust(c, c->seg, GET_WHEEL_DELTA_WPARAM(w) > 0 ? 1 : -1); InvalidateRect(hw, nullptr, FALSE); }
        return 0;
    case WM_KEYDOWN:
        if (!c) break;
        if (w == VK_ESCAPE) { c->closed = true; return 0; }
        if (w == VK_RETURN) { PopClick(c, pop::H_OK); return 0; }
        if (c->timeOn && c->seg >= 0) {
            if (w == VK_UP || w == VK_DOWN) { PopAdjust(c, c->seg, w == VK_UP ? 1 : -1); InvalidateRect(hw, nullptr, FALSE); return 0; }
            if (w == VK_LEFT && c->seg > 0) { c->seg--; c->digits.clear(); InvalidateRect(hw, nullptr, FALSE); return 0; }
            if ((w == VK_RIGHT || w == VK_TAB) && c->seg + 1 < NSeg(c)) { c->seg++; c->digits.clear(); InvalidateRect(hw, nullptr, FALSE); return 0; }
        }
        break;
    case WM_CHAR: if (c) { PopType(c, (wchar_t)w); return 0; } break;
    case WM_TIMER:
        if (c && w == 2) {
            if (!c->rep) { KillTimer(hw, 2); return 0; }
            PopAdjust(c, c->seg < 0 ? 0 : c->seg, c->rep == pop::H_UP ? 1 : -1);
            InvalidateRect(hw, nullptr, FALSE);
            SetTimer(hw, 2, 70, nullptr);
            return 0;
        }
        if (c && w == 1) {
            bool tgt[3] = { c->dateOn, c->timeOn, c->flag }, busy = false;
            for (int i = 0; i < 3; i++) {
                float t = tgt[i] ? 1.f : 0.f;
                if (fabsf(c->sw[i] - t) > 0.01f) { c->sw[i] += (t - c->sw[i]) * 0.38f; busy = true; } else c->sw[i] = t;
            }
            InvalidateRect(hw, nullptr, FALSE);
            if (!busy) KillTimer(hw, 1);
        }
        return 0;
    case WM_CLOSE: if (c) c->closed = true; return 0;
    }
    return DefWindowProcW(hw, m, w, l);
}

static bool ShowDetails(Reminder& r) {
    if (g_editMode != EM_NONE) CommitEdit(false);
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc = {};
        wc.cbSize = sizeof wc;
        wc.lpfnWndProc = DetailsProc;
        wc.hInstance = g_inst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hIcon = g_iconBig; wc.hIconSm = g_iconSmall;
        wc.lpszClassName = L"RemindersDetails";
        wc.style = CS_DROPSHADOW;
        RegisterClassExW(&wc);
        registered = true;
    }
    DetailsCtx ctx;
    ctx.r = &r;
    ctx.h24 = LocaleIs24h();
    ctx.flag = r.flagged; ctx.pri = r.priority;
    ctx.dateOn = r.hasDue; ctx.timeOn = r.hasDue && r.hasTime;
    SYSTEMTIME now; GetLocalTime(&now);
    ctx.y = r.hasDue ? r.y : now.wYear; ctx.m = r.hasDue ? r.m : now.wMonth; ctx.d = r.hasDue ? r.d : now.wDay;
    if (!r.hasDue) ctx.y = 0;               // 0 = "not chosen yet"; the date switch fills in today
    ctx.vy = r.hasDue ? r.y : now.wYear; ctx.vm = r.hasDue ? r.m : now.wMonth;
    if (r.hasTime) { ctx.hh = r.hh; ctx.mm = r.mm; ctx.seg = 0; }
    for (const auto& li : g_store.lists) ctx.listIds.push_back(li.id);
    ctx.listIdx = std::max(0, g_store.ListIndex(r.listId));
    ctx.sw[0] = ctx.dateOn ? 1.f : 0.f; ctx.sw[1] = ctx.timeOn ? 1.f : 0.f; ctx.sw[2] = ctx.flag ? 1.f : 0.f;
    PopLayout(&ctx);

    RECT pr;
    GetWindowRect(g_hwnd, &pr);
    int x = pr.left + ((pr.right - pr.left) - ctx.W) / 2, y = pr.top + ((pr.bottom - pr.top) - ctx.H) / 2;
    HWND dlg = CreateWindowExW(WS_EX_TOOLWINDOW, L"RemindersDetails", L"Details", WS_POPUP | WS_CLIPCHILDREN, x, y, ctx.W, ctx.H,
                               g_hwnd, nullptr, g_inst, &ctx);
    if (!dlg) return false;
    ctx.hw = dlg;
    ctx.brCard = CreateSolidBrush(g_th.dark ? RGB(58, 58, 60) : RGB(255, 255, 255));
    ctx.fTitleEdit = CreateFontW(-S(17), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                 CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    ctx.title = CreateWindowExW(0, L"EDIT", r.title.c_str(), WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 0, 0, 10, 10, dlg, nullptr, g_inst, nullptr);
    ctx.notes = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN, 0, 0, 10, 10, dlg, nullptr, g_inst, nullptr);
    SendMessageW(ctx.title, WM_SETFONT, (WPARAM)ctx.fTitleEdit, TRUE);
    SendMessageW(ctx.notes, WM_SETFONT, (WPARAM)g_hfEdit, TRUE);
    SendMessageW(ctx.title, EM_SETCUEBANNER, TRUE, (LPARAM)L"Title");
    SendMessageW(ctx.notes, EM_SETCUEBANNER, TRUE, (LPARAM)L"Notes");
    SetNotesText(ctx.notes, r.notes);
    if (g_th.dark) { BOOL d = TRUE; DwmSetWindowAttribute(dlg, 20, &d, sizeof d); }
    PopApplySize(&ctx);
    ShowWindow(dlg, SW_SHOW);
    EnableWindow(g_hwnd, FALSE);
    SetFocus(ctx.title);
    SendMessageW(ctx.title, EM_SETSEL, 0, -1);

    MSG msg;
    while (!ctx.closed) {
        BOOL got = GetMessageW(&msg, nullptr, 0, 0);
        if (got <= 0) { if (got == 0) PostQuitMessage((int)msg.wParam); break; }
        // Esc / Enter work from inside the edits too (Enter in the notes box still inserts a newline)
        if (msg.message == WM_KEYDOWN && (msg.hwnd == ctx.title || msg.hwnd == ctx.notes)) {
            if (msg.wParam == VK_ESCAPE) { ctx.closed = true; continue; }
            if (msg.wParam == VK_RETURN && msg.hwnd == ctx.title) { PopClick(&ctx, pop::H_OK); continue; }
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    EnableWindow(g_hwnd, TRUE);
    DestroyWindow(dlg);
    DeleteObject(ctx.brCard); DeleteObject(ctx.fTitleEdit);
    SetForegroundWindow(g_hwnd);
    SetFocus(g_hwnd);
    return ctx.accepted;
}

// ============================================================================
// Context menus
// ============================================================================
static void ReminderMenu(int id, POINT sp) {
    Reminder* r = g_store.Find(id);
    if (!r) return;
    const wchar_t* pn[4] = { L"None", L"Low", L"Medium", L"High" };

    std::vector<MenuItem> pri, due, mv, it;
    for (int i = 0; i < 4; i++) pri.push_back(MI(pn[i], IDM_PRI0 + i, r->priority == i));
    due.push_back(MI(L"Today", IDM_DUE_TODAY));
    due.push_back(MI(L"Tomorrow", IDM_DUE_TOMORROW));
    due.push_back(MI(L"Next Week", IDM_DUE_WEEK));
    due.push_back(MI(L"No Date", IDM_DUE_NONE));
    for (size_t i = 0; i < g_store.lists.size(); i++)
        mv.push_back(MI(g_store.lists[i].name, IDM_MOVE + (int)i, g_store.lists[i].id == r->listId));

    it.push_back(MI(L"Get Info", IDM_INFO));
    it.push_back(MI(r->done ? L"Mark as Incomplete" : L"Mark as Completed", IDM_DONE));
    it.push_back(MI(L"Flag", IDM_FLAG, r->flagged));
    it.push_back(MSep());
    it.push_back(MSub(L"Priority", pri));
    it.push_back(MSub(L"Due", due));
    it.push_back(MSub(L"Move to List", mv));
    it.push_back(MSep());
    it.push_back(MI(L"Delete", IDM_DELETE));

    int cmd = ShowMacMenu(sp, it);
    if (cmd == 0) return;

    r = g_store.Find(id);
    if (!r) return;
    if (cmd == IDM_INFO) {
        if (ShowDetails(*r)) Refresh(true);
        return;
    }
    if (cmd == IDM_DONE) { ToggleDone(id); return; }
    if (cmd == IDM_FLAG) r->flagged = !r->flagged;
    else if (cmd >= IDM_PRI0 && cmd < IDM_PRI0 + 4) r->priority = cmd - IDM_PRI0;
    else if (cmd >= IDM_DUE_TODAY && cmd <= IDM_DUE_NONE) {
        if (cmd == IDM_DUE_NONE) { r->hasDue = false; r->hasTime = false; }
        else {
            SYSTEMTIME n;
            GetLocalTime(&n);
            r->y = n.wYear; r->m = n.wMonth; r->d = n.wDay;
            AddDays(r->y, r->m, r->d, cmd == IDM_DUE_TOMORROW ? 1 : (cmd == IDM_DUE_WEEK ? 7 : 0));
            r->hasDue = true;
        }
        r->notified = false;
    }
    else if (cmd >= IDM_MOVE && cmd < IDM_MOVE + (int)g_store.lists.size())
        r->listId = g_store.lists[cmd - IDM_MOVE].id;
    else if (cmd == IDM_DELETE) {
        g_store.DeleteReminder(id);
        if (g_selected == id) g_selected = 0;
    }
    Refresh(true);
}

static void ListMenu(int listId, POINT sp) {
    ReminderList* l = g_store.FindList(listId);
    if (!l) return;
    std::vector<MenuItem> col, it;
    for (int i = 0; i < 8; i++) col.push_back(MI(kPaletteNames[i], IDM_COLOR + i, l->color == kPalette[i]));
    it.push_back(MI(L"Rename List", IDM_RENAME));
    it.push_back(MSub(L"Color", col));
    it.push_back(MSep());
    it.push_back(MI(L"Delete List", IDM_DELLIST, false, g_store.lists.size() <= 1));

    int cmd = ShowMacMenu(sp, it);
    if (cmd == 0) return;

    if (cmd == IDM_RENAME) {
        l = g_store.FindList(listId);
        if (l) StartEdit(EM_LIST, listId, l->name);
    } else if (cmd >= IDM_COLOR && cmd < IDM_COLOR + 8) {
        l = g_store.FindList(listId);
        if (l) l->color = kPalette[cmd - IDM_COLOR];
        Refresh(true);
    } else if (cmd == IDM_DELLIST) {
        int count = 0;
        for (const auto& r : g_store.items) if (r.listId == listId) count++;
        if (count > 0 &&
            MessageBoxW(g_hwnd, L"Delete this list and all of its reminders?", L"Reminders",
                        MB_YESNO | MB_ICONWARNING) != IDYES)
            return;
        g_store.DeleteList(listId);
        Refresh(true);
    }
}

// ============================================================================
// Tray + notifications
// ============================================================================
// There is no permanent tray icon any more (Notch is the front door now). A balloon needs an icon to hang from, though, so the
// icon is added only when a reminder is due and removed again a few seconds later; clicking the balloon opens Reminders.
static bool g_trayUp = false;

static void AddTray() {
    if (g_trayUp) return;
    NOTIFYICONDATAW n = {};
    n.cbSize = sizeof n;
    n.hWnd = g_hwnd;
    n.uID = 1;
    n.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    n.uCallbackMessage = WM_TRAY;
    n.hIcon = g_iconSmall ? g_iconSmall : LoadIconW(nullptr, IDI_APPLICATION);
    wcsncpy_s(n.szTip, L"Reminders", _TRUNCATE);
    if (Shell_NotifyIconW(NIM_ADD, &n)) g_trayUp = true;
}

static void RemoveTray() {
    if (!g_trayUp) return;
    NOTIFYICONDATAW n = {};
    n.cbSize = sizeof n;
    n.hWnd = g_hwnd;
    n.uID = 1;
    Shell_NotifyIconW(NIM_DELETE, &n);
    g_trayUp = false;
}

static void Notify(const std::wstring& body) {
    AddTray();
    if (!g_trayUp) return;
    NOTIFYICONDATAW n = {};
    n.cbSize = sizeof n;
    n.hWnd = g_hwnd;
    n.uID = 1;
    n.uFlags = NIF_INFO;
    wcsncpy_s(n.szInfoTitle, L"Reminder", _TRUNCATE);
    wcsncpy_s(n.szInfo, body.c_str(), _TRUNCATE);
    n.dwInfoFlags = NIIF_INFO;
    Shell_NotifyIconW(NIM_MODIFY, &n);
    SetTimer(g_hwnd, TIMER_TRAYGONE, 12000, nullptr);      // (re)start the countdown to taking the icon away again
}

static void CheckDue() {
    SYSTEMTIME n;
    GetLocalTime(&n);
    long long nowKey = (long long)DaysFromCivil(n.wYear, n.wMonth, n.wDay) * 1440 + n.wHour * 60 + n.wMinute;
    for (auto& r : g_store.items) {
        if (r.done || !r.hasDue || !r.hasTime || r.notified || r.title.empty()) continue;
        long long k = (long long)DaysFromCivil(r.y, r.m, r.d) * 1440 + r.hh * 60 + r.mm;
        if (k <= nowKey) {
            r.notified = true;
            Notify(r.title);
            break;                       // one balloon per tick
        }
    }
    g_store.Save();
    Refresh(false);                      // re-evaluates overdue colors
}

static void ShowMainWindow() {
    if (!IsWindowVisible(g_hwnd)) ShowWindow(g_hwnd, SW_SHOW);
    if (IsIconic(g_hwnd)) ShowWindow(g_hwnd, SW_RESTORE);
    SetWindowPos(g_hwnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
    SetForegroundWindow(g_hwnd);
}

// ============================================================================
// Input
// ============================================================================
static int HoverKeyAt(int x, int y) {
    int H = ClientH();
    POINT p = { x, y };
    if (x < SBW()) {
        RECT gr = LightsRect();
        if (PtInRect(&gr, p)) return HK_LIGHTS;
        for (int i = 0; i < 5; i++) {
            RECT t = TileRect(i);
            if (PtInRect(&t, p)) return HK_TILE + i;
        }
        RECT ar = AddListRect(H);
        if (PtInRect(&ar, p)) return HK_ADDLIST;
        if (y >= ListsTop() && y < ListsBottom(H)) {
            for (size_t i = 0; i < g_store.lists.size(); i++) {
                RECT lr = ListRowRect((int)i);
                if (PtInRect(&lr, p)) return HK_LIST + g_store.lists[i].id;
            }
        }
        return 0;
    }
    const Row* r = RowAt(x, y, nullptr);
    return r ? HK_ROW + r->id : 0;
}

static void OnLButtonDown(int x, int y) {
    if (g_editMode != EM_NONE) CommitEdit(false);
    SetFocus(g_hwnd);
    int W = ClientW(), H = ClientH();
    POINT p = { x, y };

    if (x < SBW()) {
        int li = LightAt(x, y);
        if (li == 0) { PostMessageW(g_hwnd, WM_CLOSE, 0, 0); return; }
        if (li == 1) { ShowWindow(g_hwnd, SW_MINIMIZE); return; }
        if (li == 2) { ShowWindow(g_hwnd, IsZoomed(g_hwnd) ? SW_RESTORE : SW_MAXIMIZE); return; }

        for (int i = 0; i < 5; i++) {
            RECT t = TileRect(i);
            if (PtInRect(&t, p)) { SetView(kSmartKinds[i]); return; }
        }
        RECT ar = AddListRect(H);
        if (PtInRect(&ar, p)) { NewList(); return; }
        if (y >= ListsTop() && y < ListsBottom(H)) {
            for (size_t i = 0; i < g_store.lists.size(); i++) {
                RECT lr = ListRowRect((int)i);
                if (PtInRect(&lr, p)) { SetView(V_LIST, g_store.lists[i].id); return; }
            }
        }
        return;
    }

    if (!IsRectEmpty(&g_linkRect) && PtInRect(&g_linkRect, p)) {
        g_showCompleted = !g_showCompleted;
        Refresh(false);
        return;
    }

    int rel = 0;
    const Row* row = RowAt(x, y, &rel);
    if (row) {
        int id = row->id;
        g_selected = id;
        Reminder* r = g_store.Find(id);
        if (!r) return;
        if (x < SBW() + S(24) + S(32)) {                  // checkbox
            ToggleDone(id);
        } else if (x > W - S(24) - S(30)) {               // info button
            if (ShowDetails(*r)) Refresh(true);
            else Refresh(false);
        } else if (rel < S(36)) {                         // title -> inline edit
            Refresh(false);
            StartEdit(EM_REMINDER, id, r->title);
        } else {                                          // notes / due date -> details
            if (ShowDetails(*r)) Refresh(true);
            else Refresh(false);
        }
        return;
    }

    if (ShowNewRow()) {
        int ny = RowsTop() - g_scrollY + g_contentH;
        if (y >= ny && y < ny + S(44) && y >= RowsTop()) { NewReminder(); return; }
    }
    g_selected = 0;
    Refresh(false);
}

static void OnRButtonUp(int x, int y) {
    if (g_editMode != EM_NONE) CommitEdit(false);
    SetFocus(g_hwnd);
    POINT p = { x, y }, sp = { x, y };
    ClientToScreen(g_hwnd, &sp);
    int H = ClientH();
    if (x < SBW()) {
        if (y >= ListsTop() && y < ListsBottom(H)) {
            for (size_t i = 0; i < g_store.lists.size(); i++) {
                RECT lr = ListRowRect((int)i);
                if (PtInRect(&lr, p)) { ListMenu(g_store.lists[i].id, sp); return; }
            }
        }
        return;
    }
    const Row* row = RowAt(x, y, nullptr);
    if (row) {
        int id = row->id;
        g_selected = id;
        Refresh(false);
        ReminderMenu(id, sp);
    }
}

static void OnMouseMove(int x, int y) {
    if (!g_tracking) {
        TRACKMOUSEEVENT t = { sizeof t, TME_LEAVE, g_hwnd, 0 };
        TrackMouseEvent(&t);
        g_tracking = true;
    }
    int key = HoverKeyAt(x, y);
    if (key != g_hoverKey) {
        g_hoverKey = key;
        if (key) g_hoverAmt[key];
        StartAnim();
    }
}

static void OnWheel(int delta, int x) {
    if (g_editMode != EM_NONE) CommitEdit(false);
    int step = (delta / 120) * S(60);
    if (x < SBW()) {
        g_listScroll -= step;
        ClampScroll();
        InvalidateRect(g_hwnd, nullptr, FALSE);
        return;
    }
    g_scrollTarget -= step;
    ClampScroll();
    g_lastScrollT = Now();
    StartAnim();
}

static void OnKeyDown(WPARAM key) {
    bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
    if (key == VK_DELETE && g_selected) {
        g_store.DeleteReminder(g_selected);
        g_selected = 0;
        Refresh(true);
    } else if (ctrl && key == 'N') {
        if (shift) NewList(); else NewReminder();
    } else if (ctrl && key == 'F') {
        SetFocus(g_search);
    }
}

// ============================================================================
// Window procedure
// ============================================================================
// A reminder created from outside this process (Notch's assistant: "remind me to ..."). Reminders.exe is its own process now, so Notch sends
// the request with WM_COPYDATA (dwData = kAddReminderMagic, UTF-16 text: title \x1f list \x1f hasDue \x1f y \x1f m \x1f d \x1f hasTime \x1f hh \x1f mm).
// It arrives on this window's own thread, so the store is only ever touched from here. Same-user processes only (UIPI blocks an elevated/normal mix).
static const ULONG_PTR kAddReminderMagic = 0x4E52414D;   // 'NRAM'
struct AddReq {
    std::wstring title, list;
    bool hasDue = false, hasTime = false;
    int y = 0, m = 0, d = 0, hh = 0, mm = 0;
};
static bool ParseAddReq(const COPYDATASTRUCT* cds, AddReq& r) {
    if (!cds || cds->dwData != kAddReminderMagic || !cds->lpData || cds->cbData < 2 || cds->cbData > 4096 || (cds->cbData % 2)) return false;
    const std::wstring all(static_cast<const wchar_t*>(cds->lpData), cds->cbData / 2);
    std::vector<std::wstring> f;
    size_t pos = 0;
    while (pos <= all.size()) {
        size_t e = all.find(L'\x1f', pos);
        if (e == std::wstring::npos) e = all.size();
        f.push_back(all.substr(pos, e - pos));
        pos = e + 1;
    }
    if (f.size() < 9) return false;
    auto num = [](const std::wstring& x) { return (int)wcstol(x.c_str(), nullptr, 10); };
    r.title = f[0]; r.list = f[1];
    r.hasDue = num(f[2]) != 0; r.y = num(f[3]); r.m = num(f[4]); r.d = num(f[5]); r.hasTime = num(f[6]) != 0; r.hh = num(f[7]); r.mm = num(f[8]);
    if (r.title.empty() || r.title.size() > 500 || r.list.size() > 80) return false;
    if (r.hasDue && (r.y < 2000 || r.y > 2200 || r.m < 1 || r.m > 12 || r.d < 1 || r.d > 31 || r.hh < 0 || r.hh > 23 || r.mm < 0 || r.mm > 59)) return false;
    return true;
}
static void HandleAddReq(const AddReq& r) {
    if (r.title.empty()) return;
    int listId = g_store.lists.empty() ? 0 : g_store.lists[0].id;
    if (!r.list.empty()) {
        auto low = [](std::wstring x) { for (auto& c : x) c = (wchar_t)towlower(c); return x; };
        const std::wstring want = low(r.list);
        int found = 0;
        for (const auto& l : g_store.lists) if (low(l.name) == want) { found = l.id; break; }
        if (!found) found = g_store.AddList(r.list, kPalette[g_store.lists.size() % 8]);
        listId = found;
    }
    if (!listId) return;
    const int id = g_store.AddReminder(listId);
    Reminder* rem = g_store.Find(id);
    if (!rem) return;
    rem->title = r.title;
    if (r.hasDue) {
        rem->hasDue = true; rem->y = r.y; rem->m = r.m; rem->d = r.d;
        rem->hasTime = r.hasTime; rem->hh = r.hh; rem->mm = r.mm;
    }
    Refresh(true);                     // saves to data.txt and rebuilds the rows
    HWND h = g_hwndShared.load();
    if (h) InvalidateRect(h, nullptr, FALSE);
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_CREATE: {
        g_hwnd = hwnd;
        ApplyTheme();
        MARGINS mg = { 0, 0, 0, 1 };
        DwmExtendFrameIntoClientArea(hwnd, &mg);
        if (!kSquircleWindow) {
            DWORD pref = 2;   // DWMWCP_ROUND
            DwmSetWindowAttribute(hwnd, 33 /*DWMWA_WINDOW_CORNER_PREFERENCE*/, &pref, sizeof pref);
        }
        RECT sr = SearchRect();
        g_search = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                                   sr.left + S(32), sr.top + ((sr.bottom - sr.top) - S(20)) / 2,
                                   sr.right - sr.left - S(44), S(20), hwnd, (HMENU)(INT_PTR)IDC_SEARCH, g_inst, nullptr);
        SendMessageW(g_search, WM_SETFONT, (WPARAM)g_hfEdit, TRUE);
        SendMessageW(g_search, EM_SETCUEBANNER, TRUE, (LPARAM)L"Search");
        SetWindowSubclass(g_search, SearchProc, 2, 0);
        SetTimer(hwnd, TIMER_DUE, 15000, nullptr);   // due-time check; runs even while the window is hidden
        g_viewT0 = Now();
        BuildRows();
        return 0;
    }
    // ---- frameless window plumbing ----
    case WM_NCCALCSIZE:
        if (w && IsZoomed(hwnd)) {
            NCCALCSIZE_PARAMS* p = (NCCALCSIZE_PARAMS*)l;
            MONITORINFO mi = {};
            mi.cbSize = sizeof mi;
            GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi);
            p->rgrc[0] = mi.rcWork;
        }
        return 0;
    case WM_NCACTIVATE:
        return DefWindowProcW(hwnd, m, w, -1);          // no system caption repaint
    case WM_NCHITTEST: {
        POINT p = { GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        ScreenToClient(hwnd, &p);
        RECT rc;
        GetClientRect(hwnd, &rc);
        if (!IsZoomed(hwnd)) {
            int b = S(6);
            bool eL = p.x < b, eR = p.x >= rc.right - b, eT = p.y < b, eB = p.y >= rc.bottom - b;
            if (eT && eL) return HTTOPLEFT;
            if (eT && eR) return HTTOPRIGHT;
            if (eB && eL) return HTBOTTOMLEFT;
            if (eB && eR) return HTBOTTOMRIGHT;
            if (eL) return HTLEFT;
            if (eR) return HTRIGHT;
            if (eT) return HTTOP;
            if (eB) return HTBOTTOM;
        }
        RECT gr = LightsRect();
        if (PtInRect(&gr, p)) return HTCLIENT;
        if (p.x < SBW() ? p.y < S(44) : p.y < S(20)) return HTCAPTION;   // drag area
        return HTCLIENT;
    }
    case WM_ACTIVATE:
        g_active = LOWORD(w) != WA_INACTIVE;
        InvalidateRect(hwnd, nullptr, FALSE);
        break;
    case WM_SIZE:
        if (w != SIZE_MINIMIZED) {
            ApplyWindowShape(hwnd);
            ClampScroll();
            PositionEdit();
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    case WM_GETMINMAXINFO: {
        MINMAXINFO* mm = (MINMAXINFO*)l;
        mm->ptMinTrackSize.x = S(720);
        mm->ptMinTrackSize.y = S(480);
        return 0;
    }
    case WM_PAINT:
        OnPaint(hwnd);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_LBUTTONDOWN:
        OnLButtonDown(GET_X_LPARAM(l), GET_Y_LPARAM(l));
        return 0;
    case WM_RBUTTONUP:
        OnRButtonUp(GET_X_LPARAM(l), GET_Y_LPARAM(l));
        return 0;
    case WM_MOUSEMOVE:
        OnMouseMove(GET_X_LPARAM(l), GET_Y_LPARAM(l));
        return 0;
    case WM_MOUSELEAVE:
        g_tracking = false;
        if (g_hoverKey) { g_hoverKey = 0; StartAnim(); }
        return 0;
    case WM_MOUSEWHEEL: {
        POINT p = { GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        ScreenToClient(hwnd, &p);
        OnWheel(GET_WHEEL_DELTA_WPARAM(w), p.x);
        return 0;
    }
    case WM_KEYDOWN:
        OnKeyDown(w);
        return 0;
    case WM_COMMAND:
        if (LOWORD(w) == IDC_SEARCH && HIWORD(w) == EN_CHANGE) {
            g_query = Trim(GetText(g_search));
            g_scrollY = g_scrollTarget = 0;
            Refresh(false);
        }
        return 0;
    case WM_CTLCOLOREDIT: {
        HDC dc = (HDC)w;
        HWND ctl = (HWND)l;
        SetTextColor(dc, g_th.text);
        if (ctl == g_search) { SetBkColor(dc, g_th.field); return (LRESULT)g_brField; }
        if (g_editMode == EM_LIST) { SetBkColor(dc, g_th.tile); return (LRESULT)g_brTile; }
        SetBkColor(dc, g_th.bg);
        return (LRESULT)g_brBg;
    }
    case WM_COMMIT_EDIT:
        if ((int)w == g_editGen && g_editMode != EM_NONE) CommitEdit(l == 1);
        return 0;
    case WM_CANCEL_EDIT:
        if ((int)w == g_editGen && g_editMode != EM_NONE) CancelEdit();
        return 0;
    case WM_TIMER:
        if (w == TIMER_DUE) CheckDue();
        else if (w == TIMER_ANIM) AnimTick();
        else if (w == TIMER_TRAYGONE) { KillTimer(hwnd, TIMER_TRAYGONE); RemoveTray(); }
        return 0;
    case WM_SETTINGCHANGE:
        if (l && wcscmp((LPCWSTR)l, L"ImmersiveColorSet") == 0) {
            ApplyTheme();
            InvalidateRect(hwnd, nullptr, TRUE);
            InvalidateRect(g_search, nullptr, TRUE);
        }
        return 0;
    case WM_TRAY:
        if (l == WM_LBUTTONUP || l == WM_LBUTTONDBLCLK || l == NIN_BALLOONUSERCLICK) ShowMainWindow();
        return 0;
    case WM_REM_SHOW:
        ShowMainWindow();
        return 0;
    case WM_COPYDATA: {
        AddReq req;
        if (!ParseAddReq(reinterpret_cast<const COPYDATASTRUCT*>(l), req)) return FALSE;
        HandleAddReq(req);
        CheckDue();                    // a reminder due this very minute should not wait for the 15-second timer
        return TRUE;
    }
    case WM_CLOSE:
        if (!g_quitting) {                // keep running in the tray so due reminders still notify
            if (g_editMode != EM_NONE) CommitEdit(false);
            ShowWindow(hwnd, SW_HIDE);
            return 0;
        }
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        if (g_editMode != EM_NONE) CommitEdit(false);
        g_store.Save();
        KillTimer(hwnd, TIMER_DUE);
        KillTimer(hwnd, TIMER_ANIM);
        KillTimer(hwnd, TIMER_TRAYGONE);
        RemoveTray();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, m, w, l);
}


// ============================================================================
// Taskbar identity: Reminders gets its OWN taskbar button, name and icon (separate from Notch), can be pinned, and a
// pinned shortcut relaunches this same exe with --app=reminders (see root main.cpp).
// ============================================================================
static bool SaveIco(const std::wstring& path, int sz) {
    HICON hi = MakeAppIcon(sz);
    if (!hi) return false;
    ICONINFO ii = {};
    if (!GetIconInfo(hi, &ii)) { DestroyIcon(hi); return false; }
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = sz; bi.bmiHeader.biHeight = -sz;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    std::vector<BYTE> px((size_t)sz * sz * 4);
    HDC dc = GetDC(nullptr);
    GetDIBits(dc, ii.hbmColor, 0, sz, px.data(), &bi, DIB_RGB_COLORS);
    ReleaseDC(nullptr, dc);
    DeleteObject(ii.hbmColor); DeleteObject(ii.hbmMask); DestroyIcon(hi);
    // ICO entry = BITMAPINFOHEADER (height doubled) + bottom-up BGRA + 1bpp AND mask
    std::vector<BYTE> img;
    BITMAPINFOHEADER bh = {}; bh.biSize = sizeof bh; bh.biWidth = sz; bh.biHeight = sz * 2; bh.biPlanes = 1; bh.biBitCount = 32;
    bh.biSizeImage = (DWORD)px.size();
    img.insert(img.end(), (BYTE*)&bh, (BYTE*)&bh + sizeof bh);
    for (int y = sz - 1; y >= 0; y--) img.insert(img.end(), px.begin() + (size_t)y * sz * 4, px.begin() + (size_t)(y + 1) * sz * 4);
    img.insert(img.end(), (size_t)((sz + 31) / 32) * 4 * sz, 0);
    #pragma pack(push, 1)
    struct { WORD r, t, n; BYTE w, h, c, z; WORD pl, bpp; DWORD size, off; } hd = { 0, 1, 1, (BYTE)(sz >= 256 ? 0 : sz), (BYTE)(sz >= 256 ? 0 : sz), 0, 0, 1, 32, (DWORD)img.size(), 22 };
    #pragma pack(pop)
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD wr;
    WriteFile(f, &hd, sizeof hd, &wr, nullptr);
    WriteFile(f, img.data(), (DWORD)img.size(), &wr, nullptr);
    CloseHandle(f);
    return true;
}

static void SetWinProp(IPropertyStore* ps, const PROPERTYKEY& k, const std::wstring& v) {
    PROPVARIANT pv; PropVariantInit(&pv);
    size_t bytes = (v.size() + 1) * sizeof(wchar_t);
    pv.vt = VT_LPWSTR; pv.pwszVal = (LPWSTR)CoTaskMemAlloc(bytes);
    if (!pv.pwszVal) return;
    memcpy(pv.pwszVal, v.c_str(), bytes);
    ps->SetValue(k, pv);
    PropVariantClear(&pv);
}

static void ApplyTaskbarIdentity(HWND hwnd) {
    // {9F4C2855-9F79-4B39-A8D0-E1D42DE1D5F3} pids: 5 = AppUserModel.ID, 2 = RelaunchCommand, 3 = RelaunchIconResource, 4 = RelaunchDisplayNameResource
    static const GUID kAum = { 0x9F4C2855, 0x9F79, 0x4B39, { 0xA8, 0xD0, 0xE1, 0xD4, 0x2D, 0xE1, 0xD5, 0xF3 } };
    PROPERTYKEY kId = { kAum, 5 }, kCmd = { kAum, 2 }, kIcon = { kAum, 3 }, kName = { kAum, 4 };

    wchar_t exe[MAX_PATH * 2] = {}, appdata[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe, MAX_PATH * 2);
    std::wstring icoPath = exe;                                    // fallback: the exe's own icon
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_APPDATA, nullptr, 0, appdata))) {
        std::wstring dir = std::wstring(appdata) + L"\\RemindersClone";
        CreateDirectoryW(dir.c_str(), nullptr);
        std::wstring ico = dir + L"\\Reminders.ico";
        if (SaveIco(ico, 64)) icoPath = ico;
    }
    {   // HKCU\Software\Classes\AppUserModelId\Notch.Reminders: the name + icon Windows shows for this app ID
        HKEY k;
        if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Classes\\AppUserModelId\\Notch.Reminders", 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr) == ERROR_SUCCESS) {
            const wchar_t* nm = L"Reminders";
            RegSetValueExW(k, L"DisplayName", 0, REG_SZ, (const BYTE*)nm, (DWORD)((wcslen(nm) + 1) * sizeof(wchar_t)));
            RegSetValueExW(k, L"IconUri", 0, REG_SZ, (const BYTE*)icoPath.c_str(), (DWORD)((icoPath.size() + 1) * sizeof(wchar_t)));
            RegCloseKey(k);
        }
    }
    SendMessageW(hwnd, WM_SETICON, ICON_BIG, (LPARAM)g_iconBig);
    SendMessageW(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)g_iconSmall);
    {   // "Reminders" shortcut in the Start menu, tagged with the same app ID: Windows takes the taskbar name + icon from it
        wchar_t progs[MAX_PATH] = {};
        if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_PROGRAMS, nullptr, 0, progs))) {
            IShellLinkW* sl = nullptr;
            if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&sl))) && sl) {
                sl->SetPath(exe);
                sl->SetArguments(L"--app=reminders");
                sl->SetDescription(L"Reminders");
                sl->SetIconLocation(icoPath.c_str(), 0);
                wchar_t wd[MAX_PATH * 2]; wcscpy_s(wd, exe);
                if (wchar_t* sep = wcsrchr(wd, L'\\')) { *sep = 0; sl->SetWorkingDirectory(wd); }
                IPropertyStore* lps = nullptr;
                if (SUCCEEDED(sl->QueryInterface(IID_PPV_ARGS(&lps))) && lps) {
                    SetWinProp(lps, kId, L"Notch.Reminders");
                    lps->Commit(); lps->Release();
                }
                IPersistFile* pf = nullptr;
                if (SUCCEEDED(sl->QueryInterface(IID_PPV_ARGS(&pf))) && pf) {
                    pf->Save((std::wstring(progs) + L"\\Reminders.lnk").c_str(), TRUE);
                    pf->Release();
                }
                sl->Release();
            }
        }
    }
    IPropertyStore* ps = nullptr;
    if (SUCCEEDED(SHGetPropertyStoreForWindow(hwnd, IID_PPV_ARGS(&ps))) && ps) {
        SetWinProp(ps, kId, L"Notch.Reminders");
        SetWinProp(ps, kCmd, L"\"" + std::wstring(exe) + L"\" --app=reminders");
        SetWinProp(ps, kName, L"@" + std::wstring(exe) + L",-9001");   // string resource in reminders/reminders.rc
        SetWinProp(ps, kIcon, icoPath + L",0");
        ps->Commit();
        ps->Release();
    }
}

// ============================================================================
// Entry point (called once, on its own thread, by the root main.cpp)
// ============================================================================

static int run(HINSTANCE hInst) {
    g_inst = hInst;

    // DPI awareness and GDI+ are already set up for the whole process by the root main.cpp.
    HDC dc = GetDC(nullptr);
    g_dpi = GetDeviceCaps(dc, LOGPIXELSX);
    ReleaseDC(nullptr, dc);

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    INITCOMMONCONTROLSEX icc = { sizeof icc, ICC_DATE_CLASSES | ICC_STANDARD_CLASSES | ICC_WIN95_CLASSES };
    InitCommonControlsEx(&icc);

    g_store.Load();
    g_store.items.erase(std::remove_if(g_store.items.begin(), g_store.items.end(),
                        [](const Reminder& r) { return r.title.empty(); }), g_store.items.end());
    if (!g_store.lists.empty()) g_viewList = g_store.lists[0].id;

    MakeFonts();
    g_iconBig = MakeAppIcon(32);
    g_iconSmall = MakeAppIcon(16);

    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = g_iconBig;
    wc.hIconSm = g_iconSmall;
    wc.hbrBackground = nullptr;
    wc.lpszClassName = L"RemindersCloneWnd";
    RegisterClassExW(&wc);

    // frameless but still resizable / snappable / minimizable
    DWORD style = WS_POPUP | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_SYSMENU | WS_CLIPCHILDREN;
    RECT wa;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    int ww = S(1000), wh = S(680);
    ww = std::min(ww, (int)(wa.right - wa.left));
    wh = std::min(wh, (int)(wa.bottom - wa.top));
    int wx = wa.left + ((wa.right - wa.left) - ww) / 2;
    int wy = wa.top + ((wa.bottom - wa.top) - wh) / 2;
    HWND hwnd = CreateWindowExW(WS_EX_APPWINDOW, L"RemindersCloneWnd", L"Reminders", style, wx, wy, ww, wh,
                                nullptr, nullptr, hInst, nullptr);
    if (!hwnd) return 1;
    ApplyWindowShape(hwnd);
    ApplyTaskbarIdentity(hwnd);          // own taskbar button / name / icon / pin + relaunch command
    // Created HIDDEN: Reminders is opened from Notch's Apps panel. The window still exists (and its timer runs) so a due
    // reminder can notify you even though you have never opened it this session.
    g_hwndShared = hwnd;

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    g_hwndShared = nullptr;
    fTitle.reset(); fRow.reset(); fSub.reset(); fSide.reset();
    fTileN.reset(); fTileL.reset(); fSec.reset(); fSmallB.reset(); fMenu.reset();
    return (int)msg.wParam;
}

static void show_window() {
    HWND h = g_hwndShared.load();
    if (h) PostMessageW(h, WM_REM_SHOW, 0, 0);       // the window belongs to the Reminders thread: it opens itself
}
static bool window_visible() {
    HWND h = g_hwndShared.load();
    return h && IsWindowVisible(h) && !IsIconic(h);
}

} // namespace reminders

// ---- what the rest of the program (Notch's Apps panel, root main.cpp) sees ---------------------------------------------
int  reminders_run(HINSTANCE hi) { return reminders::run(hi); }
void reminders_show()            { reminders::show_window(); }
bool reminders_visible()         { return reminders::window_visible(); }
