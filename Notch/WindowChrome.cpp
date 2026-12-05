#include "WindowChrome.h"
#include "ChromeGeom.h"
#include "NotchSettings.h"
#include <dwmapi.h>
#include <shellapi.h>
#include <shellscalingapi.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <string>
#include <unordered_map>
#include <vector>
namespace Gdiplus { using std::min; using std::max; }      // NOMINMAX is on, gdiplus.h expects min / max
#include <gdiplus.h>

// See WindowChrome.h for the idea. Everything below runs on ONE thread (the one windowchrome_run() is called on): the overlay
// windows, the WinEvent callbacks and the timer all live there, so no locks are needed. Only the three on/off flags are shared
// with other threads (atomics).
//
// The layout: the app's window is NEVER moved, resized, clipped, redrawn or have its input touched: it is the REAL window, so every click, hover,
// tooltip, menu, drag, tab tear-off and animation works exactly as without Notch. The only thing of ours on it is the COVER (the "bar"):
// one small layered window at the top-right corner that hides the native min / max / close buttons (exactly their rectangle, from DWM's
// caption-button bounds / the window's own WM_NCHITTEST answers / its drag map, in that order of trust; a frameless app is never covered
// narrower than three standard buttons) in the title bar's own colour (read live from the pixels just left of it, row by row, so Mica /
// gradients carry on) and carries the three macOS-style lights: close, minimise, maximise / restore (WM_SYSCOMMAND / ShowWindowAsync: they
// work on any window whatever UI engine draws it). Nothing is injected into any process.
//
// Per application window ("target") two overlay windows sit directly above it:
//   deco (click-through)  a faint hairline around the window where our corner region is on it (never on Chromium windows).
//   bar  (interactive)    the title bar described above.
//
// The mouse-follow path (follow()) is deliberately tiny: two cheap calls and ONE batched move of the overlays. Everything
// expensive (measuring, copying the title strip, painting) happens on a slower cadence or when the window's size really changes.

namespace {

constexpr wchar_t SKIN_CLS[]    = L"NotchChromeSkinWndClass";
constexpr wchar_t BAR_CLS[]     = L"NotchChromeBarWndClass";
constexpr wchar_t CTL_CLS[]     = L"NotchChromeCtlWndClass";
constexpr wchar_t SPACED_PROP[] = L"NotchSpaced";           // set by Spaces on every window it holds: hands off
constexpr wchar_t RGN_PROP[]    = L"NotchRgn";              // set by us on every window whose region is ours
constexpr wchar_t BORDER_PROP[] = L"NotchBorder";            // set by us on every window whose DWM border we switched off (survives a killed Notch)
constexpr wchar_t CORNER_PROP[] = L"NotchCorner";           // set by us on every window whose corner preference we switched to DONOTROUND (survives a killed Notch)
constexpr UINT    WM_CHROME_APPLY = WM_APP + 41;
constexpr UINT    WM_CHROME_QUIT  = WM_APP + 42;
constexpr UINT_PTR TIMER_TICK = 1;
constexpr UINT    TICK_MS = 16;
constexpr int     SCAN_EVERY = 16;                          // ticks between looks for new windows (~260 ms)
constexpr ULONGLONG FULL_EVERY_MS = 250;                    // a still window gets a full measure this often; a moving one only the cheap follow()
constexpr size_t  MAX_SKINS = 64;
constexpr float   CORNER_R  = 28.0f;                        // squircle corner radius at 100 % DPI (was 16: now clearly bigger than Windows 11's own 8; the title plate is 32 px tall, so ~32 is the most it can take)
constexpr float   CORNER_SMOOTH = 0.7f;                     // corner smoothing: 0 = plain round corner, 0.6 = Apple, 0.7+ = more obviously "squircle"
constexpr float   NATIVE_R  = 8.0f;                         // Windows 11's own corner radius (used while the squircle switch is off)
constexpr float   EDGE_M    = 2.0f;                         // margin of the edge-ring overlay around the window (100 % DPI); there is NO shadow any more
// Windows keeps drawing its (square-cornered) drop shadow around the window's ORIGINAL rectangle, and it is not drawn inside it, so a squircle
// cut shows a bright notch where the shadow is missing. The deco overlay fills each cut corner with a shadow of the same strength (measured:
// ~14.5 % black at the window's left / right / bottom edge, weaker at the top, weaker still on an inactive window).
constexpr float   SHADOW_A_BOTTOM   = 0.146f;                // alpha of the shadow right at the bottom / side edges (bottom corners)
constexpr float   SHADOW_A_TOP      = 0.110f;                // the same at the top corners (Windows shadows are offset downwards)
constexpr float   SHADOW_INACTIVE   = 0.60f;                 // an inactive window's shadow is this much of that
constexpr ULONGLONG RESIZE_SETTLE_MS = 120;                 // the edge ring comes back (and the region gets its final redraw) after this
constexpr ULONGLONG MOVE_SETTLE_MS   = 200;                 // no colour sampling / nudging while a window is still moving
constexpr ULONGLONG NUDGE_EVERY_MS   = 350;                 // a window is moved into its gutter at most this often ...
constexpr int       NUDGE_TRIES      = 4;                   // ... and an app that puts itself back this many times in a row is left alone
constexpr ULONGLONG PRINT_EVERY_MS = 1500;                 // a covered window is asked to paint itself (PrintWindow) at most this often
// true = our overlays (the title bar) show up in screenshots / screen recordings / screen sharing. The picture of the window's title bar
// is then NOT read off the screen (it would photograph our own bar) but asked from the window itself with PrintWindow, a few times a
// second. false = the overlays are hidden from captures (WDA_EXCLUDEFROMCAPTURE) and the picture is a cheap screen copy.
constexpr bool    CAPTURABLE_OVERLAYS = true;
// true = every window the skin takes over writes one line to %TEMP%\\notch_chrome.log (class, exe-independent style bits, where the native
// button cluster came from, gutter, window / frame / region rectangles, whether the region took). Written when something changes only,
// capped at 512 KB. Turn off once the layout is verified.
constexpr bool    CHROME_LOG = true;
// true = Chromium / Electron windows (Chrome_WidgetWin_*: Brave, Chrome, Edge, Discord, VS Code, Slack ...) get the squircle region like any other window.
// They used to be excluded outright (noRgn = true), so with the squircle on they silently kept Windows 11's 8 px corners. Chromium itself resets the window region
// on some size changes; that is handled by the normal "region lost -> apply again" path, and a window that keeps losing it is given up on with a logged reason
// (see giveUpRgn). Set to false to go back to the old exclusion if clipping a Chromium window ghosts or flickers on your machine.
constexpr bool    CLIP_CHROMIUM = true;

#ifndef EVENT_OBJECT_CLOAKED
#define EVENT_OBJECT_CLOAKED   0x8017
#define EVENT_OBJECT_UNCLOAKED 0x8018
#endif
#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif
#ifndef DWMWA_BORDER_COLOR
#define DWMWA_BORDER_COLOR 34
#endif
#ifndef DWMWA_COLOR_NONE
#define DWMWA_COLOR_NONE 0xFFFFFFFE      // no border at all
#endif
#ifndef DWMWA_COLOR_DEFAULT
#define DWMWA_COLOR_DEFAULT 0xFFFFFFFF   // the system's own border colour
#endif

std::atomic<bool> g_master{ false }, g_buttons{ true }, g_squircle{ true };
HWND      g_ctl = nullptr;
HINSTANCE g_inst = nullptr;
DWORD     g_pid = 0;
bool      g_live = false;                                   // hooks + timer installed
bool      g_inSync = false;
bool      g_adoptStale = false;                             // first scan after start: windows left on DONOTROUND by an earlier run (killed / crashed) are taken back
bool      g_excl = true;                                    // our overlays are excluded from screen captures (so the real bar can be sampled)
int       g_probeBudget = 0;                                // NC probes allowed this tick (they are cross-process calls)
int       g_quns = 5;                                       // SHQueryUserNotificationState: 2 = busy (a full-screen app), 3 = D3D full screen, 4 = presentation
ULONGLONG g_qunsAt = 0;
std::vector<HWINEVENTHOOK> g_hooks;

struct Hash64 {
    uint64_t v = 1469598103934665603ULL;
    Hash64& add(int64_t x) { v ^= (uint64_t)x; v *= 1099511628211ULL; return *this; }
    Hash64& addF(float f) { return add((int64_t)std::lround(f * 100.0f)); }
};

// One layered overlay window with its own 32-bit surface.
struct Ov {
    HWND hwnd = nullptr;
    bool shown = false;
    int  px = 0, py = 0;                                    // where it is on screen
    int  sw = 0, sh = 0;                                    // surface size
    uint64_t sig = 0; bool painted = false;
    HDC dc = nullptr; HBITMAP dib = nullptr; HGDIOBJ old = nullptr; void* bits = nullptr;
};

// Everything measured about one window, one full sync.
struct Geo {
    RECT wr{}, fr{};                                        // window rect / visible frame (screen)
    RECT mon{}, work{}; HMONITOR hmon = nullptr;
    bool zoomed = false, fullscreen = false, standard = false, hasCl = false, canMin = true, canMax = true, active = false, wantRgn = false;
    float sc = 1.0f, radius = 0.0f, smoothing = 0.0f;       // dpi scale; the corner shape we WANT the window region to have (plate + window)
    float visRadius = 0.0f, visSmooth = 0.0f;               // the corner the window ACTUALLY has right now (our region took = radius; else Windows 11's own 8 px / square). The cover is cut to THIS, never to the wished-for shape
    int   gut = 0;                                          // the gutter: width of the plate left of the frame = how much of the frame's right side is cut off (0 = no gutter)
    int   gutWant = 0;                                      // the same, before the colours are known
    int   capW = 0;                                         // width of the cover (and of the bar overlay): >= the native cluster, >= what the three lights need; 0 = no bar for this window
    int   hideW = 0;                                        // width of the cap over the native buttons (cluster + slack); 0 = nothing to cover
    int   plateH = 0;                                       // height of the plate (= the title bar's height)
    int   capH = 0;
    RECT  cl{};                                             // the native caption buttons (screen), valid when hasCl
    int   clSrc = 0;                                        // where cl came from: 0 none, 1 WM_NCHITTEST probe (HTCLOSE ...), 2 DWM caption-button bounds, 3 style bits, 4 GUESS (frameless app, assumed 3 buttons), 5 the window's drag map (HTCAPTION)
};

struct Skin {
    HWND target = nullptr;
    bool gone = false;
    Ov deco, bar;
    Geo geo; bool geoOK = false;                            // as of the last full sync (kept in step with the window by follow())
    int wW = 0, wH = 0, wX = 0, wY = 0; bool zoomed = false; float sc = 0; bool lastActive = false;
    ULONGLONG sizeAt = 0, moveAt = 0, fullAt = 0, nudgeAt = 0, coverAt = 0, rgnAt = 0, rgnCheckAt = 0;
    // classification (cached ~1 s: these are cross-process questions)
    bool stdKnown = false; ULONGLONG stdAt = 0; bool standard = false; int capH = 0; RECT dwmCl{}; bool dwmClOk = false;
    // the native buttons, probed (custom title bars): relative to the visible frame's top-right
    bool probed = false; int relR = 0, relT = 0, pw = 0, ph = 0;
    ULONGLONG probeAt = 0; int probeFails = 0;
    // the title bar measured from the window's OWN drag map (WM_NCHITTEST HTCAPTION): its real height and the width of the no-drag
    // block at its right end (min / max / close drawn in HTML). Per window and per DPI; nothing is a constant.
    bool capProbed = false; int capBarH = 0, capClW = 0; ULONGLONG capAt = 0; int capFails = 0;
    // colours, copied from the live window: the plate takes the colour of the title bar's top row (only the part that stays visible)
    int barCand = 0, barVotes = 0, barTries = 0; bool barLocked = false;   // the bar height is only taken when two reads agree, then kept (no 1-2 px jitter)
    bool haveBg = false, dark = true; int barH = 0;          // barH: measured height of an app-drawn title bar (0 = unknown)
    std::vector<uint32_t> row; int rowW = 0;
    uint64_t colorSig = 0; ULONGLONG sampleAt = 0, sampleDueAt = 0, printAt = 0;
    // squircle region
    // rgnApplied = "our region is on the window AND verified effective" (drives re-apply); rgnOwned = "we called SetWindowRgn with a region of ours and have not
    // removed it yet" (drives cleanup). They used to be one flag: a failed verification cleared it while the region was still installed, and clearRgn() then skipped
    // SetWindowRgn(nullptr), leaving a stale clip behind after toggling off / exiting.
    bool rgnApplied = false, rgnOwned = false, rgnChecked = false, noRgn = false, rgnRedraw = true; uint64_t rgnSig = 0; int rgnFails = 0;
    RECT rgnBox{};                                          // bounding box of the region we installed (to tell it from a region the app installed itself)
    bool rgnBoxValid = false;
    bool cornerSet = false; DWORD cornerPrev = 0;
    bool borderSet = false; DWORD borderPrev = DWMWA_COLOR_DEFAULT;   // the 1 px DWM border (square, stays outside our region) is switched off while the squircle is on
    // bar interaction
    bool hot = false, tracking = false; int press = -1;
    bool chromium = false, browser = false;                // Chrome_WidgetWin* window / a web browser (its tab strip is ~41 px tall)
    int shiftTotal = 0;                                     // how far a MAXIMISED window was moved right to make room for the plate (given back when the skin ends)
    bool dragging = false, dragMoved = false; POINT dragStart{}; RECT dragWr{};   // dragging the plate (our own move loop)
    uint64_t barRgnSig = 0;
    // the gutter
    int nudgeTries = 0; bool noGutter = false;              // an app that fights being resized is given up on (noGutter)
    std::vector<uint32_t> snap; int snapW = 0, snapH = 0;   // the live picture of the title strip (without the native buttons): snapW x snapH, 0x00RRGGBB
    uint64_t capRgnSig = 0;
};
std::unordered_map<HWND, Skin> g_skins;

// ======================================================================================================================
//  small helpers
// ======================================================================================================================
bool isCloaked(HWND h) {
    DWORD c = 0;
    return SUCCEEDED(DwmGetWindowAttribute(h, DWMWA_CLOAKED, &c, sizeof(c))) && c != 0;
}

bool frameRect(HWND h, RECT& fr, RECT& wr) {
    if (!GetWindowRect(h, &wr)) return false;
    if (FAILED(DwmGetWindowAttribute(h, DWMWA_EXTENDED_FRAME_BOUNDS, &fr, sizeof(fr)))) fr = wr;
    return fr.right > fr.left && fr.bottom > fr.top;
}

float monScale(HMONITOR m) {
    UINT dx = 96, dy = 96;
    if (m && SUCCEEDED(GetDpiForMonitor(m, MDT_EFFECTIVE_DPI, &dx, &dy)) && dx >= 48) return (float)dx / 96.0f;
    return 1.0f;
}

bool dpiVirtualized(HWND h) {
    const DPI_AWARENESS a = GetAwarenessFromDpiAwarenessContext(GetWindowDpiAwarenessContext(h));
    return a != DPI_AWARENESS_PER_MONITOR_AWARE && a != DPI_AWARENESS_SYSTEM_AWARE;
}

bool isWin11() {                                            // Windows 11 = build 22000 and up (its windows have 8 px rounded corners of their own)
    static int v = -1;
    if (v < 0) {
        v = 0;
        typedef LONG (WINAPI* RtlGetVersionFn)(OSVERSIONINFOW*);
        if (HMODULE nt = GetModuleHandleW(L"ntdll.dll")) {
            RtlGetVersionFn fn = reinterpret_cast<RtlGetVersionFn>(reinterpret_cast<void*>(GetProcAddress(nt, "RtlGetVersion")));
            OSVERSIONINFOW vi{}; vi.dwOSVersionInfoSize = sizeof(vi);
            if (fn && fn(&vi) == 0) v = vi.dwBuildNumber >= 22000 ? 1 : 0;
        }
    }
    return v == 1;
}

bool isBrowserExe(HWND h) {
    DWORD pid = 0; GetWindowThreadProcessId(h, &pid);
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!p) return false;
    wchar_t path[MAX_PATH] = {}; DWORD n = MAX_PATH; bool ok = false;
    if (QueryFullProcessImageNameW(p, 0, path, &n)) {
        const wchar_t* b = wcsrchr(path, L'\\'); b = b ? b + 1 : path;
        static const wchar_t* const names[] = { L"brave.exe", L"chrome.exe", L"msedge.exe", L"vivaldi.exe", L"opera.exe", L"arc.exe" };
        for (const wchar_t* nm : names) if (!_wcsicmp(b, nm)) ok = true;
    }
    CloseHandle(p);
    return ok;
}

bool isTopmost(HWND h) { return (GetWindowLongPtrW(h, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0; }

void chromeLog(const char* fmt, ...) {
    if (!CHROME_LOG) return;
    char path[MAX_PATH] = {};
    const DWORD n = GetTempPathA(MAX_PATH, path);
    if (!n || n > MAX_PATH - 24) return;
    std::strcat(path, "notch_chrome.log");
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    if (GetFileAttributesExA(path, GetFileExInfoStandard, &fa) && fa.nFileSizeLow > 512u * 1024u) return;
    char line[1400];
    va_list ap; va_start(ap, fmt);
    std::vsnprintf(line, sizeof(line) - 2, fmt, ap);
    va_end(ap);
    std::strcat(line, "\r\n");
    HANDLE f = CreateFileA(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD w = 0; WriteFile(f, line, (DWORD)std::strlen(line), &w, nullptr);
    CloseHandle(f);
}

bool isOurOverlay(HWND h) {
    wchar_t cls[64] = {};
    GetClassNameW(h, cls, 64);
    return !wcscmp(cls, SKIN_CLS) || !wcscmp(cls, BAR_CLS);
}

// Which top-level windows get the skin at all. Deliberately wide: NOT "has a system caption", NOT "answers WM_NCHITTEST a
// certain way". Anything that is an application window qualifies; pop-ups, tooltips, menus, shell windows and tool windows do not.
bool eligible(HWND h) {
    if (!h || !IsWindow(h) || !IsWindowVisible(h) || IsIconic(h)) return false;
    if (h == GetDesktopWindow() || h == GetShellWindow()) return false;
    DWORD pid = 0; GetWindowThreadProcessId(h, &pid);
    if (pid == g_pid) return false;                                  // never Notch's own windows (Spaces, Settings ...)
    if (GetPropW(h, SPACED_PROP)) return false;                      // a window Spaces is holding
    wchar_t cls[96] = {};
    GetClassNameW(h, cls, 96);
    static const wchar_t* const skip[] = {
        L"RemindersCloneWnd",                                        // Reminders.exe is a program of its own now (other process), but still one of Notch's own windows
        L"Shell_TrayWnd", L"Shell_SecondaryTrayWnd", L"Progman", L"WorkerW", L"#32768", L"#32769", L"tooltips_class32", L"SysShadow",
        L"NotifyIconOverflowWindow", L"TopLevelWindowForOverflowXamlIsland", L"XamlExplorerHostIslandWindow",
        L"Windows.UI.Core.CoreWindow", L"ForegroundStaging", L"MultitaskingViewFrame", L"TaskListThumbnailWnd", L"MSCTFIME UI", L"IME",
        SKIN_CLS, BAR_CLS, CTL_CLS };
    for (const wchar_t* c : skip) if (!wcscmp(cls, c)) return false;
    const LONG_PTR ex = GetWindowLongPtrW(h, GWL_EXSTYLE), st = GetWindowLongPtrW(h, GWL_STYLE);
    if (ex & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) return false;
    if (st & WS_CHILD) return false;
    if (!(st & (WS_CAPTION | WS_THICKFRAME | WS_SYSMENU)) && !(ex & WS_EX_APPWINDOW)) return false;
    if (isCloaked(h)) return false;
    RECT wr{}; if (!GetWindowRect(h, &wr)) return false;
    if (wr.right - wr.left < 160 || wr.bottom - wr.top < 80) return false;
    return true;
}

// ======================================================================================================================
//  finding the native caption buttons (custom title bars only): ask the window itself
// ======================================================================================================================
constexpr int HIT_FAILED = -1000;

int ncHit(HWND h, int x, int y) {
    DWORD_PTR res = 0;
    const LPARAM lp = MAKELPARAM((WORD)(x & 0xFFFF), (WORD)(y & 0xFFFF));
    if (!SendMessageTimeoutW(h, WM_NCHITTEST, 0, lp, SMTO_ABORTIFHUNG | SMTO_BLOCK, 30, &res)) return HIT_FAILED;
    return (int)(LONG_PTR)res;
}
bool isCaptionButton(int hit) { return hit == HTCLOSE || hit == HTMAXBUTTON || hit == HTMINBUTTON; }

// Walks outwards from a point on the close button until the answer stops being "caption button" in each direction.
// Only a REFINEMENT: a window that does not answer is not excluded, it falls back to DWM's bounds or the standard button size.
bool probeButtons(HWND t, const RECT& fr, float sc, int& relR, int& relT, int& outW, int& outH) {
    const int px = fr.right - (int)std::lround(10.0f * sc);
    int py = -1;
    for (int dy : { 4, 10, 16, 22, 28 }) {
        const int y = fr.top + (int)std::lround((float)dy * sc);
        const int hit = ncHit(t, px, y);
        if (hit == HIT_FAILED) return false;
        if (hit == HTCLOSE) { py = y; break; }
    }
    if (py < 0) return false;
    auto inBtn = [&](int x, int y) { return isCaptionButton(ncHit(t, x, y)); };
    int L = px, R = px, T = py, B = py;
    const int maxW = (int)(300.0f * sc), maxH = (int)(80.0f * sc);
    while (px - L < maxW && inBtn(L - 1, py)) --L;
    while (R - px < maxH && inBtn(R + 1, py)) ++R;
    while (py - T < maxH && inBtn(px, T - 1)) --T;
    while (B - py < maxH && inBtn(px, B + 1)) ++B;
    const int w = R + 1 - L, h = B + 1 - T;
    if (w < (int)(30.0f * sc) || w > (int)(290.0f * sc) || h < (int)(16.0f * sc) || h > (int)(70.0f * sc)) return false;
    relR = std::max(0, (int)(fr.right - (R + 1)));
    relT = T - fr.top;
    outW = w; outH = h;
    return true;
}

// Measures an app-drawn title bar from the window's own answers about what is draggable (HTCAPTION). Chromium / Electron windows
// (Discord, Brave, VS Code, Slack ...) answer that for their `-webkit-app-region: drag` areas, so the height and the width of the
// no-drag button block come out exact for THIS window at THIS DPI. This replaces two guesses: the bar height from a column of
// pixel colours (wrong whenever the bar and the content below it are nearly the same colour, or when the theme / activation changes
// a colour) and the fixed 3 x 46 px button block (too small for some apps, which left a piece of the minimise button visible).
// Only a refinement: a window that does not answer keeps the old fallbacks.
bool probeCaption(HWND t, const RECT& fr, float sc, int& barH, int& clW) {
    auto hit = [&](int x, int y) { return ncHit(t, x, y); };
    const int W = (int)(fr.right - fr.left);
    if (W < (int)(300.0f * sc)) return false;
    const int step = std::max(1, (int)std::lround(2.0f * sc)), skip = (int)std::lround(8.0f * sc), maxH = (int)std::lround(96.0f * sc);
    static const float fx[] = { 0.50f, 0.40f, 0.60f, 0.30f, 0.70f, 0.20f, 0.80f, 0.84f, 0.88f, 0.15f, 0.10f, 0.25f, 0.35f, 0.45f, 0.55f, 0.65f, 0.75f };
    int best = 0, found = 0;
    for (float f : fx) {                                                  // several columns: one may cross a tab or an icon (no-drag); the tallest bar wins
        const int hgt = chromegeom::dragBarHeight(hit, fr.left + (int)std::lround((float)W * f), fr.top, skip, maxH, step);
        if (hgt < 0) return false;                                        // the window does not answer
        if (hgt > 0) { best = std::max(best, hgt); if (++found >= 4) break; }
    }
    if (!chromegeom::plausibleBarH(best, sc)) return false;
    barH = best;
    clW = 0;
    const int y = fr.top + std::max(2, best / 2);
    const int w = chromegeom::noDragWidthAtRight(hit, fr.right, y, (int)std::lround(300.0f * sc), step, std::max(3, (int)std::lround(4.0f * sc)));
    if (w < 0) return false;
    if (chromegeom::plausibleClusterW(w, sc)) clW = w;                    // (anything else: the old assumption stays)
    return true;
}

// ======================================================================================================================
//  measuring a window
// ======================================================================================================================
bool validCluster(const RECT& r, float sc) {
    const int w = r.right - r.left, h = r.bottom - r.top;
    return (float)w >= 30.0f * sc && (float)w <= 300.0f * sc && (float)h >= 16.0f * sc && (float)h <= 80.0f * sc;
}

void updateQuns(ULONGLONG now) {
    if (now - g_qunsAt < 300) return;
    g_qunsAt = now;
    QUERY_USER_NOTIFICATION_STATE q;
    if (SUCCEEDED(SHQueryUserNotificationState(&q))) g_quns = (int)q;
}

bool measure(Skin& s, Geo& g, ULONGLONG now) {
    HWND t = s.target;
    if (!frameRect(t, g.fr, g.wr)) return false;
    const LONG_PTR st = GetWindowLongPtrW(t, GWL_STYLE);
    g.zoomed = IsZoomed(t) != 0;
    g.hmon = MonitorFromWindow(t, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{}; mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(g.hmon, &mi)) return false;
    g.mon = mi.rcMonitor; g.work = mi.rcWork;
    g.sc = monScale(g.hmon);
    const HWND fg = GetForegroundWindow();
    g.active = fg && (fg == t || GetAncestor(fg, GA_ROOTOWNER) == t);
    const bool capStyle = (st & WS_CAPTION) == WS_CAPTION;
    g.canMin = !capStyle || (st & WS_MINIMIZEBOX) != 0;
    g.canMax = !capStyle || (st & WS_MAXIMIZEBOX) != 0;
    const bool wantBar = g_buttons.load();

    // ---- full screen? (F11 in a browser, a video player, a game ...) ----
    // The frame covers the WHOLE monitor, not just its work area. A maximised window next to an auto-hidden taskbar can cover it
    // too, so for a zoomed window only the shell's "a full-screen app is running" answer counts. (A maximised window that is in
    // its gutter has its left edge past the monitor's, so it never counts as covering.)
    const bool covers = g.fr.left <= g.mon.left && g.fr.top <= g.mon.top && g.fr.right >= g.mon.right && g.fr.bottom >= g.mon.bottom;
    if (!covers) s.coverAt = 0; else if (!s.coverAt) s.coverAt = now;
    const bool shellSaysFull = g.active && (g_quns == 2 || g_quns == 3 || g_quns == 4);
    g.fullscreen = covers && (!g.zoomed || (now - s.coverAt > 250 && shellSaysFull));

    // ---- system-drawn title bar or app-drawn? (cached: cross-process) ----
    if (g.zoomed != s.zoomed || g.sc != s.sc) s.stdKnown = false;
    if (!s.stdKnown || now - s.stdAt > 1000) {
        s.stdKnown = true; s.stdAt = now;
        int capH = 0;
        POINT cp{ 0, 0 };
        if (ClientToScreen(t, &cp)) {
            int top = cp.y;
            if (GetMenu(t)) {
                MENUBARINFO mbi{}; mbi.cbSize = sizeof(mbi);
                if (GetMenuBarInfo(t, OBJID_MENU, 0, &mbi) && mbi.rcBar.bottom > mbi.rcBar.top) top = mbi.rcBar.top;   // keep the menu bar
            }
            capH = top - g.fr.top;
        }
        s.capH = capH;
        s.standard = capStyle && chromegeom::isStandardCaption(capH, g.sc);
        RECT cb{};
        s.dwmClOk = SUCCEEDED(DwmGetWindowAttribute(t, 5 /*DWMWA_CAPTION_BUTTON_BOUNDS*/, &cb, sizeof(cb)));
        if (s.dwmClOk) s.dwmCl = cb;
    }
    g.standard = s.standard; g.capH = s.capH;
    if (s.chromium || s.capProbed || s.capBarH > 0) g.standard = false;      // Chromium / Electron draw their own bar, whatever the style bits say at the moment

    const UINT dpi = (UINT)std::lround(96.0f * g.sc);
    const int H0 = GetSystemMetricsForDpi(SM_CYCAPTION, dpi) + GetSystemMetricsForDpi(SM_CYSIZEFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);

    // Where are the native min / max / close buttons? Several answers, best first; none of them can exclude a window.
    g.hasCl = false; g.clSrc = 0;
    if (!g.standard && s.probed) {                                        // 1. the app told us (WM_NCHITTEST)
        g.cl = { g.fr.right - s.relR - s.pw, g.fr.top + s.relT, g.fr.right - s.relR, g.fr.top + s.relT + s.ph };
        g.hasCl = true; g.clSrc = 1;
    }
    if (!g.hasCl && s.dwmClOk) {                                          // 2. DWM knows where a standard frame's buttons are
        const RECT r{ g.wr.left + s.dwmCl.left, g.wr.top + s.dwmCl.top, g.wr.left + s.dwmCl.right, g.wr.top + s.dwmCl.bottom };
        if (validCluster(r, g.sc)) { g.cl = r; g.hasCl = true; g.clSrc = 2; }
    }
    if (!g.hasCl && !g.standard && s.capProbed && s.capClW > 0) {         // 2b. the window's own drag map says where the no-drag button block begins
        const int bh = s.capBarH > 0 ? s.capBarH : (int)std::lround(32.0f * g.sc);
        g.cl = { g.fr.right - s.capClW, g.fr.top, g.fr.right, g.fr.top + bh };
        g.hasCl = true; g.clSrc = 5;
    }
    if (!g.hasCl) {                                                       // 3. the standard Windows button size, from the style bits ...
        // ... and 4. for a FRAMELESS app (no WS_CAPTION: Discord, Slack, VS Code ...) that draws its own buttons the style bits say nothing,
        // so three buttons are assumed. (Before this the cluster was "0 px" for them, the gutter shrank to the lights' 80 px and the
        // left half of their minimise button stayed visible next to the cut.)
        const bool captioned = (st & WS_CAPTION) == WS_CAPTION;
        const int n = chromegeom::assumedButtons(captioned, (st & WS_SYSMENU) != 0, (st & WS_MINIMIZEBOX) != 0, (st & WS_MAXIMIZEBOX) != 0);
        if (n > 0) {
            const int bh = g.standard ? std::max(g.capH, 1) : (captioned ? H0 : (int)std::lround(32.0f * g.sc));
            g.cl = { g.fr.right - (int)std::lround((float)n * chromegeom::nativeButtonWidth(g.sc)), g.fr.top, g.fr.right, g.fr.top + bh };
            g.hasCl = true; g.clSrc = captioned ? 3 : 4;
        }
    }

    // ---- the gutter (the plate's width = how much the window is narrowed) and the cap over the native buttons ----
    const int hideSpan = g.hasCl ? std::min((int)(g.fr.right - g.cl.left), (int)std::lround(300.0f * g.sc)) : 0;   // from the cluster's left edge to the frame's right edge
    g.hideW = chromegeom::cutSpan(hideSpan, capStyle, g.sc);       // the cover over the native buttons (frameless apps: never narrower than 3 standard buttons)                                          // (+ a few px of slack so no sliver of the left-most button is left)
    g.gut = 0; g.gutWant = 0;                                                    // (no plate any more: nothing is shifted, the window is never touched)
    g.capW = 0;
    if (wantBar && !s.noGutter && g.hideW > 0) {                                  // the cover: the native buttons' width (+ slack), but wide enough for the three lights
        g.capW = std::max(g.hideW, chromegeom::lightsClusterWidth(g.sc));
        if ((float)(g.fr.right - g.fr.left - g.capW) < 240.0f * g.sc) g.capW = 0;   // too narrow: left alone
    }
    const int clBottomRel = g.hasCl ? (int)(g.cl.bottom - g.fr.top) : 0;
    g.plateH = chromegeom::plateHeight(g.standard, g.capH, clBottomRel, g.sc);
    if (!g.standard && s.capBarH > 0) g.plateH = (int)std::lround(std::clamp((float)s.capBarH, 20.0f * g.sc, 64.0f * g.sc));   // an app-drawn bar: as tall as the window's own drag map says
    else if (!g.standard && s.barH > 0) g.plateH = (int)std::lround(std::clamp((float)s.barH, 20.0f * g.sc, 56.0f * g.sc));   // (else as tall as the colours suggested)
    if (s.browser && s.capBarH <= 0)                                      // a browser whose tab strip could not be measured: never a short plate that leaves the real tab titles showing
        g.plateH = std::max(g.plateH, (int)std::lround((g.zoomed ? 34.0f : 41.0f) * g.sc));
    // the cover is exactly as tall as the native buttons (measured), else as the title bar
    g.plateH = chromegeom::coverHeight(g.hasCl, clBottomRel, g.plateH, g.sc);
    // A window region exists ONLY while the squircle switch is on. (Before, "squircle off + lights on" still installed an 8 px emulation of Windows 11's own corners
    // as a region, together with DONOTROUND and no border: the same machinery as the squircle with a smaller radius, so the switch changed little and the native
    // frame was replaced by a fake one. Off now means: no region, native corner preference and border restored, nothing of ours on the window's shape.)
    g.wantRgn = !g.fullscreen && !g.zoomed && !s.noRgn && g_squircle.load();
    if (g.wantRgn) { g.radius = CORNER_R * g.sc; g.smoothing = CORNER_SMOOTH; }
    else           { g.radius = 0.0f; g.smoothing = 0.0f; }
    g.visRadius = 0.0f; g.visSmooth = 0.0f;                                      // filled in by syncSkin once the region step has run
    return true;
}

// ======================================================================================================================
//  colours, copied from the live window
// ======================================================================================================================
// Reads a w x h block of the screen as 0x??RRGGBB pixels. Our own overlays are excluded from screen captures
// (SetWindowDisplayAffinity), so what comes back is the app's real pixels, not our paint.
bool grab(int x, int y, int w, int h, std::vector<uint32_t>& out) {
    if (w < 1 || h < 1) return false;
    HDC sdc = GetDC(nullptr);
    if (!sdc) return false;
    HDC mdc = CreateCompatibleDC(sdc);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w; bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP bmp = mdc ? CreateDIBSection(sdc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0) : nullptr;
    bool ok = false;
    if (bmp && bits) {
        HGDIOBJ old = SelectObject(mdc, bmp);
        if (BitBlt(mdc, 0, 0, w, h, sdc, x, y, SRCCOPY)) {
            const uint32_t* p = (const uint32_t*)bits;
            out.assign(p, p + (size_t)w * (size_t)h);
            for (auto& c : out) c &= 0x00FFFFFFu;
            ok = true;
        }
        SelectObject(mdc, old);
    }
    if (bmp) DeleteObject(bmp);
    if (mdc) DeleteDC(mdc);
    ReleaseDC(nullptr, sdc);
    return ok;
}

bool grabPrinted(HWND t, const Geo& g, int Wv, int Hv, std::vector<uint32_t>& out) {
    const int ww = g.wr.right - g.wr.left, wh = g.wr.bottom - g.wr.top;
    const int ox = g.fr.left - g.wr.left, oy = g.fr.top - g.wr.top;
    if (ww < 1 || wh < 1 || (int64_t)ww * (int64_t)wh > 16000000) return false;
    if (ox < 0 || oy < 0 || Wv < 1 || Hv < 1 || ox + Wv > ww || oy + Hv > wh) return false;
    if (IsHungAppWindow(t)) return false;
    HDC sdc = GetDC(nullptr);
    HDC mdc = sdc ? CreateCompatibleDC(sdc) : nullptr;
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = ww; bi.bmiHeader.biHeight = -wh;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP bmp = mdc ? CreateDIBSection(sdc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0) : nullptr;
    if (sdc) ReleaseDC(nullptr, sdc);
    bool ok = false;
    if (bmp && bits) {
        HGDIOBJ old = SelectObject(mdc, bmp);
        std::memset(bits, 0, (size_t)ww * (size_t)wh * 4);
        if (PrintWindow(t, mdc, 0x2 /*PW_RENDERFULLCONTENT*/)) {
            const uint32_t* p = (const uint32_t*)bits;
            out.resize((size_t)Wv * (size_t)Hv);
            bool any = false;
            for (int y = 0; y < Hv; ++y) {
                const uint32_t* line = p + (size_t)(oy + y) * (size_t)ww + (size_t)ox;
                for (int x = 0; x < Wv; ++x) { const uint32_t c = line[x] & 0x00FFFFFFu; out[(size_t)y * (size_t)Wv + (size_t)x] = c; if (c) any = true; }
            }
            ok = any;                                                    // an all-black block = the window did not render into the bitmap
        }
        SelectObject(mdc, old);
    }
    if (bmp) DeleteObject(bmp);
    if (mdc) DeleteDC(mdc);
    return ok;
}

// The title bar's PICTURE. The strip [frame left .. frame right - gutter] x [frame top .. + plateH] is copied off the screen (the part
// with the native buttons is left out). Our overlays are excluded from screen captures, so this is the real window even though the
// bar lies over it. A covered window is asked to paint itself (PrintWindow) instead.
bool sampleBg(Skin& s, const Geo& g, ULONGLONG now, bool force) {
    s.sampleAt = now;
    const int Wv = std::max(8, (int)(g.fr.right - g.fr.left) - g.capW);
    const int Hv = std::max(8, std::min(g.plateH, (int)(g.fr.bottom - g.fr.top)));
    const int rowOff = std::min(Hv - 1, std::max(1, (int)std::lround(3.0f * g.sc)));
    const int y = g.fr.top + rowOff;
    auto visible = [&](int x, int yy) {                                   // the real window (or our paint of it) is what is at that point
        const POINT pt{ x, yy };
        HWND w = WindowFromPoint(pt);
        if (!w) return false;
        HWND root = GetAncestor(w, GA_ROOT);
        return root == s.target || isOurOverlay(root);
    };
    std::vector<uint32_t> blk;
    const bool seen = visible(g.fr.left + Wv / 4, y) && visible(g.fr.left + Wv / 2, y) && visible(g.fr.left + (3 * Wv) / 4, y);
    const int Hc = std::min((int)(g.fr.bottom - g.fr.top), (int)std::lround(64.0f * g.sc));
    const int colX = std::max(0, Wv - (int)std::lround(8.0f * g.sc));
    auto noteBar = [&](const std::vector<uint32_t>& col) {                 // an app-drawn bar: how tall is it? (taken once two reads agree, then locked)
        if (g.standard || s.barLocked) return;
        ++s.barTries;
        const int hgt = chromegeom::titleBarHeight(col, g.sc);
        if (hgt <= 0) return;
        if (hgt == s.barCand) { if (++s.barVotes >= 2) { s.barH = hgt; s.barLocked = true; } }
        else { s.barCand = hgt; s.barVotes = 1; }
    };
    if (seen) {                                                           // (the columns that matter lie outside the plate and the cover, so our own paint is not in them)
        if (!grab(g.fr.left, g.fr.top, Wv, Hv, blk)) return false;
        std::vector<uint32_t> col;
        if (!g.standard && !s.barLocked && Hc >= 12 && grab(g.fr.left + colX, g.fr.top, 1, Hc, col)) noteBar(col);   // (the old colour-based bar height; only used when nothing else measured it)
    } else {                                                              // the window is asked to draw itself (covered by another window, or our bar is capturable)
        const ULONGLONG gap = CAPTURABLE_OVERLAYS ? (g.active ? 300ULL : 800ULL) : PRINT_EVERY_MS;
        if ((!force && !CAPTURABLE_OVERLAYS) || now - s.printAt < gap || dpiVirtualized(s.target)) return false;
        s.printAt = now;
        const int Ht = std::max(Hv, Hc);
        std::vector<uint32_t> tall;
        if (!grabPrinted(s.target, g, Wv, Ht, tall)) return false;
        size_t dark0 = 0;                                                  // a strip that came back (almost) all black did not render (Mica ...): keep the last picture
        for (size_t i = 0, n = (size_t)Wv * (size_t)Hv; i < n; ++i) if (!tall[i]) ++dark0;
        if (dark0 * 100 > (size_t)Wv * (size_t)Hv * 95) return false;
        if (!g.standard && !s.barLocked && Hc >= 12) {
            std::vector<uint32_t> col((size_t)Hc);
            for (int i = 0; i < Hc; ++i) col[(size_t)i] = tall[(size_t)i * (size_t)Wv + (size_t)colX];
            noteBar(col);
        }
        blk.assign(tall.begin(), tall.begin() + (size_t)Wv * (size_t)Hv);
    }
    std::vector<uint32_t> rowPx(blk.begin() + (size_t)rowOff * (size_t)Wv, blk.begin() + (size_t)(rowOff + 1) * (size_t)Wv);
    s.row = chromegeom::medianRow(rowPx);
    s.rowW = Wv;
    Hash64 h;
    for (size_t i = 0; i < blk.size(); i += 5) h.add(blk[i] & 0xFFFFFFu);      // (the picture changed = the bar is painted again)
    s.colorSig = h.v;
    s.snap.swap(blk); s.snapW = Wv; s.snapH = Hv;
    const uint32_t mid = s.row[s.row.size() / 2];
    s.dark = chromegeom::luminance((uint8_t)((mid >> 16) & 0xFF), (uint8_t)((mid >> 8) & 0xFF), (uint8_t)(mid & 0xFF)) < 0.5f;
    s.haveBg = true;
    return true;
}

uint32_t rowColor(const Skin& s, int x, int W) {
    if (s.row.empty()) return 0x00202020u;
    const int i = (s.rowW == W) ? x : (int)((int64_t)x * s.rowW / std::max(1, W));
    return s.row[(size_t)std::clamp(i, 0, (int)s.row.size() - 1)] & 0xFFFFFFu;
}

// ======================================================================================================================
//  squircle region (the window itself is clipped: what is cut away shows what is REALLY behind it, live)
// ======================================================================================================================
// Construct the *actual* window shape rather than starting with a full rectangle and subtracting only
// the visible frame's corner wedges. The old full rectangle retained the invisible resize-frame corners;
// those square bits could still influence the DWM frame/shadow even when the visible pixels were rounded.
// Preserve narrow invisible hit-test rails along the STRAIGHT edges so normal edge resizing continues to
// work, but keep those rails away from all four corners. Diagonal corner resize grips may be smaller.
HRGN buildRegion(const RECT& wr, const RECT& fr, int plateW, int plateH, float radius, float smoothing) {
    plateW = std::max(0, plateW);
    if (radius < 1.0f) return nullptr;
    const int W = wr.right - wr.left, H = wr.bottom - wr.top;
    if (W <= 0 || H <= 0) return nullptr;
    const int vl = std::clamp((int)(fr.left - wr.left), 0, W), vt = std::clamp((int)(fr.top - wr.top), 0, H);
    const int vr = std::clamp((int)(fr.right - wr.left), 0, W), vb = std::clamp((int)(fr.bottom - wr.top), 0, H);
    if (vr - vl < 40 || vb - vt < 40) return nullptr;

    const auto poly = plateW > 0 ? chromegeom::lShapePolygon((float)(vl - plateW), (float)vt, (float)vr, (float)vb, (float)plateW, (float)plateH, radius, smoothing)
                                 : chromegeom::squirclePolygon((float)vl, (float)vt, (float)vr, (float)vb, radius, smoothing);
    if (poly.size() < 3) return nullptr;
    std::vector<POINT> pts; pts.reserve(poly.size());
    for (const auto& p : poly) pts.push_back({ (LONG)std::lround(p.x), (LONG)std::lround(p.y) });
    HRGN shape = CreatePolygonRgn(pts.data(), (int)pts.size(), WINDING);
    if (!shape) return nullptr;

    // Win32's GetWindowRect often includes transparent resizing margins outside DWM's visible frame.
    // Only keep these margins where the window's sides are straight. Never OR in the complete outer
    // rectangle: that would undo our corner clipping and produce a square halo at all four corners.
    // A smoothed corner reaches radius * (1 + smoothing) along each edge, so the rails must start past THAT, not past the plain radius.
    const int reach = (int)std::ceil(radius * (1.0f + std::max(0.0f, smoothing))) + 1;
    const int insetX = std::min((vr - vl) / 2, std::max(2, reach));
    const int insetY = std::min((vb - vt) / 2, std::max(2, reach));
    auto addRail = [&](int l, int t, int r, int b) {
        l = std::clamp(l, 0, W); r = std::clamp(r, 0, W);
        t = std::clamp(t, 0, H); b = std::clamp(b, 0, H);
        if (l >= r || t >= b) return;
        HRGN rail = CreateRectRgn(l, t, r, b);
        if (rail) {
            CombineRgn(shape, shape, rail, RGN_OR);
            DeleteObject(rail);
        }
    };
    addRail(vl + insetX, 0, vr - insetX, vt);  // top resize strip
    addRail(vl + insetX, vb, vr - insetX, H);  // bottom
    addRail(0, vt + insetY, vl, vb - insetY); // left
    addRail(vr, vt + insetY, W, vb - insetY); // right
    return shape;
}

// Windows 11 rounds every window's corners by itself (8 px). While our region is in charge of the shape, that rounding is
// switched off (else its wedges would show under the plate); the window's previous setting is put back afterwards.
void setCornerPref(Skin& s, bool noRound) {
    if (noRound) {
        if (s.cornerSet || !IsWindow(s.target)) return;
        DWORD prev = 0;
        if (FAILED(DwmGetWindowAttribute(s.target, DWMWA_WINDOW_CORNER_PREFERENCE, &prev, sizeof(prev))) || prev == 1) prev = 0;   // (1 = a leftover of ours: the default is what a window gets back, never "do not round")
        DWORD v = 1;                                         // DWMWCP_DONOTROUND
        if (SUCCEEDED(DwmSetWindowAttribute(s.target, DWMWA_WINDOW_CORNER_PREFERENCE, &v, sizeof(v)))) { s.cornerSet = true; s.cornerPrev = prev; SetPropW(s.target, CORNER_PROP, (HANDLE)1); }
    } else if (s.cornerSet) {
        s.cornerSet = false;
        if (IsWindow(s.target)) {
            DWORD p = (s.cornerPrev == 1) ? 0u : s.cornerPrev;
            DwmSetWindowAttribute(s.target, DWMWA_WINDOW_CORNER_PREFERENCE, &p, sizeof(p));
            RemovePropW(s.target, CORNER_PROP);
        }
    }
}

// Windows 11 draws a 1 px border around every window OUTSIDE the window region, so it ignores our squircle and shows up as a square
// grey L in each corner. While the region is ours the border is switched off (DWMWA_COLOR_NONE); the old colour is put back after.
// (Windows 10 has no such attribute: the call just fails, which is fine.)
void setBorder(Skin& s, bool none) {
    if (none) {
        if (s.borderSet || !IsWindow(s.target)) return;
        DWORD prev = DWMWA_COLOR_DEFAULT;
        if (FAILED(DwmGetWindowAttribute(s.target, DWMWA_BORDER_COLOR, &prev, sizeof(prev))) || prev == DWMWA_COLOR_NONE) prev = DWMWA_COLOR_DEFAULT;
        DWORD v = DWMWA_COLOR_NONE;
        const HRESULT hr = DwmSetWindowAttribute(s.target, DWMWA_BORDER_COLOR, &v, sizeof(v));
        if (CHROME_LOG) { char cls[64] = {}; GetClassNameA(s.target, cls, 64); chromeLog("border %p cls=%s win11=%d hr=0x%08lx prev=0x%08lx", (void*)s.target, cls, (int)isWin11(), (unsigned long)hr, (unsigned long)prev); }
        if (SUCCEEDED(hr)) { s.borderSet = true; s.borderPrev = prev; SetPropW(s.target, BORDER_PROP, (HANDLE)1); }
    } else if (s.borderSet) {
        s.borderSet = false;
        if (IsWindow(s.target)) {
            DWORD p = (s.borderPrev == DWMWA_COLOR_NONE) ? (DWORD)DWMWA_COLOR_DEFAULT : s.borderPrev;
            DwmSetWindowAttribute(s.target, DWMWA_BORDER_COLOR, &p, sizeof(p));
            RemovePropW(s.target, BORDER_PROP);
        }
    }
}

void logRgnState(const Skin& s, const Geo* g, const char* why);

// Takes OUR region off the window, whatever state the bookkeeping flags are in. Ownership is "we installed a region and have not removed it" (rgnOwned) or
// "an earlier run of ours left the RGN_PROP marker"; it does NOT depend on rgnApplied (= verified effective), which a failed check clears while the region is
// still installed. A region the app has since replaced by one of its own (different bounding box) is left alone.
void removeOwnRegion(Skin& s, const char* why) {
    const bool alive = IsWindow(s.target) != 0;
    const bool had = s.rgnOwned || (alive && GetPropW(s.target, RGN_PROP) != nullptr);
    s.rgnApplied = false; s.rgnSig = 0;
    if (!had) return;
    bool removed = false;
    if (alive) {
        bool ours = true, present = true;
        if (HRGN tmp = CreateRectRgn(0, 0, 0, 0)) {
            if (GetWindowRgn(s.target, tmp) == ERROR) present = false;                      // nothing installed any more
            else if (s.rgnBoxValid) { RECT b{}; GetRgnBox(tmp, &b); ours = EqualRect(&b, &s.rgnBox) != 0; }
            DeleteObject(tmp);
        }
        if (present && ours) { SetWindowRgn(s.target, nullptr, TRUE); removed = true; }
        RemovePropW(s.target, RGN_PROP);
        if (CHROME_LOG) chromeLog("rgn-remove %p why=%s present=%d ours=%d removed=%d", (void*)s.target, why, (int)present, (int)ours, (int)removed);
    }
    s.rgnOwned = false; s.rgnBoxValid = false;
}

void clearRgn(Skin& s, const char* why = "clear") {
    removeOwnRegion(s, why);
    setCornerPref(s, false);
    setBorder(s, false);
}

// Verify all FOUR corners, not just the bottom pair: some apps overwrite the custom region.
// Checking only the bottom corners allowed square top corners to go unnoticed.
bool rgnEffective(HWND t, const Geo& g) {
    HRGN tmp = CreateRectRgn(0, 0, 0, 0);
    if (!tmp) return false;
    bool ok = false;
    if (GetWindowRgn(t, tmp) != ERROR) {
        const int vl = (int)(g.fr.left - g.wr.left), vr = (int)(g.fr.right - g.wr.left);
        const int vt = (int)(g.fr.top - g.wr.top), vb = (int)(g.fr.bottom - g.wr.top);
        ok = g.radius < 4.0f ||
             (!PtInRegion(tmp, vl, vt) && !PtInRegion(tmp, vr - 1, vt) &&
              !PtInRegion(tmp, vl, vb - 1) && !PtInRegion(tmp, vr - 1, vb - 1));
    }
    DeleteObject(tmp);
    return ok;
}

// One line with everything that decides what the user sees at a corner: the window's real region (type, box, all four corner memberships), the two DWM
// attributes we write (HRESULT of reading them back + value), our own bookkeeping flags, and the window kind. Written when something changes only.
void logRgnState(const Skin& s, const Geo* g, const char* why) {
    if (!CHROME_LOG) return;
    HWND t = s.target;
    char cls[64] = {}; GetClassNameA(t, cls, 64);
    RECT wr{}, fr{};
    if (g) { wr = g->wr; fr = g->fr; } else frameRect(t, fr, wr);
    RECT rb{}; int rtype = 0; int c[4] = { -1, -1, -1, -1 };
    if (HRGN tmp = CreateRectRgn(0, 0, 0, 0)) {
        rtype = GetWindowRgn(t, tmp);
        if (rtype != ERROR) {
            GetRgnBox(tmp, &rb);
            const int vl = (int)(fr.left - wr.left), vr = (int)(fr.right - wr.left), vt = (int)(fr.top - wr.top), vb = (int)(fr.bottom - wr.top);
            c[0] = PtInRegion(tmp, vl, vt) ? 1 : 0;      c[1] = PtInRegion(tmp, vr - 1, vt) ? 1 : 0;
            c[2] = PtInRegion(tmp, vl, vb - 1) ? 1 : 0;  c[3] = PtInRegion(tmp, vr - 1, vb - 1) ? 1 : 0;
        }
        DeleteObject(tmp);
    }
    DWORD cp = 0xFFFF, bc = 0; const HRESULT hc = DwmGetWindowAttribute(t, DWMWA_WINDOW_CORNER_PREFERENCE, &cp, sizeof(cp));
    const HRESULT hb = DwmGetWindowAttribute(t, DWMWA_BORDER_COLOR, &bc, sizeof(bc));
    chromeLog("rgnstate %p why=\"%s\" cls=%s chromium=%d win11=%d dpiVirt=%d zoomed=%d | noRgn=%d applied=%d owned=%d fails=%d wantRgn=%d radius=%.1f smooth=%.2f | wr=[%ld,%ld,%ld,%ld] fr=[%ld,%ld,%ld,%ld] | rgnType=%d rgnBox=[%ld,%ld,%ld,%ld] corners tl=%d tr=%d bl=%d br=%d (1=window pixel, 0=cut, -1=no region) | cornerPref hr=0x%08lx v=%lu set=%d | border hr=0x%08lx v=0x%08lx set=%d",
              (void*)t, why, cls, (int)s.chromium, (int)isWin11(), (int)dpiVirtualized(t), g ? (int)g->zoomed : -1,
              (int)s.noRgn, (int)s.rgnApplied, (int)s.rgnOwned, s.rgnFails, g ? (int)g->wantRgn : -1, g ? (double)g->radius : 0.0, g ? (double)g->smoothing : 0.0,
              wr.left, wr.top, wr.right, wr.bottom, fr.left, fr.top, fr.right, fr.bottom,
              rtype, rb.left, rb.top, rb.right, rb.bottom, c[0], c[1], c[2], c[3],
              (unsigned long)hc, (unsigned long)cp, (int)s.cornerSet, (unsigned long)hb, (unsigned long)bc, (int)s.borderSet);
}

// This window cannot take our region (the app owns one itself, or it keeps replacing ours). The squircle is then NOT applied to it: that is a real limitation
// of clipping a foreign window and it is recorded here with its reason instead of being a silent flag flip. Everything we changed on the window is put back.
void giveUpRgn(Skin& s, const Geo& g, const char* why) {
    logRgnState(s, &g, why);
    chromeLog("GIVE-UP %p squircle region NOT applied: %s", (void*)s.target, why);
    s.noRgn = true;
    clearRgn(s, "give-up");
}

void applyRgn(Skin& s, const Geo& g, bool redraw, uint64_t sig) {
    if (!s.rgnChecked) {                                     // never take over a region that another app set for itself
        s.rgnChecked = true;
        HRGN tmp = CreateRectRgn(0, 0, 0, 0);
        const int r = GetWindowRgn(s.target, tmp);
        DeleteObject(tmp);
        if (r != ERROR && !GetPropW(s.target, RGN_PROP)) { giveUpRgn(s, g, "the application already owns a window region"); return; }
    }
    HRGN rgn = buildRegion(g.wr, g.fr, 0, 0, g.radius, g.smoothing);
    if (!rgn) return;
    setCornerPref(s, true);
    setBorder(s, true);
    if (SetWindowRgn(s.target, rgn, redraw ? TRUE : FALSE)) {            // the system owns rgn now
        s.rgnOwned = true; s.rgnApplied = true; s.rgnSig = sig; s.rgnRedraw = redraw; s.rgnAt = GetTickCount64();
        SetPropW(s.target, RGN_PROP, (HANDLE)1);
        s.rgnBoxValid = false;
        if (HRGN tmp = CreateRectRgn(0, 0, 0, 0)) {                      // remember what we installed, to tell it from a region the app installs later
            if (GetWindowRgn(s.target, tmp) != ERROR && GetRgnBox(tmp, &s.rgnBox) != 0) s.rgnBoxValid = true;
            DeleteObject(tmp);
        }
        const bool effective = g.radius < 4.0f || rgnEffective(s.target, g);   // all FOUR corners must be cut
        if (CHROME_LOG && (redraw || !effective)) logRgnState(s, &g, effective ? "region applied" : "region applied but NOT effective");   // (redraw = settled: not once per frame of a resize)
        if (!effective) {                                                // it did not take: take OUR region off again (it IS still installed) and give the native look back
            ++s.rgnFails;
            if (s.rgnFails >= 3) giveUpRgn(s, g, "the region does not take on this window (3 tries)");
            else clearRgn(s, "not effective");
        } else s.rgnFails = 0;
    } else { DeleteObject(rgn); chromeLog("SetWindowRgn FAILED %p err=%lu", (void*)s.target, (unsigned long)GetLastError()); }
}

// ======================================================================================================================
//  overlay windows
// ======================================================================================================================
bool ovCreate(Ov& o, const wchar_t* cls, bool clickThrough) {
    if (o.hwnd) return true;
    DWORD ex = WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;
    if (clickThrough) ex |= WS_EX_TRANSPARENT;
    o.hwnd = CreateWindowExW(ex, cls, L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, g_inst, nullptr);
    if (!o.hwnd) return false;
    if (CAPTURABLE_OVERLAYS) g_excl = false;
    else if (!SetWindowDisplayAffinity(o.hwnd, 0x11 /*WDA_EXCLUDEFROMCAPTURE*/)) g_excl = false;   // before Windows 10 2004: our own pixels cannot be left out of a capture
    return true;
}

bool ovSurface(Ov& o, int w, int h) {
    if (w < 1 || h < 1) return false;
    if (o.dib && o.sw == w && o.sh == h) return true;
    if (o.dc && o.old) SelectObject(o.dc, o.old);
    if (o.dib) { DeleteObject(o.dib); o.dib = nullptr; }
    if (!o.dc) { HDC sdc = GetDC(nullptr); o.dc = CreateCompatibleDC(sdc); ReleaseDC(nullptr, sdc); }
    if (!o.dc) return false;
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w; bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    o.dib = CreateDIBSection(o.dc, &bi, DIB_RGB_COLORS, &o.bits, nullptr, 0);
    if (!o.dib) return false;
    o.old = SelectObject(o.dc, o.dib);
    o.sw = w; o.sh = h;
    return true;
}

void ovPresent(Ov& o, int x, int y) {
    if (!o.hwnd || !o.dib) return;
    HDC scr = GetDC(nullptr);
    POINT dst{ x, y }, src{ 0, 0 }; SIZE sz{ o.sw, o.sh };
    BLENDFUNCTION bf{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    UpdateLayeredWindow(o.hwnd, scr, &dst, &sz, o.dc, &src, 0, &bf, ULW_ALPHA);
    ReleaseDC(nullptr, scr);
    o.px = x; o.py = y; o.painted = true;
}

void ovShow(Ov& o) {
    if (!o.hwnd || o.shown) return;
    SetWindowPos(o.hwnd, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    o.shown = true;
}
void ovHide(Ov& o) { if (o.hwnd && o.shown) { ShowWindow(o.hwnd, SW_HIDE); o.shown = false; } }
void ovDestroy(Ov& o) {
    if (o.hwnd) { SetWindowLongPtrW(o.hwnd, GWLP_USERDATA, 0); DestroyWindow(o.hwnd); o.hwnd = nullptr; }
    if (o.dc && o.old) SelectObject(o.dc, o.old);
    if (o.dib) DeleteObject(o.dib);
    if (o.dc) DeleteDC(o.dc);
    o = Ov{};
}

// Where the overlays belong for the geometry in s.geo.
void wantedPos(const Skin& s, int& dx, int& dy, int& bx, int& by) {
    const Geo& g = s.geo;
    const int M = (int)std::lround(EDGE_M * g.sc);
    dx = g.fr.left - M; dy = g.fr.top - M;                  // the hairline surrounds the window ...
    bx = g.fr.right - g.capW; by = g.fr.top;            // ... and the cover (with the lights) sits on the native buttons at its top-right corner                      // ... and the title bar lies exactly over its title strip
}

// Moves BOTH overlays in one batched call (one composition step: they can never be a frame apart from each other).
void placeOverlays(Skin& s) {
    int dx, dy, bx, by; wantedPos(s, dx, dy, bx, by);
    struct Mv { Ov* o; int x, y; } mv[2]; int n = 0;
    if (s.deco.hwnd && s.deco.shown && (s.deco.px != dx || s.deco.py != dy)) mv[n++] = { &s.deco, dx, dy };
    if (s.bar.hwnd && s.bar.shown && (s.bar.px != bx || s.bar.py != by))     mv[n++] = { &s.bar, bx, by };
    if (!n) return;
    const UINT fl = SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER;
    HDWP dp = BeginDeferWindowPos(n);
    bool ok = dp != nullptr;
    for (int i = 0; i < n && ok; ++i) { dp = DeferWindowPos(dp, mv[i].o->hwnd, nullptr, mv[i].x, mv[i].y, 0, 0, fl); ok = dp != nullptr; }
    if (ok) EndDeferWindowPos(dp);
    else for (int i = 0; i < n; ++i) SetWindowPos(mv[i].o->hwnd, nullptr, mv[i].x, mv[i].y, 0, 0, fl);
    for (int i = 0; i < n; ++i) { mv[i].o->px = mv[i].x; mv[i].o->py = mv[i].y; }
}

// The overlays sit directly above the window, deco on top: [deco, bar, target]. Any window in front of the target therefore
// also covers its overlays. Cheap to call: it only touches z-order when something is off.
void stack(Skin& s) {
    Ov* vis[2]; int n = 0;
    for (Ov* o : { &s.deco, &s.bar }) if (o->hwnd && o->shown) vis[n++] = o;
    if (!n) return;
    const bool tm = isTopmost(s.target);
    bool ok = GetWindow(s.target, GW_HWNDPREV) == vis[n - 1]->hwnd;
    for (int i = n - 1; i > 0 && ok; --i) ok = GetWindow(vis[i]->hwnd, GW_HWNDPREV) == vis[i - 1]->hwnd;
    for (int i = 0; i < n && ok; ++i) ok = (isTopmost(vis[i]->hwnd) == tm);
    if (ok) return;
    HWND x = GetWindow(s.target, GW_HWNDPREV);                            // the window just in front of the target (not one of ours)
    while (x && (x == s.bar.hwnd || x == s.deco.hwnd)) x = GetWindow(x, GW_HWNDPREV);
    HWND after;
    if (tm) after = x ? x : HWND_TOPMOST;                                 // a topmost target: stay inside the topmost band
    else {
        // An ordinary target whose neighbour in front is a topmost window (the taskbar, say) is the top of the ordinary band:
        // "top of the ordinary band" IS directly above it. (Inserting after a topmost window would make our windows topmost.)
        after = (x && !isTopmost(x)) ? x : HWND_TOP;
        for (int i = 0; i < n; ++i)
            if (isTopmost(vis[i]->hwnd)) SetWindowPos(vis[i]->hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }
    for (int i = 0; i < n; ++i) {
        SetWindowPos(vis[i]->hwnd, after, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        after = vis[i]->hwnd;
    }
}

// ======================================================================================================================
//  painting (GDI+ straight into the overlay's DIB, premultiplied alpha)
// ======================================================================================================================
void addPoly(Gdiplus::GraphicsPath& path, float l, float t, float r, float b, float radius, float smoothing) {
    const auto poly = chromegeom::squirclePolygon(l, t, r, b, radius, smoothing);
    std::vector<Gdiplus::PointF> pts; pts.reserve(poly.size());
    for (const auto& p : poly) pts.emplace_back(p.x, p.y);
    if (pts.size() >= 3) path.AddPolygon(pts.data(), (INT)pts.size());
}

// The same for the plate + body outline (plate = the left `plateW` x `plateH` of [l, t, r, b]).
void addShape(Gdiplus::GraphicsPath& path, float l, float t, float r, float b, float plateW, float plateH, float radius, float smoothing) {
    const auto poly = chromegeom::lShapePolygon(l, t, r, b, plateW, plateH, radius, smoothing);
    std::vector<Gdiplus::PointF> pts; pts.reserve(poly.size());
    for (const auto& p : poly) pts.emplace_back(p.x, p.y);
    if (pts.size() >= 3) path.AddPolygon(pts.data(), (INT)pts.size());
}

// Intentionally no decorative edge overlay. The previous paintDeco() filled the cut-out corners
// with black wedges and traced the whole squircle with a dark pen. Those pixels themselves looked
// like a rectangular shadow/outline around the clipped window, especially at bottom corners.
// Native DWM border suppression is controlled separately by setBorder().

bool dotEnabled(const Geo& g, int i) { return i == 0 || (i == 1 && g.canMin) || (i == 2 && g.canMax); }

// The COVER: one small surface at the window's top-right corner. It hides the native min / max / close buttons (it is exactly their size
// and as opaque as the title bar around them: the colour is read from the live window, row by row, from the column just left of the
// cover) and carries our three lights. The window itself is never touched; everything else of it is the real app.
void paintBar(Skin& s, const Geo& g) {
    const int W = std::max(1, g.capW), h = std::max(1, g.plateH);
    const float sc = g.sc;
    Ov& o = s.bar;
    if (!ovSurface(o, W, h)) return;
    std::vector<POINT> hitPts;                                      // the same outline, for the cover's hit-test region (empty = plain rectangle)
    {   // 1. the shape as pure coverage: a rectangle whose TOP-RIGHT corner is the window's corner (the corner the window REALLY has: visRadius)
        using namespace Gdiplus;
        Bitmap bmp(W, h, W * 4, PixelFormat32bppPARGB, (BYTE*)o.bits);
        Graphics gr(&bmp);
        gr.SetSmoothingMode(SmoothingModeAntiAlias);
        gr.Clear(Color(0, 0, 0, 0));
        SolidBrush white(Color(255, 255, 255, 255));
        // The cover is cut out of the SAME outline as the window region and the edge ring (the whole visible frame, its top-right corner
        // is ours), so its corner can never stick out past the window's squircle (it used to use its own, differently clamped, curve).
        const int FW = g.fr.right - g.fr.left, FH = g.fr.bottom - g.fr.top;
        const float R = (FW > W && FH > 0) ? g.visRadius : std::min(g.visRadius, (float)h);
        if (R >= 1.0f) {
            gr.SetClip(RectF(0.0f, 0.0f, (float)W, (float)h));
            const auto poly = (FW > W && FH > 0) ? chromegeom::squirclePolygon((float)(W - FW), 0.0f, (float)W, (float)FH, R, g.visSmooth)
                                                 : chromegeom::squirclePolygon(-4.0f * R, 0.0f, (float)W, (float)h + 2.0f * R, R, g.visSmooth);
            std::vector<PointF> pts; pts.reserve(poly.size());
            for (const auto& p : poly) { pts.emplace_back(p.x, p.y); hitPts.push_back({ (LONG)std::lround(p.x), (LONG)std::lround(p.y) }); }
            gr.FillPolygon(&white, pts.data(), (INT)pts.size());
        } else gr.FillRectangle(&white, 0, 0, W, h);
    }
    {   // 2. colour: the title bar's own, per row (a gradient / Mica title bar carries on into the cover without a step)
        const uint32_t plate = rowColor(s, std::max(2, (int)std::lround(3.0f * sc)), s.rowW);
        const int rowOff = std::min(h - 1, std::max(1, (int)std::lround(3.0f * sc)));      // the top rows are the window's top border line: not copied
        uint32_t* px = (uint32_t*)o.bits;
        const bool pic = s.snapW > 0 && s.snapH > 0 && s.snap.size() >= (size_t)s.snapW * (size_t)s.snapH;
        for (int y = 0; y < h; ++y) {
            uint32_t c = plate;
            if (pic) {
                const int yy = std::clamp(std::max(y, rowOff), 0, s.snapH - 1);
                c = s.snap[(size_t)yy * (size_t)s.snapW + (size_t)(s.snapW - 1)] & 0xFFFFFFu;   // the column just left of the cover
            }
            for (int x = 0; x < W; ++x) {
                uint32_t& d = px[(size_t)y * (size_t)W + (size_t)x];
                const uint32_t a = d >> 24;
                d = a ? chromegeom::premul(c, a) : 0u;
            }
        }
    }
    {   // 3. the lights
        using namespace Gdiplus;
        Bitmap bmp(W, h, W * 4, PixelFormat32bppPARGB, (BYTE*)o.bits);
        Graphics gr(&bmp);
        gr.SetSmoothingMode(SmoothingModeAntiAlias);
        const auto d = chromegeom::lightsLayoutRight(W, h, sc);
        struct C { BYTE r, g, b; };
        const C fill[3]   = { { 255, 95, 87 }, { 254, 188, 46 }, { 40, 200, 64 } };
        const C border[3] = { { 226, 70, 63 }, { 222, 161, 35 }, { 26, 171, 41 } };
        const C offFill   = s.dark ? C{ 77, 77, 77 }    : C{ 205, 205, 205 };
        const C offBorder = s.dark ? C{ 100, 100, 100 } : C{ 180, 180, 180 };
        const bool lit = g.active || s.hot;
        for (int i = 0; i < 3; ++i) {
            const bool on = lit && dotEnabled(g, i);
            C f = on ? fill[i] : offFill, bd = on ? border[i] : offBorder;
            if (on && s.press == i) f = { (BYTE)(f.r * 0.78f), (BYTE)(f.g * 0.78f), (BYTE)(f.b * 0.78f) };
            const float r = d.radius;
            SolidBrush fb(Color(255, f.r, f.g, f.b));
            gr.FillEllipse(&fb, d.cx[i] - r, d.cy - r, 2 * r, 2 * r);
            Pen bp(Color(255, bd.r, bd.g, bd.b), 1.0f);
            gr.DrawEllipse(&bp, d.cx[i] - r + 0.5f, d.cy - r + 0.5f, 2 * r - 1.0f, 2 * r - 1.0f);
        }
        if (s.hot) {                                              // macOS shows the glyphs on all three while the pointer is on the group
            const float k = d.radius * 0.43f;
            Pen gp(Color(200, 60, 15, 10), 1.3f * sc);
            gp.SetStartCap(LineCapRound); gp.SetEndCap(LineCapRound);
            gr.DrawLine(&gp, d.cx[0] - k, d.cy - k, d.cx[0] + k, d.cy + k);
            gr.DrawLine(&gp, d.cx[0] - k, d.cy + k, d.cx[0] + k, d.cy - k);
            if (g.canMin) {
                Pen mp(Color(200, 100, 60, 0), 1.3f * sc); mp.SetStartCap(LineCapRound); mp.SetEndCap(LineCapRound);
                gr.DrawLine(&mp, d.cx[1] - k, d.cy, d.cx[1] + k, d.cy);
            }
            if (g.canMax) {
                Pen xp(Color(200, 5, 70, 12), 1.3f * sc); xp.SetStartCap(LineCapRound); xp.SetEndCap(LineCapRound);
                if (g.zoomed) gr.DrawRectangle(&xp, d.cx[2] - k * 0.85f, d.cy - k * 0.85f, k * 1.7f, k * 1.7f);
                else { gr.DrawLine(&xp, d.cx[2] - k, d.cy, d.cx[2] + k, d.cy); gr.DrawLine(&xp, d.cx[2], d.cy - k, d.cx[2], d.cy + k); }
            }
        }
    }
    ovPresent(o, g.fr.right - W, g.fr.top);
    // The cover takes the mouse (it sits on what were the native buttons), but only inside the window's real outline: the cut-away corner wedge is NOT part
    // of its region, so a click there reaches whatever is really behind the window instead of an invisible rectangle.
    Hash64 rh; rh.add(W).add(h).addF(g.visRadius).addF(g.visSmooth).add((int64_t)(g.fr.right - g.fr.left)).add((int64_t)(g.fr.bottom - g.fr.top));
    if (rh.v != s.barRgnSig) {
        s.barRgnSig = rh.v;
        HRGN rg = CreateRectRgn(0, 0, W, h);
        if (rg && hitPts.size() >= 3) {
            if (HRGN shape = CreatePolygonRgn(hitPts.data(), (int)hitPts.size(), WINDING)) {
                if (CombineRgn(rg, rg, shape, RGN_AND) == ERROR) { DeleteObject(rg); rg = CreateRectRgn(0, 0, W, h); }   // (could not intersect: plain rectangle)
                DeleteObject(shape);
            }
        }
        if (!rg || !SetWindowRgn(o.hwnd, rg, FALSE)) { if (rg) DeleteObject(rg); }
    }
}

// ======================================================================================================================
//  bar window: the lights react to the mouse; the rest of the plate is a title bar (drag, double-click)
// ======================================================================================================================
void doAction(const Skin& s, int dot) {
    HWND t = s.target;
    if (!dotEnabled(s.geo, dot) || !IsWindow(t)) return;
    // These work on any window, whatever UI engine draws it: no native button is involved.
    switch (dot) {
        case 0: PostMessageW(t, WM_SYSCOMMAND, SC_CLOSE, 0); break;
        case 1: ShowWindowAsync(t, SW_MINIMIZE); break;
        case 2: ShowWindowAsync(t, IsZoomed(t) ? SW_RESTORE : SW_MAXIMIZE); break;
        default: break;
    }
}

LRESULT CALLBACK skinProc(HWND h, UINT m, WPARAM wp, LPARAM lp) {          // deco: visual only
    if (m == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    if (m == WM_NCHITTEST) return HTTRANSPARENT;
    return DefWindowProcW(h, m, wp, lp);
}

LRESULT CALLBACK barProc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    HWND t = (HWND)GetWindowLongPtrW(h, GWLP_USERDATA);
    Skin* s = nullptr;
    if (t) { auto it = g_skins.find(t); if (it != g_skins.end()) s = &it->second; }
    auto layout = [&]() { return chromegeom::lightsLayoutRight(s->geo.capW, s->geo.plateH, s->geo.sc); };
    auto dotUnder = [&](LPARAM l) -> int {
        if (!s) return -1;
        return chromegeom::dotAt(layout(), (float)(short)LOWORD(l), (float)(short)HIWORD(l));
    };
    auto inPill = [&](LPARAM l) -> bool {
        if (!s) return false;
        const auto d = layout();
        const float x = (float)(short)LOWORD(l), y = (float)(short)HIWORD(l);
        return x >= d.cx[0] - d.pitch / 2.0f && x <= d.cx[2] + d.pitch / 2.0f && y >= 0.0f && y < (float)s->geo.plateH;
    };
    switch (m) {
        case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
        case WM_SETCURSOR: SetCursor(LoadCursorW(nullptr, IDC_ARROW)); return TRUE;
        case WM_MOUSEMOVE:
            if (s) {
                const bool pill = inPill(lp);
                if (pill != s->hot) { s->hot = pill; paintBar(*s, s->geo); }
                if (!s->tracking) { TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, h, 0 }; TrackMouseEvent(&tme); s->tracking = true; }
            }
            return 0;
        case WM_MOUSELEAVE:
            if (s) { s->tracking = false; if (s->hot && s->press < 0) { s->hot = false; paintBar(*s, s->geo); } }
            return 0;
        case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK:
            if (s) {
                const int dot = dotUnder(lp);
                if (dot >= 0 && dotEnabled(s->geo, dot)) { s->press = dot; SetCapture(h); paintBar(*s, s->geo); }
            }
            return 0;
        case WM_LBUTTONUP:
            if (s && s->press >= 0) {
                const int was = s->press; s->press = -1;
                if (GetCapture() == h) ReleaseCapture();
                const int dot = dotUnder(lp);
                POINT cur; GetCursorPos(&cur);
                if (WindowFromPoint(cur) != h) s->hot = false;
                paintBar(*s, s->geo);
                if (dot == was) doAction(*s, was);
            }
            return 0;
        case WM_CAPTURECHANGED:
            if (s && s->press >= 0) { s->press = -1; paintBar(*s, s->geo); }
            return 0;
        default: break;
    }
    return DefWindowProcW(h, m, wp, lp);
}

// ======================================================================================================================
//  keeping one window's skin in step with the window
// ======================================================================================================================
void hideAll(Skin& s) { ovHide(s.deco); ovHide(s.bar); s.hot = false; s.press = -1; }

void releaseSkin(Skin& s) {
    if (s.shiftTotal && IsWindow(s.target) && IsZoomed(s.target)) {               // a maximised window we moved right gets its place back
        RECT r{}; if (GetWindowRect(s.target, &r)) SetWindowPos(s.target, nullptr, r.left - s.shiftTotal, r.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        s.shiftTotal = 0;
    }
    clearRgn(s);
    ovDestroy(s.deco); ovDestroy(s.bar);
}

// THE fast path, used while a window is dragged. Two cheap calls, then one batched move of both overlays. No cross-process
// messages, no measuring, no painting. Returns false when the window's SIZE changed (that needs a full sync).
bool follow(Skin& s, ULONGLONG now) {
    if (!s.geoOK) return false;
    HWND t = s.target;
    RECT wr{}, fr{};
    if (!frameRect(t, fr, wr)) return false;
    Geo& g = s.geo;
    if (fr.right - fr.left != g.fr.right - g.fr.left || fr.bottom - fr.top != g.fr.bottom - g.fr.top) return false;
    if ((IsZoomed(t) != 0) != g.zoomed) return false;
    const int dx = fr.left - g.fr.left, dy = fr.top - g.fr.top;
    if (!dx && !dy) return true;
    OffsetRect(&g.fr, dx, dy); OffsetRect(&g.wr, dx, dy);
    if (g.hasCl) OffsetRect(&g.cl, dx, dy);
    s.wX = fr.left; s.wY = fr.top; s.moveAt = now;
    placeOverlays(s);
    stack(s);
    return true;
}

// false = drop this skin (the window is gone, or Spaces took it).
bool syncSkin(Skin& s) {
    HWND t = s.target;
    if (s.gone || !IsWindow(t)) return false;
    if (GetPropW(t, SPACED_PROP)) return false;
    const ULONGLONG now = GetTickCount64();
    s.fullAt = now;
    if (!IsWindowVisible(t) || IsIconic(t) || isCloaked(t)) { hideAll(s); s.geoOK = false; return true; }

    Geo g;
    if (!measure(s, g, now)) { hideAll(s); s.geoOK = false; return true; }
    const int ww = g.wr.right - g.wr.left, wh = g.wr.bottom - g.wr.top;
    const bool resized = (ww != s.wW || wh != s.wH);
    const bool modeChanged = (g.zoomed != s.zoomed || g.sc != s.sc);
    if (resized || modeChanged) s.sizeAt = now;
    if (g.fr.left != s.wX || g.fr.top != s.wY || resized) s.moveAt = now;
    if (g.sc != s.sc && s.sc != 0) {
        s.barLocked = false; s.barVotes = 0; s.barTries = 0; s.barH = 0;
        const float k = g.sc / s.sc;                                           // keep what was measured, scaled: no flicker back to a guess while it is measured again
        s.capBarH = (int)std::lround((float)s.capBarH * k); s.capClW = (int)std::lround((float)s.capClW * k);
        s.capProbed = false; s.capFails = 0; s.capAt = now + 150;
    }
    if (modeChanged && s.wW != 0) { s.probed = false; s.probeFails = 0; s.probeAt = now + 150; s.sampleDueAt = now + 150; s.capProbed = false; s.capFails = 0; s.capAt = now + 150; }
    if (g.zoomed != s.zoomed) s.sampleDueAt = now + 150;                       // the title strip looks different now
    s.wW = ww; s.wH = wh; s.wX = g.fr.left; s.wY = g.fr.top; s.zoomed = g.zoomed; s.sc = g.sc;
    if (g.active != s.lastActive) { s.lastActive = g.active; s.sampleDueAt = now + 160; }   // the bar changes colour when the window (de)activates: look again once it has repainted

    if (g.fullscreen) { hideAll(s); clearRgn(s); s.geo = g; s.geoOK = false; return true; }   // full screen: no plate, no cut, no corners

    const bool wantBar = g_buttons.load();
    const bool moving = (now - s.moveAt) < MOVE_SETTLE_MS;
    const bool settled = (now - s.sizeAt) >= RESIZE_SETTLE_MS;

    // ---- the native button positions of an app-drawn title bar (a refinement; the fallbacks in measure() already work) ----
    if (wantBar && !g.standard && !s.probed && s.probeAt && now >= s.probeAt && g_probeBudget > 0 && !dpiVirtualized(t)) {
        --g_probeBudget; s.probeAt = 0;
        int rr = 0, rt = 0, pw = 0, ph = 0;
        if (probeButtons(t, g.fr, g.sc, rr, rt, pw, ph)) { s.probed = true; s.relR = rr; s.relT = rt; s.pw = pw; s.ph = ph; s.probeFails = 0; measure(s, g, now); }
        else if (++s.probeFails < 3) s.probeAt = now + 1500;                     // a few more tries, then the standard size is used for good
    }

    // ---- the real title bar height and button block of an app-drawn bar (the window's own drag map; a few tries, then the fallbacks stay) ----
    if (wantBar && !g.standard && !s.capProbed && s.capFails < 3 && now >= s.capAt && !moving && g_probeBudget > 0 && !dpiVirtualized(t)) {
        --g_probeBudget; s.capAt = now + (s.capFails == 0 ? 400ULL : 1500ULL);
        int bh = 0, cw = 0;
        if (probeCaption(t, g.fr, g.sc, bh, cw)) {
            s.capProbed = true; s.capFails = 0; s.capBarH = bh; s.capClW = cw;
            s.barH = 0; s.barLocked = true;                                    // (the colour-based height is not needed any more)
            s.sampleDueAt = now;                                               // the picture is taken again at the right height
            measure(s, g, now);
        } else ++s.capFails;
    }

    // ---- colours (never while the window is moving: that is a screen read) ----
    if (wantBar && !moving) {
        const bool due = s.sampleDueAt && now >= s.sampleDueAt;
        const bool stale = !s.haveBg || due || now - s.sampleAt > (g.active ? 1500ULL : 3000ULL) || (settled && (s.rowW != g.fr.right - g.fr.left - g.capW || s.snapH != std::max(8, std::min(g.plateH, (int)(g.fr.bottom - g.fr.top)))));   // (the picture of the title bar is refreshed a few times a second)
        if (stale) {
            const bool had = s.haveBg;
            const bool got = sampleBg(s, g, now, !had || due);
            if (got || !due) s.sampleDueAt = 0;                                   // a covered window that could not be read yet is asked again
            if (got) measure(s, g, now);                                           // the bar now has a picture (and maybe a new height): measure again
        }
    }

    // ---- window region: custom corners only. It exists only while the squircle is on, the window is not maximised / full screen and the app lets us (noRgn). ----
    if (!g.wantRgn) clearRgn(s, s.noRgn ? "noRgn" : "squircle off / maximised / full screen");   // ownership-based: removes our region even if it was never verified
    else if (!s.noRgn) {
        Hash64 h; h.add(ww).add(wh).add(g.fr.left - g.wr.left).add(g.fr.top - g.wr.top).add(g.fr.right - g.wr.left).add(g.fr.bottom - g.wr.top).add(g.gut).add(g.plateH)
                   .addF(g.radius).addF(g.smoothing);
        const bool changed = !s.rgnApplied || h.v != s.rgnSig;
        const bool throttle = !settled && now - s.rgnAt < 25;                    // while it is being resized the region follows at ~40 Hz, without repainting the app
        if (changed && !throttle) applyRgn(s, g, settled, h.v);
        else if (s.rgnApplied && !s.rgnRedraw && settled) applyRgn(s, g, true, h.v);   // the final one, with a redraw
        if (s.rgnApplied && now - s.rgnCheckAt > (g.active ? 100ULL : 250ULL)) {                          // the app may have replaced our region (checked often: the ring must never show without it)
            s.rgnCheckAt = now;
            if (g.radius >= 4.0f && !rgnEffective(t, g)) {                                       // lost (the app replaced / reset it): apply again, but not forever
                s.rgnApplied = false; s.rgnSig = 0;                                              // (rgnOwned stays: our region may still be there in part, cleanup is by ownership)
                logRgnState(s, &g, "region lost (replaced or reset by the app?)");
                if (++s.rgnFails >= 6) giveUpRgn(s, g, "the application keeps replacing the region (6 times)");
            } else if (now - s.rgnAt > 2000) s.rgnFails = 0;                                     // it has held for a while: the counter starts over
        }
    }
    if (!g.zoomed) s.shiftTotal = 0;
    // The corner the window REALLY has now: ours when the region is installed and verified, else Windows 11's own 8 px (square on Windows 10 / maximised).
    // The cover is cut to this, so it never carves a wedge of a different shape out of a window that is still square or natively rounded behind it.
    if (g.wantRgn && s.rgnApplied) { g.visRadius = g.radius; g.visSmooth = g.smoothing; }
    else if (!g.zoomed && !g.fullscreen && isWin11()) { g.visRadius = NATIVE_R * g.sc; g.visSmooth = 0.0f; }
    else { g.visRadius = 0.0f; g.visSmooth = 0.0f; }
    s.geo = g; s.geoOK = true;

    // No external corner decoration: only the native window's clipped shape is visible.
    // This also prevents a separately composed overlay from lagging behind the target during resize.
    ovHide(s.deco);

    // ---- bar (the plate with the lights) ----
    // (an app-drawn bar waits until its native button block was measured, so the cover never shows at a guess and then jumps)
    const bool barOn = wantBar && s.haveBg && g.capW > 0 && !s.snap.empty() && s.snapH == g.plateH && (g.standard || g.clSrc == 1 || g.clSrc == 2 || s.capProbed || s.capFails >= 2);
    if (barOn && ovCreate(s.bar, BAR_CLS, false)) {
        if (!GetWindowLongPtrW(s.bar.hwnd, GWLP_USERDATA)) SetWindowLongPtrW(s.bar.hwnd, GWLP_USERDATA, (LONG_PTR)t);
        Hash64 h; h.add(g.fr.right - g.fr.left).add(g.fr.bottom - g.fr.top).add(g.capW).add(g.plateH).addF(g.visRadius).addF(g.visSmooth).addF(g.sc).add((int64_t)s.colorSig).add(g.active).add(g.zoomed)
                   .add(g.canMin).add(g.canMax).add(s.hot).add(s.press).add(s.dark).add(s.rgnApplied);
        if (h.v != s.bar.sig || !s.bar.painted) { paintBar(s, g); s.bar.sig = h.v; }
        if (s.bar.painted) ovShow(s.bar);
    } else { ovHide(s.bar); s.hot = false; s.press = -1; }

    placeOverlays(s);
    stack(s);
    return true;
}

void syncAll(bool force) {
    if (g_inSync) return;
    g_inSync = true;
    g_probeBudget = 3;
    const ULONGLONG now0 = GetTickCount64();
    updateQuns(now0);
    for (auto it = g_skins.begin(); it != g_skins.end();) {
        Skin& s = it->second;
        const ULONGLONG now = GetTickCount64();
        bool keep;
        if (!force && !s.gone && s.geoOK && now - s.fullAt < FULL_EVERY_MS && IsWindow(s.target)) keep = follow(s, now) ? true : syncSkin(s);
        else keep = syncSkin(s);
        if (keep) ++it;
        else { releaseSkin(s); it = g_skins.erase(it); }
    }
    g_inSync = false;
}

BOOL CALLBACK enumProc(HWND h, LPARAM) {
    if (g_skins.size() >= MAX_SKINS) return FALSE;
    if (g_skins.count(h) || !eligible(h)) return TRUE;
    Skin& s = g_skins[h];
    s.target = h;
    s.probeAt = GetTickCount64();
    {   wchar_t cls[48] = {}; GetClassNameW(h, cls, 48);                       // Chromium / Electron: clipped like any other window when CLIP_CHROMIUM is on (see its comment: ghosting is UNVERIFIED), else layout only
        if (!wcsncmp(cls, L"Chrome_WidgetWin", 16)) {
            s.chromium = true; s.browser = isBrowserExe(h);
            if (!CLIP_CHROMIUM) { s.noRgn = true; s.rgnChecked = true; }               // (the old exclusion, only when switched off at the top of the file)
            chromeLog("chromium window %p cls=%ls browser=%d clip=%d", (void*)h, cls, (int)s.browser, (int)CLIP_CHROMIUM);
        } }
    if (GetPropW(h, RGN_PROP)) { s.rgnOwned = true; s.rgnChecked = true; }      // a region left by an earlier run of ours: adopt it (owned, not verified: it is removed when it is not wanted, replaced when it is)
    if (GetPropW(h, BORDER_PROP)) { s.borderSet = true; s.borderPrev = DWMWA_COLOR_DEFAULT; }   // a border switched off by an earlier run of ours: adopt it, so it is given back
    if (isWin11()) {                                                           // "do not round" left by an earlier run of ours: adopt it, so it is given back (the window is square until then)
        DWORD v = 0;
        if (GetPropW(h, CORNER_PROP) || (g_adoptStale && SUCCEEDED(DwmGetWindowAttribute(h, DWMWA_WINDOW_CORNER_PREFERENCE, &v, sizeof(v))) && v == 1)) { s.cornerSet = true; s.cornerPrev = 0; }
    }
    return TRUE;
}
void scan() { EnumWindows(enumProc, 0); }

// ======================================================================================================================
//  hooks + timer
// ======================================================================================================================
void CALLBACK winEventProc(HWINEVENTHOOK, DWORD ev, HWND hwnd, LONG idObj, LONG idChild, DWORD, DWORD) {
    if (!hwnd || idObj != OBJID_WINDOW || idChild != CHILDID_SELF) {
        if (ev == EVENT_SYSTEM_FOREGROUND) syncAll(true);
        return;
    }
    if (ev == EVENT_SYSTEM_FOREGROUND) { syncAll(true); return; }
    auto it = g_skins.find(hwnd);
    if (it == g_skins.end()) return;
    Skin& s = it->second;
    if (ev == EVENT_OBJECT_DESTROY) { s.gone = true; return; }                  // the timer removes it
    if (g_inSync) return;
    g_inSync = true;
    const ULONGLONG now = GetTickCount64();
    if (ev == EVENT_OBJECT_LOCATIONCHANGE) {
        // The hot path: while a window is dragged this fires dozens of times a second. follow() is all it needs; only a real
        // size change (or a first look) pays for a full sync, and then not more often than once a frame.
        if (!follow(s, now) && now - s.fullAt >= 16) { g_probeBudget = 1; syncSkin(s); }
    } else { g_probeBudget = 1; syncSkin(s); }
    g_inSync = false;
}

void goLive() {
    if (g_live) return;
    g_live = true;
    const DWORD fl = WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS;
    auto hook = [&](DWORD lo, DWORD hi) { if (HWINEVENTHOOK h = SetWinEventHook(lo, hi, nullptr, winEventProc, 0, 0, fl)) g_hooks.push_back(h); };
    hook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND);
    hook(EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZEEND);
    hook(EVENT_OBJECT_DESTROY, EVENT_OBJECT_HIDE);
    hook(EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_LOCATIONCHANGE);
    hook(EVENT_OBJECT_CLOAKED, EVENT_OBJECT_UNCLOAKED);
    SetTimer(g_ctl, TIMER_TICK, TICK_MS, nullptr);
    g_adoptStale = true;
    scan();
    g_adoptStale = false;
    syncAll(true);
}

void goIdle() {
    if (!g_live) return;
    g_live = false;
    for (HWINEVENTHOOK h : g_hooks) UnhookWinEvent(h);
    g_hooks.clear();
    if (g_ctl) KillTimer(g_ctl, TIMER_TICK);
    for (auto& kv : g_skins) releaseSkin(kv.second);          // every window gets its own corners and buttons back (a maximised one its place too)
    g_skins.clear();
}

void applyState() {
    const bool active = g_master.load() && (g_buttons.load() || g_squircle.load());
    if (active) { if (!g_live) goLive(); else { scan(); syncAll(true); } }   // a sub-switch changed: syncSkin reconciles every window
    else goIdle();
}

LRESULT CALLBACK ctlProc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    static int tick = 0;
    switch (m) {
        case WM_TIMER:
            if (wp == TIMER_TICK && g_live) {
                if (++tick % SCAN_EVERY == 0) scan();
                syncAll(false);
            }
            return 0;
        case WM_DISPLAYCHANGE: if (g_live) syncAll(true); return 0;
        case WM_CHROME_APPLY: applyState(); return 0;
        case WM_CHROME_QUIT: goIdle(); PostQuitMessage(0); return 0;
        default: break;
    }
    return DefWindowProcW(h, m, wp, lp);
}

void post(UINT m) { if (g_ctl) PostMessageW(g_ctl, m, 0, 0); }

} // namespace

// ======================================================================================================================
//  public
// ======================================================================================================================
int windowchrome_run(HINSTANCE hi) {
    g_inst = hi;
    g_pid = GetCurrentProcessId();
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);       // following a dragged window must never queue up behind other work
    g_master  = notchsettings::loadGeneralFlag(L"mac_windows", false);
    g_buttons = notchsettings::loadGeneralFlag(L"mac_buttons", true);
    g_squircle = notchsettings::loadGeneralFlag(L"mac_squircle", true);

    WNDCLASSEXW wc{ sizeof(wc) };
    wc.hInstance = hi;
    wc.lpfnWndProc = ctlProc; wc.lpszClassName = CTL_CLS;
    RegisterClassExW(&wc);
    wc.lpfnWndProc = skinProc; wc.lpszClassName = SKIN_CLS;
    RegisterClassExW(&wc);
    wc.lpfnWndProc = barProc; wc.lpszClassName = BAR_CLS; wc.hCursor = LoadCursorW(nullptr, IDC_ARROW); wc.style = CS_DBLCLKS;
    RegisterClassExW(&wc);

    g_ctl = CreateWindowExW(0, CTL_CLS, L"Notch Chrome", 0, 0, 0, 0, 0, nullptr, nullptr, hi, nullptr);   // top-level (hidden), not message-only: it must get WM_DISPLAYCHANGE
    if (!g_ctl) return 1;
    applyState();

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    goIdle();
    DestroyWindow(g_ctl); g_ctl = nullptr;
    return 0;
}

void windowchrome_shutdown() {
    HWND c = g_ctl;
    if (!c) return;
    DWORD_PTR r = 0;
    SendMessageTimeoutW(c, WM_CHROME_QUIT, 0, 0, SMTO_ABORTIFHUNG, 3000, &r);   // the chrome thread puts every window back, then ends
}

bool windowchrome_master()   { return g_master.load(); }
bool windowchrome_buttons()  { return g_buttons.load(); }
bool windowchrome_squircle() { return g_squircle.load(); }
void windowchrome_set_master(bool on)   { g_master = on;   notchsettings::saveGeneralFlag(L"mac_windows", on);  post(WM_CHROME_APPLY); }
void windowchrome_set_buttons(bool on)  { g_buttons = on;  notchsettings::saveGeneralFlag(L"mac_buttons", on);  post(WM_CHROME_APPLY); }
void windowchrome_set_squircle(bool on) { g_squircle = on; notchsettings::saveGeneralFlag(L"mac_squircle", on); post(WM_CHROME_APPLY); }
