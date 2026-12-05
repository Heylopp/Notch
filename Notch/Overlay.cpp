#include "Overlay.h"
#include "DemoCursor.h"   // Terminal command "demo cursor": the second-cursor demo
#include "ClaudeProtocol.h"   // [[do: ...]] tags in Claude's replies (extractActions)
#include "UnreadCenter.h"
#include "Blister.h"

// Mission Control shares this exe and runs on its own thread (MissionControl/src/main.cpp).
bool missioncontrol_enabled();
void missioncontrol_set_enabled(bool on);
unsigned missioncontrol_hotkey_mods();                       // MOD_* bits
unsigned missioncontrol_hotkey_vk();
bool missioncontrol_set_hotkey(unsigned mods, unsigned vk);
bool missioncontrol_window_visible_only();                   // "Which windows": true = visible only, false = all
bool missioncontrol_screen_main_only();                      // "Which screens": true = main only, false = all (changing it restarts the app)
void missioncontrol_set_window_visible_only(bool v);
void missioncontrol_set_screen_main_only(bool m);
void missioncontrol_toggle();                                // show / hide, as the hotkey does
#include "NotchSettings.h"
#include "WindowChrome.h"                                      // "Mac-style windows" (Settings > General)

// ---- programs built into this exe that the assistant talks to (each defined in its own source file) ----
void reminders_show();                                     // reminders/src/main.cpp (opens / launches Reminders.exe)
#include <unordered_map>
#include <windowsx.h>
#include <mmsystem.h>
#include <cstdio>
#include <sstream>
#include <climits>
#include <algorithm>
#include <cmath>

namespace {
constexpr UINT_PTR TIMER_ID = 1;
constexpr UINT TIMER_MS = 16;      // resting frame interval (~60Hz)
constexpr UINT TIMER_MS_FAST = 8;  // while a spring is moving (~120Hz)
constexpr UINT TIMER_MS_MIRROR = 10; // while the phone's screen is showing: a new picture waits at most this long
constexpr UINT WM_MIRROR_FRAME = WM_APP + 0x4D1;   // decoder thread -> UI thread: "a new picture is ready"

double nowSec() { return now_seconds(); }

// ease-in-out cubic: slow start, fast middle, soft landing
double easeInOut(double p) { p = std::clamp(p, 0.0, 1.0); return p < 0.5 ? 4.0 * p * p * p : 1.0 - std::pow(-2.0 * p + 2.0, 3.0) / 2.0; }

// slight overshoot then settle: the avatar "pops" into place
double easeOutBack(double p) {
    p = std::clamp(p, 0.0, 1.0);
    const double c1 = 1.70158, c3 = c1 + 1.0, u = p - 1.0;
    return 1.0 + c3 * u * u * u + c1 * u * u;
}

std::wstring clipboardText() {
    std::wstring out;
    if (!OpenClipboard(nullptr)) return out;
    if (HANDLE hd = GetClipboardData(CF_UNICODETEXT)) {
        if (auto* p = (const wchar_t*)GlobalLock(hd)) { out = p; GlobalUnlock(hd); }
    }
    CloseClipboard();
    for (auto& ch : out) if (ch == L'\r' || ch == L'\n' || ch == L'\t') ch = L' ';
    if (out.size() > 500) out.resize(500);
    return out;
}

BOOL CALLBACK unionMonitorProc(HMONITOR, HDC, LPRECT r, LPARAM lp) {
    UnionRect((RECT*)lp, (RECT*)lp, r);
    return TRUE;
}

bool isBlindsCommand(std::wstring t) {
    std::transform(t.begin(), t.end(), t.begin(), [](wchar_t c) { return (wchar_t)towlower(c); });
    return t == L"blinds" || t.find(L"close blinds") != std::wstring::npos ||
           t.find(L"close the blinds") != std::wstring::npos;
}

bool isNotifTestCommand(std::wstring t) {
    std::transform(t.begin(), t.end(), t.begin(), [](wchar_t c) { return (wchar_t)towlower(c); });
    return t == L"test notification" || t == L"test notif" || t == L"notif test";
}

std::vector<float> musicWaveLevels(double t, int n = 5) {
    // Several overlapping sine waves per bar -- a stylized pulse, not a
    // real audio analysis, same approach as _music_wave_levels in Python.
    std::vector<float> out(n);
    for (int i = 0; i < n; ++i) {
        double phase = i * 0.9;
        double v = 0.5 + 0.28 * sin(t * 3.1 + phase) + 0.18 * sin(t * 5.7 + phase * 1.7) + 0.10 * sin(t * 1.3 + phase * 0.4);
        out[i] = (float)std::clamp(v, 0.05, 1.0);
    }
    return out;
}

// ---- unread notifications ------------------------------------------------------------------
// Kept in file-local state so Overlay.h needs no changes. There is exactly one Overlay.
blister::Tracker g_blister;                // proximity -> morph progress (Blister.h); file-local so Overlay.h needs no change
bool g_morphLatch = false;                 // the pill is currently the cursor-driven morph (bulge <-> hover notch)
unread::Store g_unread;                    // every notification not yet opened / cleared
// playing app's icon for the hover pill (looked up once per app id, retried every few seconds if it failed)
std::wstring g_miniIconApp;
std::shared_ptr<const ImageData> g_miniIcon;
double g_miniIconTriedAt = -100.0;

bool   g_listOpen = false;                 // Mode::Notify is showing the expanded list, not a popup
size_t g_listCount = 0;                    // item count the list height was last sized for
double g_pulseAt = -10.0;                  // when the newest arrival landed (chip "pop")
std::unordered_map<uint64_t, std::pair<std::wstring, std::wstring>> g_rowText; // seq -> fitted title/body

bool isUnreadTestCommand(std::wstring t) {
    std::transform(t.begin(), t.end(), t.begin(), [](wchar_t c) { return (wchar_t)towlower(c); });
    return t == L"test unread" || t == L"unread test";
}

std::wstring appKeyOf(const NotifEvent& e) {
    if (!e.aumid.empty()) return e.aumid;
    if (!e.appName.empty()) return e.appName;
    return L"?";
}

void unreadAdd(const std::shared_ptr<NotifEvent>& ev, double now) {
    g_unread.add(appKeyOf(*ev), ev->appName, now, ev);
    g_pulseAt = now;
}

RGB paletteColor(const std::wstring& s) {
    static const RGB palette[] = { {88, 101, 242}, {45, 160, 105}, {214, 120, 40}, {180, 70, 160}, {40, 140, 200}, {200, 70, 80} };
    size_t h = 0;
    for (wchar_t c : s) h = h * 31 + (size_t)c;
    return palette[h % (sizeof(palette) / sizeof(palette[0]))];
}

wchar_t initialOf(const std::wstring& primary, const std::wstring& fallback) {
    for (wchar_t c : primary) if (iswalnum(c)) return (wchar_t)towupper(c);
    for (wchar_t c : fallback) if (iswalnum(c)) return (wchar_t)towupper(c);
    return L'?';
}

std::shared_ptr<NotifEvent> eventOf(const unread::Entry& e) { return std::static_pointer_cast<NotifEvent>(e.data); }

std::wstring capChars(std::wstring t) {
    if ((int)t.size() > NOTIF_MAX_CHARS) {
        size_t n = NOTIF_MAX_CHARS;
        if (t[n - 1] >= 0xD800 && t[n - 1] <= 0xDBFF) --n;   // don't split an emoji
        t.resize(n);
    }
    return t;
}

// Tallest the expanded list may get: the reply card's limit, and always inside the window.
float listMaxH() { return (float)std::min<double>((double)REPLY_MAX_H, (double)WINDOW_H - 24.0); }

UnreadChipView buildChipView(float alpha, double now, bool hot) {
    UnreadChipView v;
    v.alpha = alpha;
    v.hot = hot;
    v.label = unread::countLabel(g_unread.size());
    v.pulse = (float)std::clamp(1.0 - (now - g_pulseAt) / 0.6, 0.0, 1.0);
    const auto groups = g_unread.groups();
    for (size_t i = 0; i < groups.size() && (int)i < unread::MAX_ICONS; ++i) {
        auto ev = eventOf(g_unread.items()[groups[i].newest]);
        UnreadIconView ic;
        if (ev) {
            ic.image = ev->appIcon ? ev->appIcon : ev->avatar;   // the app's identity first, the sender's picture if that's all we have
            ic.initial = initialOf(ev->appName, ev->title);
        }
        ic.color = paletteColor(groups[i].key);
        v.icons.push_back(std::move(ic));
    }
    return v;
}

UnreadListView buildListView(Renderer& rd, double now, float targetW, float curW, const POINT* cursorClient) {
    UnreadListView v;
    const auto& items = g_unread.items();
    const int rows = unread::visibleRows((int)items.size(), listMaxH());
    const int hidden = (int)items.size() - rows;
    v.header = L"Notifications";
    if (hidden > 0) v.header += L" \u00B7 " + std::to_wstring(hidden) + L" more";
    const float x0 = WINDOW_W / 2.0f - curW / 2.0f, x1 = WINDOW_W / 2.0f + curW / 2.0f;
    const unread::ListGeom geo = unread::list(x0, x1, 0.0f, rows);
    const float textW = unread::rowTextWidth(targetW);      // fit to the width it will settle at, not the mid-spring one
    for (int i = 0; i < rows; ++i) {
        const unread::Entry& e = items[(size_t)i];
        auto ev = eventOf(e);
        if (!ev) continue;
        UnreadRowView r;
        r.avatar = ev->avatar;
        r.appIcon = ev->appIcon;
        r.initial = initialOf(ev->title, ev->appName);
        r.color = paletteColor(ev->title.empty() ? e.key : ev->title);
        auto it = g_rowText.find(e.seq);
        if (it == g_rowText.end()) {
            if (g_rowText.size() > 64) g_rowText.clear();
            it = g_rowText.emplace(e.seq, std::make_pair(rd.fitNotifText(capChars(ev->title), true, textW),
                                                          rd.fitNotifText(capChars(ev->body), false, textW))).first;
        }
        r.title = it->second.first;
        r.body = it->second.second;
        r.age = unread::ageLabel(now - e.at);
        r.hot = cursorClient && geo.row[i].contains((float)cursorClient->x, (float)cursorClient->y);
        v.rows.push_back(std::move(r));
    }
    return v;
}
}

Overlay* Overlay::s_instance_ = nullptr;

bool Overlay::create(HINSTANCE hInstance) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProcStatic;
    wc.hInstance = hInstance;
    wc.lpszClassName = L"NotchOverlayWndClass";
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    RegisterClassExW(&wc);

    // top-center of the primary monitor, matching the Python window layout
    int screenW = GetSystemMetrics(SM_CXSCREEN);
    int x = (screenW - WINDOW_W) / 2;
    int y = 0;

    DWORD exStyle = WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE |
                    WS_EX_TOOLWINDOW | WS_EX_ACCEPTFILES; // TOOLWINDOW: no taskbar button, no Alt+Tab entry
    hwnd_ = CreateWindowExW(exStyle, wc.lpszClassName, L"Notch Overlay", WS_POPUP,
                             x, y, WINDOW_W, WINDOW_H, nullptr, nullptr, hInstance, this);
    if (!hwnd_) return false;

    if (!renderer_.init(hwnd_)) return false;
    {   // the app restarted itself for a "which screens" change: put the Settings popup back (it was open when that was clicked)
        wchar_t env[8];
        if (GetEnvironmentVariableW(L"MC_REOPEN_SETTINGS", env, 8) > 0) {
            SetEnvironmentVariableW(L"MC_REOPEN_SETTINGS", nullptr);
            reopenSettingsAt_ = nowSec() + 1.2;
        }
    }
    {   // the floating copy of the phone's picture (Notch Video); events arrive on the UI thread
        MirrorWindow::Events we;
        we.onClose = [this] { mirrorHidden_ = true; mirrorFloating_ = false; mirrorWin_.hide(); };
        we.onScale = [this](double s) { mirrorScale_ = s; };
        mirrorWin_.create(hInstance, we);
    }
    tray_.init();
    {   // Settings > Tray: the shortcut, and sharing / connecting as the user left them
        trayHotkeyEnabled_ = notchsettings::loadTrayHotkeyEnabled();
        notchsettings::loadTrayHotkey(trayHkMods_, trayHkVk_);
        shareCode_ = notchsettings::loadShareCode();
        if (shareCode_.size() != 6) { shareCode_ = traysync::newCode(); notchsettings::saveShareCode(shareCode_); }
        shareSwitchT_.tune(0.28f, 0.62f);
        ipText_ = notchsettings::loadConnectHost(); codeText_ = notchsettings::loadConnectCode();
        if (notchsettings::loadShareEnabled()) setShare(true);
        else if (notchsettings::loadConnectActive() && !ipText_.empty() && !codeText_.empty()) connectToTray();
        shareSwitchT_.snap(shareOn_ ? 1.0f : 0.0f);
    }
    dropTarget_ = RegisterTrayDropTarget(hwnd_, this);
    phone_.start(hwnd_);   // phone/web shortcut listener (see PhoneTrigger.h)
    media_.start();
    handoffPinchOn_ = notchsettings::loadHandoffPinch();
    ScreenPinch::warm();                                   // compile the pinch shaders now, off the UI thread
    hoPinchT_.tune(0.28f, 0.62f); hoPinchT_.snap(handoffPinchOn_ ? 1.0f : 0.0f);
    devMode_ = notchsettings::loadDeveloperMode(); claudeOn_ = notchsettings::loadClaudeEnabled(); claudeRemember_ = notchsettings::loadClaudeRemember();
    for (auto& d : devT_) d.tune(0.28f, 0.62f);
    devT_[0].snap(claudeOn_ ? 1.0f : 0.0f); devT_[1].snap(claudeRemember_ ? 1.0f : 0.0f);
    initAssistant();
    if (devMode_ && claudeOn_) claude_.warm();             // the hidden browser comes up in the background (only when linked)
    if (AIRPLAY_ENABLED) airplay_.start(AIRPLAY_NAME);
    if (AIRPLAY_VIDEO_ENABLED) {
        AirPlayMirror::Config mc; mc.name = AIRPLAY_VIDEO_NAME; mc.audioAlacOnly = MIRROR_AUDIO_ALAC_ONLY;
        AirPlayMirror::Events me;
        mirrorVideo_.setOnPicture([this] {          // decoder thread: wake the UI now rather than at the next timer tick
            if (hwnd_ && !mirrorFramePosted_.exchange(true)) PostMessageW(hwnd_, WM_MIRROR_FRAME, 0, 0);
        });
        mirrorVideo_.start();
        me.onModel = [this](const std::string& model) { setMirrorModel(model); };   // iPhone 11 = "iPhone12,1": picks the corner radius + notch
        if (MIRROR_AUDIO_ENABLED) {
            mirrorAudio_.start();
            me.onAudio = [this](const int16_t* pcm, int frames, int rate) { mirrorAudio_.push(pcm, frames, rate); };
            me.onAudioFlush = [this] { mirrorAudio_.flush(); };
            me.onVolume = [this](double db) { mirrorAudio_.setVolumeDb(db); };
        }
        me.onConfig = [this](const uint8_t* avcc, size_t n) { mirrorVideo_.config(avcc, n); };
        me.onFrame = [this](const uint8_t* b, size_t n, bool idr, uint64_t ts) { mirrorVideo_.frame(b, n, idr, ts); };
        me.onConnected = [this](const std::string& phone) {
            int n = MultiByteToWideChar(CP_UTF8, 0, phone.c_str(), (int)phone.size(), nullptr, 0);
            std::wstring w((size_t)std::max(n, 0), L'\0');
            if (n > 0) MultiByteToWideChar(CP_UTF8, 0, phone.c_str(), (int)phone.size(), &w[0], n);
            std::lock_guard<std::mutex> lk(mirrorMu_); mirrorEvents_.emplace_back(true, std::move(w));
        };
        me.onDisconnected = [this] { mirrorVideo_.reset(); mirrorAudio_.flush(); std::lock_guard<std::mutex> lk(mirrorMu_); mirrorEvents_.emplace_back(false, std::wstring()); };
        airplayMirror_.start(mc, me);
    }
    if (NOTIFICATIONS_ENABLED) notif_.start();
    if (SUGGEST_ENABLED) suggest_.start();   // loads what it has learned, starts watching Downloads

    // Blinds window: plain black popup, clipped to a region that grows from
    // the notch's footprint out to every monitor (see applyBlindsRegion).
    WNDCLASSEXW bc{};
    bc.cbSize = sizeof(bc);
    bc.lpfnWndProc = BlindsWndProc;
    bc.hInstance = hInstance;
    bc.lpszClassName = L"NotchBlindsWndClass";
    bc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
    RegisterClassExW(&bc);
    blindsHwnd_ = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                                  bc.lpszClassName, L"Notch Blinds", WS_POPUP,
                                  0, 0, 1, 1, nullptr, nullptr, hInstance, nullptr);
    s_instance_ = this;

    g_notchWidthScale = notchsettings::loadNotchWidthPct() / 100.0;   // Settings.ini [notch]
    g_notchIsland = notchsettings::loadNotchIsland();
    // Hidden by default: start fully retracted and don't show the window
    // at all until something (Alt+L, top-edge hover, a popup) needs it.
    w_.snap(NOTCH_SLIT_W); h_.snap(0.0); r_.snap(STATES[0].r);
    pull_.setPillH((float)hoverH());                        // the closed notch's height: the selector bulb grows out of it
    w_.setMin(0.0); h_.setMin(0.0); r_.setMin(0.0);
    shown_ = false;
    // Default Windows timer resolution is ~15.6ms, so SetTimer(16) really fires every
    // 15.6 or 31ms -- uneven frames that read as judder. Ask for 1ms resolution.
    timeBeginPeriod(1);
    SetTimer(hwnd_, TIMER_ID, TIMER_MS, nullptr);
    lastTickMs_ = GetTickCount64();
    return true;
}

LRESULT CALLBACK Overlay::WndProcStatic(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    Overlay* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        self = reinterpret_cast<Overlay*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)self);
    } else {
        self = reinterpret_cast<Overlay*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self) return self->wndProc(hwnd, msg, wp, lp);
    return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT Overlay::wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_MOUSEMOVE: {
            POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            ClientToScreen(hwnd, &pt);
            onMouseMove(pt);
            return 0;
        }
        case WM_LBUTTONDOWN: {
            POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            ClientToScreen(hwnd, &pt);
            onLButtonDown(pt);
            return 0;
        }
        case WM_RBUTTONDOWN: {
            POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            ClientToScreen(hwnd, &pt);
            onRButtonDown(pt);
            return 0;
        }
        case WM_LBUTTONUP: {
            POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            ClientToScreen(hwnd, &pt);
            onLButtonUp(pt);
            return 0;
        }
        case WM_SETCURSOR:
            if (mode_ == Mode::Mirror && LOWORD(lp) == HTCLIENT) {     // docked picture: say what a drag will do
                SetCursor(LoadCursorW(nullptr, mirrorgeom::cursorFor(mirrorHotEdge_)));   // resize arrows on an edge, move cross on the picture
                return TRUE;
            }
            return DefWindowProcW(hwnd, msg, wp, lp);   // not the docked picture: normal cursor handling
        case WM_KEYDOWN:
            onKeyDown(wp);
            return 0;
        case WM_CHAR:
            onChar((wchar_t)wp);
            return 0;
        case WM_TIMER:
            if (wp == TIMER_ID) onTimerTick();
            return 0;
        case WM_MIRROR_FRAME:
            mirrorFramePosted_ = false;
            if (mirrorFloating_) pumpMirror();      // the floating window is not tied to the notch's tick: show the picture right away
            return 0;
        case WM_PHONE_CLOSE_BLINDS:
            startBlinds(); // same as typing "close blinds" in the notch
            return 0;
        case WM_PHONE_OPEN_BLINDS:
            if (blinds_ == Blinds::Asleep) blindsWakeRequested_ = true; // tickBlinds wakes the screens
            else cancelBlinds();                                        // mid-close: fold back up
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        default:
            return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

int Overlay::run() {
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (dropTarget_) { RevokeDragDrop(hwnd_); dropTarget_->Release(); }
    removeInputGuard();
    timeEndPeriod(1);
    if (blindsHwnd_) DestroyWindow(blindsHwnd_);
    phone_.stop();
    media_.stop();
    pinch_.end();
    airplayMirror_.stop();
    mirrorAudio_.stop();
    mirrorVideo_.stop();
    mirrorWin_.destroy();
    airplay_.stop();
    notif_.stop();
    if (SUGGEST_ENABLED) suggest_.stop();   // saves what it learned
    spaces_.shutdown();                       // gives every grouped window back
    apps_.shutdown();
    terminal_.shutdown();
    democursor::stop();                       // closes the demo window if it is open
    claude_.shutdown();                       // closes the hidden browser (the login stays)
    shareHost_.stop();
    shareClient_.stop();
    if (settingsHwnd_) { DestroyWindow(settingsHwnd_); settingsHwnd_ = nullptr; }
    settingsRenderer_.shutdown();
    renderer_.shutdown();
    return (int)msg.wParam;
}

// ---------------------------------------------------------------------
// geometry
RECT Overlay::pillRectScreen() const {
    RECT wr; GetWindowRect(hwnd_, &wr);
    double w = w_.value(), h = h_.value();
    double cx = (wr.left + wr.right) / 2.0;
    double y0 = wr.top; // flush with the window top, matching Renderer's y0=0
    RECT r;
    r.left = (LONG)(cx - w / 2); r.right = (LONG)(cx + w / 2);
    r.top = (LONG)y0; r.bottom = (LONG)(y0 + h);
    return r;
}

RECT Overlay::hoverHitRectScreen() const {
    RECT r = pillRectScreen();
    InflateRect(&r, HOVER_HIT_PADDING, HOVER_HIT_PADDING);
    return r;
}

RECT Overlay::dragZoneRectScreen() const {
    RECT wr; GetWindowRect(hwnd_, &wr);
    double cx = (wr.left + wr.right) / 2.0;
    RECT r;
    r.left = (LONG)(cx - DRAG_ZONE_W / 2.0); r.right = (LONG)(cx + DRAG_ZONE_W / 2.0);
    r.top = wr.top; r.bottom = wr.top + DRAG_ZONE_H;
    return r;
}

std::vector<RECT> Overlay::chipRectsLogical() const {
    // client-space rects matching the layout drawn in Renderer::drawTray
    std::vector<RECT> out;
    int n = (int)std::min<size_t>(tray_.files().size(), MAX_VISIBLE_CHIPS);
    float w = (float)w_.value();
    float cx = WINDOW_W / 2.0f;
    float totalW = n * CHIP_W + (n - 1) * CHIP_GAP;
    float gx0 = cx - totalW / 2.0f;
    float y0 = 0.0f, hh = (float)h_.value(); // matches Renderer's y0=0
    float gy0 = y0 + hh / 2.0f - CHIP_H / 2.0f;
    for (int i = 0; i < n; ++i) {
        RECT r;
        r.left = (LONG)(gx0 + i * (CHIP_W + CHIP_GAP));
        r.top = (LONG)gy0;
        r.right = r.left + CHIP_W;
        r.bottom = r.top + CHIP_H;
        out.push_back(r);
    }
    return out;
}

void Overlay::updateClickThrough() {
    bool shouldBeClickThrough = (mode_ == Mode::Idle || mode_ == Mode::Pending) && !dragProbe_ && !bubbleOpen_ && bubbleT_.pos < 0.01f;
    if (shouldBeClickThrough == clickThroughNow_) return;
    clickThroughNow_ = shouldBeClickThrough;
    LONG_PTR ex = GetWindowLongPtrW(hwnd_, GWL_EXSTYLE);
    if (shouldBeClickThrough) ex |= WS_EX_TRANSPARENT;
    else ex &= ~WS_EX_TRANSPARENT;
    SetWindowLongPtrW(hwnd_, GWL_EXSTYLE, ex);
}

void Overlay::setZOrder(bool topmost, bool force) {
    (void)force;
    SetWindowPos(hwnd_, topmost ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

// ---------------------------------------------------------------------
// state transitions
// Width, height and corner radius are three springs (see Constants.h, "notch
// motion"). Growing gets the springy arrival curve, shrinking the no-overshoot
// departure curve; width is much stiffer than height, so the notch spreads
// sideways first and pours down behind it.
void Overlay::animateW(double w) {
    w = scaledW(w);
    if (w >= w_.value()) w_.set(w, SPRING_W_EXPAND_RESP, SPRING_W_EXPAND_DAMP);
    else                 w_.set(w, SPRING_W_COLLAPSE_RESP, SPRING_W_COLLAPSE_DAMP);
}

void Overlay::animateH(double h) {
    if (h >= h_.value()) h_.set(h, SPRING_H_EXPAND_RESP, SPRING_H_EXPAND_DAMP);
    else                 h_.set(h, SPRING_H_COLLAPSE_RESP, SPRING_H_COLLAPSE_DAMP);
}

// The corner radius rides the height spring so the shape morphs as one piece.
void Overlay::animateR(double r) {
    if (r >= r_.value()) r_.set(r, SPRING_H_EXPAND_RESP, SPRING_H_EXPAND_DAMP);
    else                 r_.set(r, SPRING_H_COLLAPSE_RESP, SPRING_H_COLLAPSE_DAMP);
}

void Overlay::animateContent(bool show) {
    if (show) contentAlpha_.set(1.0, CONTENT_SHOW_S, CONTENT_SHOW_DELAY);
    else      contentAlpha_.set(0.0, CONTENT_HIDE_S, 0.0);
}

void Overlay::animateSize(double w, double h) { animateW(w); animateH(h); }

void Overlay::setState(int index) {
    if (index < 0 || index >= 4) return;
    if (index == 0) { enterIdle(); return; }
    const auto& s = STATES[index];
    pendingContent_ = s.content ? std::optional<std::wstring>(s.content) : std::nullopt;
    animateSize(s.w, s.h); animateR(s.r);
    cr_.set(s.color.r); cg_.set(s.color.g); cb_.set(s.color.b);
    animateContent(s.content != nullptr);
    if (index == 0) mode_ = Mode::Idle; else mode_ = Mode::Pending;
    updateClickThrough();
}

void Overlay::enterIdle() {
    mode_ = Mode::Idle;
    pendingContent_.reset();
    const auto& s = STATES[0];
    // Hidden-by-default: "idle" is no pill at all. Retract up into the screen
    // edge; onTimerTick hides the window once the height reaches zero.
    animateSize(NOTCH_SLIT_W, 0.0); animateR(s.r); // zips shut into the slit
    cr_.set(s.color.r); cg_.set(s.color.g); cb_.set(s.color.b);
    animateContent(false);
    updateClickThrough();
}

void Overlay::enterHover() {
    mode_ = Mode::Hover;
    if (callPillOn_ && pendingContent_ && *pendingContent_ == L"voicecall") {    // the call island opens up to its buttons
        animateSize(callpill::W, callpill::H); animateR(callpill::R);
        updateClickThrough();
        return;
    }
    // First hover: a small pill that parts sideways (calm springs, no bounce). A waiting
    // notification/call/music pill keeps its own, larger hover size.
    double targetW = pendingContent_ ? w_.target() * HOVER_SCALE_W : scaledW(hoverW());
    w_.set(targetW, SPRING_HOVER_W_RESP, SPRING_HOVER_W_DAMP);
    if (!pendingContent_) h_.set(hoverH(), SPRING_HOVER_H_RESP, SPRING_HOVER_H_DAMP);
    updateClickThrough();
}

// Alt+;: pop the notch up exactly as if the cursor were resting on it -- tray badge, mini
// visualizer and all -- but without the text box. hoverGraceUntil_ holds it open (the cursor
// isn't there), and after that the ordinary hover-exit check closes it. Esc, a click anywhere
// else (interruptOverlay) or a second press close it early.
void Overlay::enterInspect() {
    const double now = nowSec();
    if (mode_ == Mode::Hover && now < inspectUntil_) {        // second press: toggle it shut
        inspectUntil_ = 0.0; hoverGraceUntil_ = 0.0;
        enterIdle();
        return;
    }
    if (mode_ != Mode::Idle && mode_ != Mode::Hover) return;  // something else is open: leave it be
    ensureShown();
    if (h_.value() < 1.0) w_.snap(NOTCH_SLIT_W);              // opening from hidden: start as the slit
    inspectUntil_ = now + INSPECT_SECONDS;
    hoverGraceUntil_ = inspectUntil_;
    enterHover();
}

// Alt went down, the other key was eaten, and Alt will come back up alone -- Windows treats a
// lone Alt tap as "open the menu bar" in Notepad, browsers, etc. A dummy unassigned key
// (VK 0xE8, the same trick AutoHotkey uses) pressed while Alt is held cancels that.
// Injected, so our own hook ignores it.
void Overlay::maskAltTap() {
    INPUT mask[2] = {};
    mask[0].type = INPUT_KEYBOARD; mask[0].ki.wVk = 0xE8;
    mask[1].type = INPUT_KEYBOARD; mask[1].ki.wVk = 0xE8; mask[1].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(2, mask, sizeof(INPUT));
}

// ---- notification popup ----------------------------------------------------------------
// Timeline: the notch opens as a small pill; the sender's picture zooms in on the left (with the app's
// icon on its corner); then the notch widens and the sender + message fade in. Stays NOTIF_SECONDS
// (paused while the cursor is on it), click opens the chat/app, Esc or a click elsewhere dismisses.
void Overlay::showNotification(std::shared_ptr<NotifEvent> ev) {
    endSuggest();
    ensureShown();
    if (h_.value() < 1.0) w_.snap(NOTCH_SLIT_W);
    g_listOpen = false;
    curNotif_ = ev;

    // one line each, cut with "..." to the text column's width
    const float textW = (float)(NOTIF_W - 2 * NOTIF_PAD - NOTIF_AVATAR - NOTIF_TEXT_GAP);
    auto cap = [](std::wstring t) {
        if ((int)t.size() > NOTIF_MAX_CHARS) {
            size_t n = NOTIF_MAX_CHARS;
            if (t[n - 1] >= 0xD800 && t[n - 1] <= 0xDBFF) --n;   // don't split an emoji
            t.resize(n);
        }
        return t;
    };
    notifView_ = NotifView{};
    notifView_.avatar = ev->avatar;
    notifView_.appIcon = ev->appIcon;
    notifView_.title = renderer_.fitNotifText(cap(ev->title), true, textW);
    notifView_.body = renderer_.fitNotifText(cap(ev->body), false, textW);
    for (wchar_t c : ev->title) if (iswalnum(c)) { notifView_.initial = (wchar_t)towupper(c); break; }
    static const RGB palette[] = { {88, 101, 242}, {45, 160, 105}, {214, 120, 40}, {180, 70, 160}, {40, 140, 200}, {200, 70, 80} };
    size_t hsh = 0;
    for (wchar_t c : ev->title) hsh = hsh * 31 + (size_t)c;
    notifView_.initialColor = palette[hsh % (sizeof(palette) / sizeof(palette[0]))];

    const double now = nowSec();
    mode_ = Mode::Notify;
    notifShownAt_ = now;
    notifDeadline_ = now + NOTIF_SECONDS;
    notifExpanded_ = false;
    animateSize(NOTIF_START_W, NOTIF_H); animateR(NOTIF_R);
    cr_.set(0); cg_.set(0); cb_.set(0);
    animateContent(false);   // the text waits for the notch to widen
    updateClickThrough();
}

void Overlay::endNotification() {
    endSuggest();
    g_listOpen = false;
    g_rowText.clear();
    curNotif_.reset();
    notifNextAllowed_ = nowSec() + NOTIF_GAP_SECONDS;
    enterIdle();
}

void Overlay::pumpNotifications() {
    if (!NOTIFICATIONS_ENABLED) return;
    NotifEvent ev;
    const double now = nowSec();
    while (notif_.pop(ev)) {
        auto sp = std::make_shared<NotifEvent>(std::move(ev));
        unreadAdd(sp, now);                       // counted as unread until the user opens or clears it
        // The brain sees every message first. A confident suggestion (a reply it is sure about, a one-time code) takes the
        // place of the plain popup; anything weaker waits in the hub and the popup shows as usual.
        bool asCard = false;
        if (suggestOn()) {
            const SuggestDecision sd = suggest_.onNotification(sp, suggestCtx());
            if (sd.item && sd.tier == brain::Tier::Pop && mode_ == Mode::Idle && blinds_ == Blinds::None && !g_listOpen && !cardOpen_) {
                suggest_.markShown(sd.item, sd.tier);
                showSuggestCard({ sd.item }, false);
                asCard = true;
            }
        }
        if (!asCard && !g_listOpen) {             // (the open list already shows it)
            notifQueue_.push_back(sp);
            while ((int)notifQueue_.size() > NOTIF_QUEUE_MAX) notifQueue_.pop_front();
        }
    }
    g_unread.expire(now, unread::MAX_AGE_SECONDS);

    // The user looked at the app itself (its window has been in front for a second): those are read.
    {
        static double nextCheck = 0.0, since = 0.0;
        static std::wstring candidate;
        if (now >= nextCheck && !g_unread.empty() && !g_listOpen) {
            nextCheck = now + 0.5;
            std::wstring hit;
            HWND fg = GetForegroundWindow();
            if (fg && fg != hwnd_)
                for (const auto& grp : g_unread.groups())
                    if (!grp.appName.empty() && NotificationMonitor::windowBelongsTo(fg, grp.appName)) { hit = grp.key; break; }
            if (hit.empty()) candidate.clear();
            else if (hit != candidate) { candidate = hit; since = now; }
            else if (now - since >= 1.0) { g_unread.removeKey(hit); candidate.clear(); }
        }
    }

    // While the expanded list is open: close when it empties, follow the item count as it changes.
    if (mode_ == Mode::Notify && g_listOpen) {
        if (g_unread.empty()) { endNotification(); return; }
        if (g_unread.size() != g_listCount) {
            g_listCount = g_unread.size();
            animateH(unread::listHeight((int)g_unread.size(), listMaxH()));
        }
    }
    while (!notifQueue_.empty() && now - notifQueue_.front()->receivedAt > NOTIF_STALE_SECONDS) notifQueue_.pop_front();

    // Never interrupt typing, the tray, the player, a reply or the blinds: wait for a free notch.
    if (mode_ == Mode::Idle && blinds_ == Blinds::None && !notifQueue_.empty() && now >= notifNextAllowed_) {
        auto next = notifQueue_.front();
        notifQueue_.pop_front();
        showNotification(std::move(next));
    }
    if (mode_ == Mode::Notify) {
        const double t = now - notifShownAt_;
        // "Connecting..." stays until the picture is ready (attachMirror ends it), but not forever if it never comes.
        if (curNotif_ && curNotif_ == mirrorConnectEv_ && mirrorWanted_ && t < 20.0) notifDeadline_ = std::max(notifDeadline_, now + 1.0);
        if (!g_listOpen && !notifExpanded_ && t >= NOTIF_EXPAND_DELAY) {
            notifExpanded_ = true;
            animateW(NOTIF_W);
            animateContent(true);
        }
        if (now >= notifDeadline_) {
            POINT pt; GetCursorPos(&pt);
            RECT hit = hoverHitRectScreen();
            if (PtInRect(&hit, pt)) notifDeadline_ = now + 0.5; // reading it: keep it up
            else endNotification();
        }
    }
}

void Overlay::enterActive() {
    ensureShown();
    // The box never takes OS focus (no taskbar flicker, no focus races, and
    // the app you were using keeps its caret). Typing is captured by a
    // keyboard hook for as long as the box is open -- see onKeyboardHook().
    if (!ensureKbHook()) {
        showReply(L"\u26A0 Couldn't capture keyboard input.");
        return;
    }
    suppressL_ = (GetAsyncKeyState('L') & 0x8000) != 0; // Alt+L still physically held
    keyQueue_.clear();

    mode_ = Mode::Active;
    activeDeadline_ = nowSec() + ACTIVE_IDLE_SECONDS;
    inputText_.clear();
    animateW(ACTIVE_W); // set first: recalcActiveHeight wraps at w_.target()
    cr_.set(ACTIVE_COLOR.r); cg_.set(ACTIVE_COLOR.g); cb_.set(ACTIVE_COLOR.b);
    animateContent(true);
    recalcActiveHeight(); // grow the box right away, even before typing -- matches Python's _recalc_active_height(force=True)
    updateClickThrough();
}

void Overlay::deactivateTyping(bool clearText) {
    if (clearText) { inputText_.clear(); displayLines_ = { L"" }; }
    if (mode_ == Mode::Active) mode_ = Mode::Hover;
    keyQueue_.clear();
}

// Greedy word-wrap using the real font metrics (breaks at spaces; a single over-long word
// is broken by characters). Trailing spaces don't count toward the width.
std::vector<std::wstring> Overlay::wrapText(const std::wstring& text, double usableW) {
    std::vector<std::wstring> lines;
    std::wstring cur;
    auto fits = [&](const std::wstring& s) { return renderer_.measureWidth(s) <= usableW; };
    size_t i = 0, n = text.size();
    while (i < n) {
        size_t j = i;
        while (j < n && text[j] != L' ') ++j;
        while (j < n && text[j] == L' ') ++j;
        std::wstring tok = text.substr(i, j - i);
        if (fits(cur + tok)) { cur += tok; i = j; continue; }
        if (!cur.empty()) { lines.push_back(cur); cur.clear(); continue; } // retry the token on a fresh line
        size_t k = 1;                                                       // one word wider than the box
        while (k < tok.size() && fits(tok.substr(0, k + 1))) ++k;
        lines.push_back(tok.substr(0, k));
        i += k;
    }
    if (!cur.empty() || lines.empty()) lines.push_back(cur);
    return lines;
}

void Overlay::recalcActiveHeight() {
    // word-wrap inputText_ at the text column's width, growing the pill downward
    // (never sideways) up to ACTIVE_MAX_H.
    caretT0_ = nowSec(); // any text change: caret goes solid, then resumes its soft blink
    double usableW = w_.target() - 2 * PADDING; // target, not value(): correct on the very first frame
    displayLines_ = wrapText(inputText_, usableW);
    int lines = std::max(1, (int)displayLines_.size());
    double target = std::min((double)ACTIVE_MAX_H, PADDING * 1.6 + lines * LINE_HEIGHT);
    animateH(std::max((double)STATES[0].h, target));
}

// The tray no longer times out: once open it stays until Esc or a deliberate click outside it (pollHotkeysAndClipboard).
void Overlay::beginTrayMode() {
    mode_ = Mode::Tray;
    cr_.set(TRAY_COLOR.r); cg_.set(TRAY_COLOR.g); cb_.set(TRAY_COLOR.b);
    animateContent(true);
    updateClickThrough();
}

void Overlay::enterTray() {
    beginTrayMode();
    animateSize(TRAY_W, TRAY_H); animateR(TRAY_R);
}

NowPlayingSnapshot Overlay::nowPlaying() const {
    return airplay_.active() ? airplay_.snapshot() : media_.snapshot();
}

// ---- AirPlay popups ---------------------------------------------------------------------------------------
// Phone connects  -> the notification popup ("<phone>  Connected . AirPlay", AirPlay badge zooming in).
// New track       -> the player card slides out for a moment (once the connect popup is done), exactly like a
//                    track change from any other player. Phone leaves -> a short "Disconnected" popup.
void Overlay::pumpAirPlay() {
    if (!AIRPLAY_ENABLED) return;
    const double now = nowSec();
    AirPlayEvent e;
    while (airplay_.pop(e)) {
        if (e.type == AirPlayEvent::TrackChanged) { airplayCardPending_ = true; continue; }
        if (e.type == AirPlayEvent::Connected) {                  // the handoff: screen pinch + the notch springs open with the player
            handoffPending_ = true; handoffPendingAt_ = now; handoffDevice_ = e.device.empty() ? L"iPhone" : e.device; continue;
        }
        auto ev = std::make_shared<NotifEvent>();
        ev->receivedAt = now;
        ev->title = e.device.empty() ? L"iPhone" : e.device;
        ev->body = e.type == AirPlayEvent::Connected ? L"Connected \u00B7 AirPlay" : L"Disconnected";
        ev->avatar = AirPlayReceiver::glyph();               // not added to the unread list: it is not a message
        notifQueue_.push_back(ev);
        while ((int)notifQueue_.size() > NOTIF_QUEUE_MAX) notifQueue_.pop_front();
    }
    {   // screen mirroring started / stopped (events come from the network threads)
        std::vector<std::pair<bool, std::wstring>> mine;
        { std::lock_guard<std::mutex> lk(mirrorMu_); mine.swap(mirrorEvents_); }
        for (auto& m : mine) {
            mirrorWanted_ = m.first;
            mirrorPress_ = mirrorResize_ = false;
            if (m.first) { mirrorHidden_ = false; mirrorFloating_ = false; mirrorWin_.hide(); }   // a new session opens docked
            else {
                mirrorPic_ = MirrorVideo::Picture(); mirrorSeq_ = 0; mirrorFloating_ = false; mirrorWin_.hide();
                { std::lock_guard<std::mutex> lk(mirrorMu_); mirrorModelPending_.clear(); mirrorModelDirty_ = true; }   // next phone, next model
                if (mode_ == Mode::Mirror) enterIdle();
            }
            dismissMirrorConnecting();                       // a stale "Connecting..." never outlives its session
            auto ev = std::make_shared<NotifEvent>();
            ev->receivedAt = now;
            ev->title = m.second.empty() ? L"iPhone" : m.second;
            ev->avatar = AirPlayReceiver::glyph();           // the AirPlay mark, like the other AirPlay popups
            if (m.first) {
                // Connected: say so at once and get out of the way as soon as the first picture exists (attachMirror).
                // There is no timed "Mirroring" message any more: the picture itself is the confirmation.
                ev->body = L"Connecting\u2026";
                mirrorConnectEv_ = ev;
                notifQueue_.push_front(ev);                  // before anything else that is waiting
                notifNextAllowed_ = 0.0;                     // ... and without the usual breather
            } else {
                ev->body = L"Stopped mirroring";
                notifQueue_.push_back(ev);
            }
            while ((int)notifQueue_.size() > NOTIF_QUEUE_MAX) { if (m.first) notifQueue_.pop_back(); else notifQueue_.pop_front(); }
        }
    }
    if (mode_ == Mode::Player || !airplay_.active()) airplayCardPending_ = false;   // already looking at it / nothing to show
    if (airplayCardPending_ && mode_ == Mode::Idle && !handoffPending_ && !handoffGo_ && !handoffPopPending_ && blinds_ == Blinds::None && notifQueue_.empty() && now >= notifNextAllowed_) {
        airplayCardPending_ = false;
        enterPlayer();
        lastTrackTitle_ = airplay_.snapshot().title;         // so the generic track-change popup doesn't fire a second time
        trackSeen_ = true;
    }
}

// ---- Notch Video -------------------------------------------------------------------------------
// The phone's picture lives in MirrorWindow (MirrorWindow.h): attached to the top edge of the screen (always on top, can
// slide along the edge, pulled out on a liquid neck) or detached (a normal window). The notch no longer holds it.

void Overlay::setMirrorModel(const std::string& model) {
    std::lock_guard<std::mutex> lk(mirrorMu_);
    if (model == mirrorModelPending_ && !mirrorModelDirty_) return;
    mirrorModelPending_ = model; mirrorModelDirty_ = true;
}

void Overlay::refreshMirrorLook() {
    {
        std::lock_guard<std::mutex> lk(mirrorMu_);
        if (mirrorModelDirty_) { mirrorModel_ = mirrorModelPending_; mirrorModelDirty_ = false; }
    }
    mirrorLook_ = mirrorlook::profileFor(mirrorModel_, mirrorPic_.width, mirrorPic_.height);
    mirrorWin_.setLook(mirrorLook_.corner, mirrorLook_.notchW, mirrorLook_.notchH);
}

// A new picture session: the phone hangs from the top edge, centred where the notch is.
void Overlay::attachMirror() {
    const int pw = mirrorPic_.width, ph = mirrorPic_.height;
    if (pw <= 0 || ph <= 0) return;
    refreshMirrorLook();
    const int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
    mirrorScale_ = mirrorgeom::clampScale(mirrorScale_, pw, ph, sw * 0.92, sh * 0.92);
    const SIZE o = mirrorgeom::outer(mirrorScale_, pw, ph);
    const RECT r{ (sw - o.cx) / 2, 0, (sw - o.cx) / 2 + o.cx, o.cy };
    mirrorWin_.setPicture(mirrorPic_.px, pw, ph, mirrorPic_.seq);
    // The phone opens out of whatever the notch is right now (the "Connecting..." pill), so it reads as one movement.
    const bool pill = mode_ == Mode::Notify && h_.value() > 4.0;
    const int fromW = pill ? (int)std::lround(w_.value()) : NOTIF_START_W;
    const int fromH = pill ? (int)std::lround(h_.value()) : 26;
    mirrorWin_.showAttached(r, mirrorScale_, fromW, fromH);
    mirrorFloating_ = true;                               // (name kept: "the picture is shown in its own window")
    mirrorDimW_ = pw; mirrorDimH_ = ph;
    dismissMirrorConnecting();                            // the picture is here: the pill folds away behind it, immediately
}

void Overlay::dismissMirrorConnecting() {
    auto ev = std::move(mirrorConnectEv_);
    mirrorConnectEv_.reset();
    if (!ev) return;
    notifQueue_.erase(std::remove(notifQueue_.begin(), notifQueue_.end(), ev), notifQueue_.end());   // never shown yet: just drop it
    if (mode_ == Mode::Notify && !g_listOpen && curNotif_ == ev) {
        endNotification();
        notifNextAllowed_ = 0.0;
    }
}

// Called every tick. Pulls the newest picture (cheap when there is none) and hands it to the window.
void Overlay::pumpMirror() {
    mirrorWin_.tick();

    if (!mirrorWanted_ || mirrorHidden_) return;
    const bool fresh = mirrorVideo_.latest(mirrorPic_, mirrorSeq_);                  // a pointer copy, not pixels
    if (fresh) mirrorSeq_ = mirrorPic_.seq;
    if (mirrorPic_.empty()) return;

    if (fresh) {
        refreshMirrorLook();
        // Only convert as many pixels as the picture is shown with: a smaller window costs less to keep up with.
        const int pw = mirrorPic_.width, ph = mirrorPic_.height;
        const double sc = mirrorFloating_ ? mirrorWin_.scale() : mirrorScale_;
        const int shownLong = (int)std::lround(mirrorgeom::baseLong(pw, ph) * sc);
        mirrorVideo_.setMaxDim(std::clamp((int)(shownLong * 1.25), MIRROR_DECODE_MIN, MIRROR_DECODE_MAX));
    }

    if (mirrorFloating_) {
        if (fresh) mirrorWin_.setPicture(mirrorPic_.px, mirrorPic_.width, mirrorPic_.height, mirrorPic_.seq);
        return;
    }
    attachMirror();                                       // first picture of a session
}

// ---- the handoff animation -----------------------------------------------------------------------------------------------
// iPhone: AirPlay > Notch (or an NFC tag that does it) -> the whole screen pinches in, springs back out, and the notch pops
// open with the player and a soft white glow. Settings > Handoff has the switch for the pinch and a preview button.
void Overlay::requestHandoffAnim(bool preview) {
    const double now = nowSec();
    handoffPending_ = false;
    handoffGo_ = true; handoffGoAt_ = now;
    if (handoffPinchOn_ || preview) {
        if (settingsOpen_ && settingsHwnd_ && IsWindowVisible(settingsHwnd_)) {   // it would be pinched twice (its picture + the real one)
            ShowWindow(settingsHwnd_, SW_HIDE); handoffSettingsHidden_ = true; handoffGoAt_ = now + 0.12;
        }
    }
}

void Overlay::tickHandoff() {
    const double now = nowSec();
    const bool freeToShow = (mode_ == Mode::Idle || mode_ == Mode::Hover || mode_ == Mode::Player) && blinds_ == Blinds::None;
    if (handoffPending_) {
        if (freeToShow) requestHandoffAnim(false);
        else if (now - handoffPendingAt_ > 4.0) {                // never got a free moment: the plain "Connected" popup instead
            handoffPending_ = false;
            auto ev = std::make_shared<NotifEvent>();
            ev->receivedAt = now; ev->title = handoffDevice_; ev->body = L"Connected \u00B7 AirPlay"; ev->avatar = AirPlayReceiver::glyph();
            notifQueue_.push_back(ev);
        }
    }
    if (handoffGo_ && now >= handoffGoAt_) {
        handoffGo_ = false;
        const bool pinched = handoffPinchOn_ && pinch_.begin(hwnd_, now);
        handoffPopPending_ = true; handoffPopAt_ = now;      // the notch only opens once the pinch has finished (see below)
    }
    pinch_.tick(now);
    if (handoffPopPending_ && now >= handoffPopAt_ && !pinch_.active()) {   // the notch shows the song only AFTER the screen animation is over
        handoffPopPending_ = false;
        if (blinds_ == Blinds::None && (mode_ == Mode::Idle || mode_ == Mode::Hover || mode_ == Mode::Player)) {
            enterPlayer();
            lastTrackTitle_ = nowPlaying().title; trackSeen_ = true;
            handoffAt_ = now; handoffSprung_ = false;
            w_.set(scaledW(PLAYER_W * 0.78), 0.12, 1.0); h_.set(PLAYER_H * 0.78, 0.12, 1.0);
        }
    }
    if (handoffAt_ >= 0.0) {
        const float t = (float)(now - handoffAt_);
        if (!handoffSprung_ && t >= 0.18f) {
            handoffSprung_ = true; w_.set(scaledW(PLAYER_W), 0.42, 0.50); h_.set(PLAYER_H, 0.42, 0.50);
        }
        handView_.glow = handoff::glow(t);
        if (t > 1.7f) { handoffAt_ = -1.0; handView_.glow = 0; }
    }
    if (handoffSettingsHidden_ && !pinch_.active() && !handoffGo_ && !handoffPopPending_) {
        handoffSettingsHidden_ = false;
        if (settingsOpen_ && settingsHwnd_) ShowWindow(settingsHwnd_, SW_SHOWNOACTIVATE);
    }
}

void Overlay::enterPlayer() {
    mode_ = Mode::Player;
    animateSize(PLAYER_W, PLAYER_H); animateR(PLAYER_R);
    cr_.set(PLAYER_COLOR.r); cg_.set(PLAYER_COLOR.g); cb_.set(PLAYER_COLOR.b);
    animateContent(true);
    playerCollapseDeadline_ = nowSec() + PLAYER_LINGER_SECONDS;
    updateClickThrough();
}

void Overlay::showReply(const std::wstring& text) {
    mode_ = Mode::Reply;
    replyText_ = text;
    double seconds = std::clamp(REPLY_MIN_SECONDS + text.size() * 0.05, REPLY_MIN_SECONDS, REPLY_MAX_SECONDS);
    replyDeadline_ = nowSec() + seconds;
    animateR(20);
    cr_.set(REPLY_COLOR.r); cg_.set(REPLY_COLOR.g); cb_.set(REPLY_COLOR.b);
    animateContent(true);
    // reflow reply text into displayLines_/h_ the same way active typing does
    displayLines_ = wrapText(text, REPLY_W - 2 * PADDING);
    int lines = std::max(1, (int)displayLines_.size());
    animateSize(REPLY_W, std::min((double)REPLY_MAX_H, PADDING * 1.6 + lines * LINE_HEIGHT));
    updateClickThrough();
}

void Overlay::sendActiveText() {
    std::wstring text = inputText_;
    // trim
    size_t a = text.find_first_not_of(L" \t");
    size_t b = text.find_last_not_of(L" \t");
    text = (a == std::wstring::npos) ? L"" : text.substr(a, b - a + 1);
    inputText_.clear();
    recalcActiveHeight();
    if (text.empty()) return;
    if (pendingConfirm_) {                                 // "Shut down? Say yes to confirm."
        const capability::Proposal pending = *pendingConfirm_;
        pendingConfirm_.reset();
        if (nowSec() < pendingConfirmUntil_) {
            std::wstring l = text;
            std::transform(l.begin(), l.end(), l.begin(), [](wchar_t ch) { return (wchar_t)towlower(ch); });
            if (l == L"yes" || l == L"y" || l == L"yeah" || l == L"yep" || l == L"yup" || l == L"sure" || l == L"ok" || l == L"okay" || l == L"confirm" || l == L"do it" || l == L"go ahead") {
                const auto r = capabilities_.invoke(pending, true);
                deactivateTyping(true);
                showReply(r.message);
                return;
            }
            if (l == L"no" || l == L"n" || l == L"nope" || l == L"nah" || l == L"cancel" || l == L"stop" || l == L"never mind" || l == L"nevermind") {
                deactivateTyping(true);
                showReply(L"Okay, cancelled.");
                return;
            }
        }
    }
    if (democursor::isCommand(text)) {                     // Alt+L bubble: the second-cursor demo (same command as the Terminal)
        const std::wstring r = democursor::start();
        deactivateTyping(true);
        showReply(r);
        return;
    }
    { pickTarget_ = 2; std::wstring ans; if (callCommand(text, ans)) { deactivateTyping(true); showReply(ans); return; } }   // "call claude" / "hang up"
    if (isBlindsCommand(text)) { startBlinds(); return; } // handled locally
    if (isNotifTestCommand(text)) {                        // local command: preview the notification popup
        auto ev = std::make_shared<NotifEvent>();
        ev->appName = L"Discord";
        ev->title = L"alexandra_k";
        ev->body = L"hey are you coming tonight? we are meeting at the usual place around eight, bring the tickets \U0001F600";
        ev->receivedAt = nowSec();
        unreadAdd(ev, ev->receivedAt);
        deactivateTyping(true);
        showNotification(ev);
        return;
    }
    if (isUnreadTestCommand(text)) {                       // local command: fill the unread chip without waiting for messages
        struct T { const wchar_t* app; const wchar_t* who; const wchar_t* msg; };
        static const T t[] = {
            { L"Discord",  L"alexandra_k", L"hey are you coming tonight?" },
            { L"WhatsApp", L"Mom",         L"Call me when you get a minute" },
            { L"Discord",  L"dev-chat",    L"build is green again \U0001F389" },
            { L"Discord",  L"alexandra_k", L"bring the tickets!" },
            { L"WhatsApp", L"Dan",         L"see you at 8" },
        };
        const double now = nowSec();
        for (const T& x : t) {
            auto ev = std::make_shared<NotifEvent>();
            ev->appName = x.app; ev->title = x.who; ev->body = x.msg; ev->receivedAt = now;
            unreadAdd(ev, now);
        }
        deactivateTyping(true);
        enterInspect();                                    // opens the hover pill, where the chip lives
        inspectUntil_ = hoverGraceUntil_ = now + 10.0;     // long enough to try it
        return;
    }
    if (runSuggestCommand(text)) return;                   // local commands for the suggestion engine
    {   // Developer mode: Claude takes what the local assistant doesn't understand; its answer arrives later, in this bubble
        std::wstring why;
        const int route = claudeRoute(text, why);
        if (route != 0) {
            deactivateTyping(true);
            if (route == 1) { claudeTarget_ = 2; showReply(L"Asking Claude\u2026"); }
            else if (route == 3) { claudeTarget_ = 2; showReply(why); }
            else showReply(why);
            return;
        }
    }
    assistant::beginRequest(text);                         // a new request: do not reuse the last parse
    if (const auto proposal = capabilities_.resolve(text)) {
        const auto result = capabilities_.invoke(*proposal);
        deactivateTyping(true);
        if (result.status == capability::Status::NeedsConfirmation) {   // risky: wait for "yes"
            pendingConfirm_ = *proposal;
            pendingConfirmUntil_ = nowSec() + 60.0;
        }
        showReply(result.message);
        return;
    }
    deactivateTyping(true);
    showReply(assistant::fallback(text).message);          // nothing matched: a close app/window name, else a web search
}

// One request in, one answer out. The Terminal window uses this; sendActiveText() does the same steps for the Alt+L bubble.
std::wstring Overlay::runAssistant(const std::wstring& text) {
    if (democursor::isCommand(text)) return democursor::start();   // explicit local command: the second-cursor demo
    if (pendingConfirm_) {                                 // "Shut down? Say yes to confirm."
        const capability::Proposal pending = *pendingConfirm_;
        pendingConfirm_.reset();
        if (nowSec() < pendingConfirmUntil_) {
            std::wstring l = text;
            std::transform(l.begin(), l.end(), l.begin(), [](wchar_t ch) { return (wchar_t)towlower(ch); });
            for (const wchar_t* y : { L"yes", L"y", L"yeah", L"yep", L"yup", L"sure", L"ok", L"okay", L"confirm", L"do it", L"go ahead" })
                if (l == y) return capabilities_.invoke(pending, true).message;
            for (const wchar_t* n : { L"no", L"n", L"nope", L"nah", L"cancel", L"stop", L"never mind", L"nevermind" })
                if (l == n) return L"Okay, cancelled.";
        }
    }
    assistant::beginRequest(text);
    if (const auto proposal = capabilities_.resolve(text)) {
        const auto result = capabilities_.invoke(*proposal);
        if (result.status == capability::Status::NeedsConfirmation) {
            pendingConfirm_ = *proposal;
            pendingConfirmUntil_ = nowSec() + 60.0;
        }
        return result.message;
    }
    return assistant::fallback(text).message;
}

// ---------------------------------------------------------------------------------------------------------------------------
//  Developer mode: Claude as the assistant's backend (ClaudeBackend.h)
//  Local commands (reminders, volume, apps...) still run locally and instantly. What the local assistant does not understand, and
//  anything that starts with "ask claude ...", goes to Claude through the hidden browser instead of the web-search fallback.
// ---------------------------------------------------------------------------------------------------------------------------
int Overlay::claudeRoute(const std::wstring& text, std::wstring& why) {
    if (!devMode_ || !claudeOn_ || pendingConfirm_) return 0;           // off, or a "say yes" question is waiting for its answer
    if (claude_.state() == claudebackend::State::Unavailable) return 0;   // can't run (no WebView2): behave exactly as without Developer mode
    // Claude is THE assistant while it is linked: every message goes to it (it asks the local assistant to act through [[do: ...]]
    // tags). The local assistant only answers directly when Claude is not signed in yet, so Notch still works offline / unlinked.
    if (!claude_.linked()) {
        assistant::beginRequest(text);
        if (capabilities_.resolve(text)) return 0;                     // not signed in: local commands keep working as before
    }
    if (claude_.busy() || !claudePending_.empty()) { why = L"Still on the last question."; return 2; }
    if (!claude_.linked()) {                                           // not signed in yet: open the sign-in window now, answer when it's done
        claudePending_ = text; claudeSawLinking_ = false;
        claude_.beginLink();
        why = L"Sign in to Claude in the window that just opened \u2014 I'll answer as soon as you're in.";
        return 3;
    }
    claudeReq_ = claude_.ask(text, claudeRemember_);
    if (!claudeReq_) { why = L"Couldn't reach Claude."; return 2; }
    claudeHold_.clear();
    return 1;
}

bool Overlay::runAssistantAsync(const std::wstring& text) {            // the Terminal chat
    if (democursor::isCommand(text)) { terminal_.reply(democursor::start(), true); return true; }   // before Claude routing: never goes to the backend
    { pickTarget_ = 1; std::wstring ans; if (callCommand(text, ans)) { terminal_.reply(ans, true); return true; } }   // "call claude" / "hang up"
    std::wstring why;
    const int route = claudeRoute(text, why);
    if (route == 0) return false;
    if (route == 1) claudeTarget_ = 1;
    else if (route == 3) { claudeTarget_ = 1; terminal_.reply(why, false); }   // stays "answering": the reply replaces this line when it comes
    else terminal_.reply(why, true);
    return true;
}

// "call claude" starts a voice call through the hidden browser (claude.ai's voice mode); "hang up" ends it. Needs Developer mode with the
// Claude backend on and the account linked. The page asks Windows for the microphone the first time.
bool Overlay::callCommand(const std::wstring& text, std::wstring& answer) {
    std::wstring pickName;
    const int pk = claudeproto::pickCommand(text, pickName);
    if (pk != 0) {
        if (!devMode_ || !claudeOn_) { answer = L"Voices and models need Developer mode with the Claude backend switched on (Settings)."; return true; }
        if (claude_.state() == claudebackend::State::Unavailable) { answer = L"This needs WebView2, which isn't available."; return true; }
        if (!claude_.linked()) { answer = L"Link your Claude account first (Settings > Developer)."; return true; }
        if (claude_.busy()) { answer = L"Claude is busy with a question \u2014 try again in a moment."; return true; }
        const bool voice = pk == 1 || pk == 2;
        if (voice && claude_.inCall()) { answer = L"Hang up first \u2014 the voice is chosen in claude.ai's settings."; return true; }
        if (pk == 1 || pk == 3) { claude_.pickList(voice); answer = voice ? L"Looking up the voices\u2026" : L"Looking up the models\u2026"; }
        else { claude_.pickSet(voice, pickName); answer = (voice ? L"Switching the voice\u2026" : L"Switching the model\u2026"); }
        return true;
    }
    const int c = claudeproto::callCommand(text);
    if (c == 0) return false;
    if (!devMode_ || !claudeOn_) { answer = L"Calls need Developer mode with the Claude backend switched on (Settings)."; return true; }
    if (claude_.state() == claudebackend::State::Unavailable) { answer = L"Calls need WebView2, which isn't available."; return true; }
    switch (c) {
        case 1:
            if (claude_.inCall()) answer = L"Already on a call.";
            else if (!claude_.linked()) answer = L"Link your Claude account first (Settings > Developer).";
            else if (claude_.startCall()) answer = L"Calling Claude\u2026";
            else answer = L"Can't start a call right now (Claude is busy).";
            break;
        case 2: if (claude_.inCall()) { claude_.endCall(); answer = L"Hanging up\u2026"; } else answer = L"You're not on a call."; break;
        case 3: if (claude_.inCall()) { claude_.muteCall(true); answer = L"Microphone muted."; } else answer = L"You're not on a call."; break;
        case 4: if (claude_.inCall()) { claude_.muteCall(false); answer = L"Microphone on."; } else answer = L"You're not on a call."; break;
    }
    return true;
}

// The picker's answer (voice / model list, or what was switched, or why not). Goes where the command was typed; during a call the
// bubble would cover the pill, so only the Terminal chat shows it then.
void Overlay::pickEvent(const std::wstring& text) {
    std::wstring msg;
    if (text.rfind(L"failed: ", 0) == 0) msg = L"\u26A0 " + text.substr(8);
    else if (text.rfind(L"voice set: ", 0) == 0) msg = L"Voice set to " + text.substr(11) + L". It applies to the next call.";
    else if (text.rfind(L"model set: ", 0) == 0) msg = L"Model set to " + text.substr(11) + L".";
    else if (text.rfind(L"voices: ", 0) == 0) msg = L"Voices: " + text.substr(8);
    else if (text.rfind(L"models: ", 0) == 0) msg = L"Models: " + text.substr(8);
    else return;
    if (pickTarget_ == 1) terminal_.reply(msg, true);
    else if (callPillOn_) return;
    else { if (msg.size() > 300) msg = msg.substr(0, 297) + L"\u2026"; if (mode_ == Mode::Active) claudeHold_ = msg; else showReply(msg); }
}

void Overlay::callEvent(const std::wstring& status) {
    auto liveWord = [](const std::wstring& x) { return x == L"live" || x == L"listening" || x == L"thinking" || x == L"speaking" || x == L"muted" || x == L"unmuted"; };
    const bool wasLive = liveWord(callStatus_);
    callStatus_ = status;
    std::wstring msg;
    if (status == L"connecting") { callMuted_ = false; callStartAt_ = 0; enterCallPill(3.5); return; }
    if (status == L"muted") callMuted_ = true; else if (status == L"unmuted") callMuted_ = false;
    if (liveWord(status) && !wasLive) callStartAt_ = nowSec();                   // the timer starts when the call is really live
    if (status == L"ended") { leaveCallPill(); return; }                         // the pill melts away: no bubble needed
    if (status.rfind(L"failed: ", 0) == 0) {
        leaveCallPill();
        msg = L"\u26A0 Call failed \u2014 " + status.substr(8);
        if (mode_ == Mode::Active) claudeHold_ = msg; else showReply(msg);
    }
}

void Overlay::enterCallPill(double expandSeconds) {
    callPillOn_ = true;
    callExpandUntil_ = nowSec() + expandSeconds;
    mode_ = Mode::Pending;
    pendingContent_ = std::wstring(L"voicecall");
    animateSize(callpill::W, callpill::H); animateR(callpill::R);
    cr_.set(0); cg_.set(0); cb_.set(0);
    animateContent(true);
    updateClickThrough();
}

void Overlay::leaveCallPill() {
    const bool was = callPillOn_;
    callPillOn_ = false; callStartAt_ = 0; callMuted_ = false;
    callMeter_.reset(); callOutS_.reset(); callMicS_.reset(); callSpeakGate_.reset(); callLevelT_ = 0;
    if (was && pendingContent_ && *pendingContent_ == L"voicecall") enterIdle();
}

callpill::Geom Overlay::callGeomNow() const {
    const float w = (float)w_.value(), h = (float)h_.value();
    return callpill::geom(WINDOW_W / 2.0f - w / 2.0f, WINDOW_W / 2.0f + w / 2.0f, 0.0f, h, w > callpill::EXPANDED_MIN_W);
}

void Overlay::callPillTick() {
    if (!callPillOn_) return;
    if (!claude_.inCall()) { leaveCallPill(); return; }
    if (callStartAt_ > 0.0) {                                                    // live: read the real levels (cheap: two peak reads)
        const double tn = nowSec();
        const float dt = callLevelT_ > 0.0 ? (float)std::min(tn - callLevelT_, 0.25) : 0.0f;
        callLevelT_ = tn;
        callMeter_.poll(tn);
        callOutS_.step(audiolevel::shape(callMeter_.output()), dt);
        callMicS_.step(callMuted_ ? 0.0f : audiolevel::shape(callMeter_.mic()), dt);
        callSpeakGate_.step(callMeter_.output(), tn);
    }
    if (mode_ == Mode::Idle && !pendingContent_ && blinds_ == Blinds::None) { enterCallPill(0.8); return; }   // something else closed the notch: bring the call back
    if (mode_ == Mode::Pending && pendingContent_ && *pendingContent_ == L"voicecall" && nowSec() > callExpandUntil_ && w_.target() > callpill::COMPACT_W + 1.0) {
        animateSize(callpill::COMPACT_W, callpill::COMPACT_H); animateR(callpill::COMPACT_R);
    }
}

void Overlay::claudeTick() {
    using K = claudebackend::Event::Kind;
    auto deliver = [&](const std::wstring& text, bool done) {
        if (claudeTarget_ == 1) terminal_.reply(text, done);
        else if (claudeTarget_ == 2 && done) {                          // the bubble is small: a short answer, the rest belongs in the Terminal chat
            std::wstring t = text;
            if (t.size() > 300) t = t.substr(0, 297) + L"\u2026";
            if (mode_ == Mode::Active) claudeHold_ = t; else showReply(t);
        }
        if (done) { claudeReq_ = 0; claudeTarget_ = 0; }
    };
    if (!claudeHold_.empty() && mode_ != Mode::Active) { const std::wstring h = std::move(claudeHold_); claudeHold_.clear(); showReply(h); }
    if (!claudePending_.empty()) {                                     // waiting for the sign-in window
        const claudebackend::State st = claude_.state();
        if (st == claudebackend::State::Linking) claudeSawLinking_ = true;
        if (claude_.linked() && st != claudebackend::State::Linking) {
            const std::wstring q = std::move(claudePending_); claudePending_.clear();
            claudeReq_ = claude_.ask(q, claudeRemember_);
            if (!claudeReq_) deliver(L"Couldn't reach Claude.", true);
        } else if (claudeSawLinking_ && st != claudebackend::State::Linking && st != claudebackend::State::Starting) {
            claudePending_.clear();
            deliver(L"Sign-in cancelled \u2014 nothing was sent.", true);
        }
    }
    claudebackend::Event e;
    while (claude_.poll(e)) {
        if (e.kind == K::Call) { callEvent(e.text); continue; }
        if (e.kind == K::Pick) { pickEvent(e.text); continue; }
        if (e.kind == K::State || e.id == 0 || e.id != claudeReq_) continue;   // state changes redraw Settings by themselves; stale answers are dropped
        if (e.kind == K::Failed) { deliver(L"\u26A0 " + e.text, true); continue; }
        // Claude can ask for things to be done with [[do: ...]] tags. The user never sees the tags; the commands run (once, on the final reply).
        const auto ap = claudeproto::extractActions(e.text, e.kind == K::Partial);
        std::wstring shown = ap.text;
        if (e.kind == K::Final && !ap.commands.empty()) {
            const std::wstring note = runClaudeActions(ap.commands);
            if (!note.empty()) shown += (shown.empty() ? L"" : L"\n\n") + note;
        }
        deliver(shown, e.kind != K::Partial);
    }
}

// Runs what Claude asked for. Each command goes through the SAME local assistant as if you had typed it (capabilities_.resolve ->
// invoke), so Claude gets exactly the narrow, tested operations in ASSISTANT.md and never a shell. It is never pre-approved: a
// consequential one (shut down, restart, force quit...) stops here and asks you to say "yes", like when you type it yourself.
// At most kMaxClaudeActions per reply. Returns the lines to show under Claude's answer.
std::wstring Overlay::runClaudeActions(const std::vector<std::wstring>& cmds) {
    constexpr size_t kMaxClaudeActions = 5;
    std::wstring out;
    auto add = [&](const std::wstring& line) { if (!out.empty()) out += L"\n"; out += L"\u2022 " + line; };
    size_t n = 0;
    for (const std::wstring& c : cmds) {
        if (n++ >= kMaxClaudeActions) { add(L"Skipped the rest (at most 5 actions per reply)."); break; }
        if (democursor::isCommand(c)) { add(democursor::start()); continue; }
        assistant::beginRequest(c);
        const auto proposal = capabilities_.resolve(c);
        if (!proposal) { add(L"Couldn't do: " + c); continue; }
        const auto result = capabilities_.invoke(*proposal);          // explicitlyApproved = false: risky ones come back as a question
        if (result.status == capability::Status::NeedsConfirmation) {
            if (pendingConfirm_) { add(L"Skipped (already waiting for your answer): " + c); continue; }
            pendingConfirm_ = *proposal;
            pendingConfirmUntil_ = nowSec() + 60.0;
            add(result.message);                                      // "Shut down? Say yes to confirm."
            break;                                                    // later actions wait: the order matters and the answer is yours
        }
        add(result.message.empty() ? c : result.message);
    }
    return out;
}

void Overlay::setDevMode(bool on) {
    devMode_ = on; notchsettings::saveDeveloperMode(on);
    genT_[(int)pull::GenRow::DevMode].target = on ? 1.0f : 0.0f;
    if (on) { if (claudeOn_) claude_.warm(); }
    else {
        claude_.shutdown();                                            // the hidden browser goes away (the login stays)
        claudeReq_ = 0; claudeTarget_ = 0;
        if (bubblePage_ == (int)pull::SettingsPage::Developer) bubblePage_ = (int)pull::SettingsPage::General;
    }
}

void Overlay::fillDevPage(PullFrame& pf) {
    for (int i = 0; i < pull::GEN_ROWS; ++i) pf.genSwitch[i] = genT_[i].pos;
    pf.notchIsland = g_notchIsland; pf.notchWidthPct = (int)std::lround(g_notchWidthScale * 100.0);
    pf.devMode = devMode_;
    pf.devSwitch[0] = devT_[0].pos; pf.devSwitch[1] = devT_[1].pos;
    const claudebackend::State st = claude_.state();
    pf.claudeInfo = claude_.statusText();
    if (pf.claudeInfo.size() > 30) pf.claudeInfo = pf.claudeInfo.substr(0, 29) + L"\u2026";      // one line, beside the button
    pf.claudeNote = st == claudebackend::State::Unavailable
        ? L"WebView2 isn't available here (WebView2Loader.dll or the runtime)."
        : L"Signs in to claude.ai in a hidden browser. It drives the website, so it can break when the site changes.";
    pf.claudeUsable = st != claudebackend::State::Unavailable;
    pf.claudeButton = st == claudebackend::State::Unavailable ? L"" : st == claudebackend::State::Linking ? L"Cancel" : claude_.linked() ? L"Unlink" : L"Link";
}

void Overlay::initAssistant() {
    auto& h = assistant::host();
    h.addReminder = [](const std::wstring& title, const std::wstring& list, bool hasDue, int y, int m, int d, bool hasTime, int hh, int mm) {
        return assistant::remindersAddRemote(title, list, hasDue, y, m, d, hasTime, hh, mm);   // Reminders.exe is a separate process
    };
    h.showReminders = [] { reminders_show(); };
    h.openBuiltin = [](const std::wstring& name) {
        if (name == L"mission control" && missioncontrol_enabled()) { missioncontrol_toggle(); return true; }
        return false;
    };
    h.mediaToggle = [this] { if (airplay_.active()) return; media_.togglePlayPause(); };
    h.mediaNext   = [this] { if (!airplay_.active()) media_.skipNext(); };
    h.mediaPrev   = [this] { if (!airplay_.active()) media_.skipPrevious(); };
    h.mediaPlaying = [this] { return nowPlaying().playing; };
    h.nowPlaying = [this] {
        const NowPlayingSnapshot s = nowPlaying();
        if (s.title.empty()) return std::wstring();
        return s.artist.empty() ? s.title : s.title + L" \u2014 " + s.artist;
    };
    terminal_.setHandler([this](const std::wstring& t) { return runAssistant(t); });
    terminal_.setAsyncHandler([this](const std::wstring& t) { return runAssistantAsync(t); });   // Developer mode: Claude answers, a while later
    terminal_.setOnClear([this] { claude_.newChat(); });                                         // "clear" also starts a fresh conversation
    terminal_.setOnDocked([this] { enterInspect(); });          // the chat has flown into the notch: the notch opens for a moment, orb inside
    assistant::scheduler().load();
}

void Overlay::assistantTick() {
    auto& sch = assistant::scheduler();
    if (sch.items().empty() || mode_ == Mode::Active) return;       // never interrupt typing
    static double lastPoll = 0.0;
    const double now = nowSec();
    if (now - lastPoll < 0.5) return;
    lastPoll = now;
    for (const auto& due : sch.popDue()) {
        MessageBeep(MB_ICONASTERISK);
        auto ev = std::make_shared<NotifEvent>();
        ev->appName = due.first; ev->title = due.first; ev->body = due.second; ev->receivedAt = now;
        showNotification(ev);
    }
}

void Overlay::interruptOverlay() {
    // What "dismiss" means depends on what's currently open. This is the
    // single place that decision gets made, so the global Esc poll and the
    // global click-off poll (see pollHotkeysAndClipboard) both funnel
    // through the same logic instead of duplicating it.
    if (blinds_ == Blinds::Closing || blinds_ == Blinds::Holding) { cancelBlinds(); return; }
    if (bubbleOpen_) { closeBubble(); return; }
    if (callPillOn_ && mode_ == Mode::Pending && pendingContent_ && *pendingContent_ == L"voicecall") return;   // Esc / click-off never end a call: hang up does
    switch (mode_) {
        case Mode::Active:
            // discard whatever was being typed and back out entirely,
            // matching the existing Esc-while-typing behavior
            deactivateTyping(true);
            enterIdle();
            break;
        case Mode::Pending:
        case Mode::Reply:
        case Mode::Player:
            enterIdle();
            break;
        case Mode::Mirror:
            mirrorHidden_ = true;                               // Esc closes the picture; the phone keeps mirroring
            enterIdle();
            break;
        case Mode::Notify:
            endNotification();
            break;
        case Mode::Tray:
            // don't yank the tray away out from under an in-flight OS
            // drag-and-drop (external file drag currently hovering it)
            if (!oleDragActive_) enterIdle();
            break;
        case Mode::Hover:
            if (nowSec() < inspectUntil_) {   // an Alt+; popup: Esc / click-off closes it
                inspectUntil_ = 0.0; hoverGraceUntil_ = 0.0;
                enterIdle();
            }
            break;
        default:
            break; // Idle: nothing open to dismiss
    }
}

// ---------------------------------------------------------------------
// input handling
void Overlay::onMouseMove(POINT screenPt) {
    if (pull_.pressed()) {
        pull_.move((float)screenPt.x, (float)screenPt.y);
        hoverGraceUntil_ = nowSec() + 0.25;       // the stretched notch outgrows the hover zone: don't let hover-exit fire mid-pull
    }
    RECT hit = hoverHitRectScreen();
    bool inside = PtInRect(&hit, screenPt);
    // Idle is now "hidden": it opens via the top-edge dwell in onTimerTick,
    // not by the cursor touching an invisible pill. Only a waiting (Pending)
    // pill reacts to plain hover.
    if (mode_ == Mode::Pending && inside) {
        enterHover();
    } else if (mode_ == Mode::Hover && !inside && nowSec() >= hoverGraceUntil_) {
        if (pendingContent_) {
            mode_ = Mode::Pending;
            animateContent(true);
            if (callPillOn_ && *pendingContent_ == L"voicecall") callExpandUntil_ = nowSec() + 0.6;   // callPillTick settles it to the compact island
            for (auto& s : STATES) {
                if (s.content && *pendingContent_ == s.content) { animateSize(s.w, s.h); animateR(s.r); break; }
            }
            updateClickThrough();
        } else {
            enterIdle(); // already sets w_/h_/r_/colors/contentAlpha and calls updateClickThrough()
            g_blister.rearm();   // the cursor just walked away: let the pill shrink back through the bulge with it
        }
    }

    // tray drag-out: once past the movement threshold, kick off a real OS
    // drag for the pressed chip (blocking call, matches DRAG_START_THRESHOLD)
    if (pressedChipIndex_ >= 0 && !dragOutInFlight_) {
        int dx = screenPt.x - pressedChipOrigin_.x, dy = screenPt.y - pressedChipOrigin_.y;
        if (dx * dx + dy * dy > DRAG_START_THRESHOLD * DRAG_START_THRESHOLD) {
            dragOutInFlight_ = true;
            std::vector<std::wstring> paths;
            auto sel = tray_.selectedIndices();
            if (std::find(sel.begin(), sel.end(), pressedChipIndex_) == sel.end()) {
                tray_.clearSelection();
                tray_.toggleSelect(pressedChipIndex_, false);
                sel = { pressedChipIndex_ };
            }
            for (int idx : sel) paths.push_back(tray_.files()[idx].path);
            DWORD effect = 0;
            const bool landed = StartFileDrag(hwnd_, paths, &effect);
            // Re-read the folder instead of trusting the in-memory list: a MOVE took the files out of the folder
            // (they vanish from the tray), a COPY leaves them there. (removeAt alone was undone by the next rescan.)
            if (landed) tray_.rescan();
            (void)effect;
            pressedChipIndex_ = -1;
            dragOutInFlight_ = false;
        }
    }

    if (rubberBanding_) {
        RECT wr; GetWindowRect(hwnd_, &wr);
        POINT a = rubberOrigin_, b = screenPt;
        RECT r{ std::min(a.x, b.x) - wr.left, std::min(a.y, b.y) - wr.top,
                std::max(a.x, b.x) - wr.left, std::max(a.y, b.y) - wr.top };
        rubberRectLogical_ = r;
        tray_.rubberBandSelect(r, chipRectsLogical());
    }

    // live scrub-bar drag while the player card is open, matching Python's
    // MOUSEMOTION handler -- updates the visual position every move, and
    // only actually issues the OS seek once on button-up (see onLButtonUp).
    if (scrubbing_ && mode_ == Mode::Player) {
        RECT wr; GetWindowRect(hwnd_, &wr);
        POINT client{ screenPt.x - wr.left, screenPt.y - wr.top };
        float cxp = WINDOW_W / 2.0f;
        float w = (float)w_.value();
        float x0 = cxp - w / 2.0f, x1 = cxp + w / 2.0f;
        float barX0 = x0 + PLAYER_PAD, barX1 = x1 - PLAYER_PAD;
        float span = std::max(1.0f, barX1 - barX0);
        scrubFrac_ = std::clamp(((float)client.x - barX0) / span, 0.0f, 1.0f);
        playerCollapseDeadline_ = nowSec() + PLAYER_LINGER_SECONDS;
    }
}

void Overlay::onLButtonDown(POINT screenPt) {
    if (handleBubbleClick(screenPt)) return;           // the Settings popup is a surface of its own, above everything else
    if (mode_ == Mode::Hover && !pull_.pressed()) {   // press on the notch: nothing happens until we know click vs drag
        {   // where on the notch you pressed is the main evidence for what you mean (middle = selector, outer edges = storage)
            const RECT pr = pillRectScreen();
            pull_.press((float)screenPt.x, (float)screenPt.y, (pr.left + pr.right) / 2.0f, (pr.right - pr.left) / 2.0f);
        }
        SetCapture(hwnd_);                             // keep getting the button-up even if the cursor leaves the window
        return;
    }
    handleClick(screenPt);
}

void Overlay::finishPull() {
    if (!pull_.pressed()) return;
    if (GetCapture() == hwnd_) ReleaseCapture();
    const pull::View pv = pull_.view();               // snapshot BEFORE release() resets the lean / distance
    POINT pt; GetCursorPos(&pt);
    switch (pull_.release()) {
        case pull::Outcome::Click:
            handleClick(pt);
            break;
        case pull::Outcome::OpenTray:
            pull_.handOff();
            trayPulling_ = false;
            settleTrayFromPull();
            break;
        case pull::Outcome::Commit: {
            // The circle you let go of becomes the popup: it grows from exactly where (and as big as) it is right now.
            const pull::Body b = pull::bodyOf(pv, (float)w_.value(), (float)h_.value(),
                                              (float)std::min(r_.value(), h_.value() / 2.0));
            const float fx = WINDOW_W / 2.0f + pv.islandLean;
            const int tile = pull_.selected();
            pull_.clearFinished();
            trayPulling_ = false;
            // The tray itself is gone (it was drawn as the circle, never as a pill while off the edge), so close the real
            // notch behind it at once; otherwise a full-size tray would flash back at the top as the circle lets go.
            w_.snap(NOTCH_SLIT_W); h_.snap(0.0); r_.snap(STATES[0].r); contentAlpha_.snap(0.0);
            enterIdle();
            if (tile == (int)pull::Tile::Spaces) {        // Spaces is a window of its own (Spaces.cpp), not the placeholder popup
                RECT wr; GetWindowRect(hwnd_, &wr);
                spaces_.open(wr.left + (int)std::lround(fx), wr.top + (int)std::lround(b.cy));
            } else if (tile == (int)pull::Tile::Apps) {   // so is Apps (Apps.cpp): the launcher for Reminders, Mission Control, ...
                RECT wr; GetWindowRect(hwnd_, &wr);
                apps_.open(wr.left + (int)std::lround(fx), wr.top + (int)std::lround(b.cy));
            } else if (tile == (int)pull::Tile::Terminal) {   // and Terminal (Terminal.cpp): the assistant's chat window
                RECT wr; GetWindowRect(hwnd_, &wr);
                terminal_.open(wr.left + (int)std::lround(fx), wr.top + (int)std::lround(b.cy));
            } else {
                openBubble(tile, fx, b.cy, b.w, b.h, b.r);
            }
            break;
        }
        default:                                      // SpringBack
            if (trayPulling_) { trayPulling_ = false; pull_.handOff(); settleTrayFromPull(); }   // it had already opened under the hand: letting go keeps it open
            else if (mode_ == Mode::Hover) enterHover();                               // the notch was following the hand: settle back to its hover size
            break;
    }
    updateClickThrough();
}

// Live pull. One gesture, two readings (Pull.h decides which, continuously and behind the scenes: where you pressed on the
// notch + how fast you started to pull; `intent` blends 0 = storage .. 1 = selector, and never jumps).
//  * STORAGE (the share of the intent that is 1 - intent): the notch IS the hand. Its bottom edge follows the cursor and its
//    width spreads sideways ahead of it, so opening the tray is one continuous motion (no letting go). Past TRAY_AT it commits
//    (the files fade in); past the open tray it resists like a rubber band (Gesture::over). Pulling back up un-commits it.
//  * SELECTOR (intent): the notch stays closed here; Pull.h / Renderer narrow it into a bulb and draw it out of the edge
//    (RendererPull.cpp). Because the pill's targets below are scaled by (1 - intent), the tray never grows first and
//    shrinks later: the two outcomes do not compete.
void Overlay::drivePull() {
    if (!pull_.pressed()) { trayPulling_ = false; return; }
    if (!pull_.dragging()) return;
    if (mode_ != Mode::Hover && !(mode_ == Mode::Tray && trayPulling_)) return;

    // Rubber-band resistance: progress p rises steeply at first and flattens out (p = 1 - e^(-d/L); ~0.5 at the commit point).
    const double d = pull_.distance();
    const double L = 64.0;
    const double storage = 1.0 - (double)pull_.intent();               // how much of this pull is reading as "open the storage"
    const double p = (1.0 - std::exp(-d / L)) * storage;
    const double commitP = 1.0 - std::exp(-(double)pull::TRAY_AT / L);
    const double releaseP = 1.0 - std::exp(-(double)(pull::TRAY_AT - 14.0f) / L);   // hysteresis: no flicker at the line
    const bool wantsTray = pull_.wantsStorage();
    if (!trayPulling_ && wantsTray && p >= commitP) { trayPulling_ = true; beginTrayMode(); }
    else if (trayPulling_ && (p < releaseP || !wantsTray)) { trayPulling_ = false; mode_ = Mode::Hover; animateContent(false); updateClickThrough(); }

    const double pw = 1.0 - (1.0 - p) * (1.0 - p);                    // width leads: it parts sideways first, the height pours down behind it
    const double wT = scaledW(hoverW()) + (scaledW(TRAY_W) - scaledW(hoverW())) * pw;
    const double hT = hoverH() + (TRAY_H - hoverH()) * p + (trayPulling_ ? (double)pull_.over() : 0.0);
    const double rT = STATES[0].r + (TRAY_R - STATES[0].r) * p;
    w_.set(wT, 0.13, 1.0);    // critically damped, a touch of lag: follows the hand like something with weight, no overshoot while held
    h_.set(hT, 0.12, 1.0);
    r_.set(rT, 0.13, 1.0);
    hoverGraceUntil_ = nowSec() + 0.25;
}

// Let go after the tray opened under the hand: finish the last bit of the opening with one soft, barely-overshooting
// spring (rather than the big arrival bounce used for a button-click open).
void Overlay::settleTrayFromPull() {
    beginTrayMode();
    w_.set(scaledW(TRAY_W), 0.34, 0.88);
    h_.set(TRAY_H, 0.34, 0.88);
    r_.set(TRAY_R, 0.34, 0.9);
}

void Overlay::syncGeneralSwitches() {
    const bool on[4] = { windowchrome_master(), windowchrome_buttons(), windowchrome_squircle(), devMode_ };
    for (int i = 0; i < 4; ++i) { genT_[i].tune(0.28f, 0.62f); genT_[i].snap(on[i] ? 1.0f : 0.0f); }
}

void Overlay::openBubble(int tile, float fromX, float fromY, float fromW, float fromH, float fromR) {
    if (tile == (int)pull::Tile::Settings && settingsOpen_) {      // already open somewhere: just bring it forward
        SetWindowPos(settingsHwnd_, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        if (settingsClosing_) { settingsClosing_ = false; settingsT_.target = 1.0f; }   // was on its way out: bring it back
        return;
    }
    bubbleTile_ = tile; bubbleOpen_ = true;
    bubbleFromX_ = fromX; bubbleFromY_ = fromY;
    bubbleFromW_ = fromW; bubbleFromH_ = fromH; bubbleFromR_ = fromR;
    bubbleCx_ = WINDOW_W / 2.0f;
    bubbleCy_ = std::clamp(fromY, 10.0f + pull::BUBBLE_H / 2.0f, (float)WINDOW_H - 10.0f - pull::BUBBLE_H / 2.0f);
    bubbleT_.tune(0.19f, 0.86f);                    // quick and nearly critically damped: inflates in ~0.2s, one small swell, no wobble
    bubbleT_.snap(0.0f);
    bubbleT_.target = 1.0f;
    mcSwitchT_.tune(0.28f, 0.62f);                       // a little spring: the knob settles with a soft overshoot
    mcSwitchT_.snap(missioncontrol_enabled() ? 1.0f : 0.0f);
    syncGeneralSwitches();
    updateClickThrough();
}

void Overlay::closeBubble() {
    bubbleOpen_ = false;
    bubbleT_.target = 0.0f;
    endHotkeyCapture();
}

// ---- Settings: recording a new Mission Control shortcut --------------------------------------------------------------
// While recording, the keyboard hook (onKeyboardHook) eats every key so the combination never reaches another app, and
// notes the first non-modifier key pressed while at least one modifier is held. pollHotkeyCapture() then applies it.
void Overlay::beginHotkeyCapture(int target) {
    hkTarget_ = target; endField();
    hkCapturing_ = true; hkResultReady_ = false; hkCancelRequested_ = false; hkHeldMods_ = 0;
    hkNote_.clear();
}
void Overlay::endHotkeyCapture() {
    hkCapturing_ = false; hkResultReady_ = false;
}
void Overlay::pollHotkeyCapture() {
    if (hkCancelRequested_) {                       // Esc while recording: stop recording, and keep that same Esc from also closing the popup
        hkCancelRequested_ = false;
        endHotkeyCapture(); endField();
        hkEscGraceUntil_ = nowSec() + 0.4;
    }
    if (!hkNote_.empty() && nowSec() > hkNoteUntil_) hkNote_.clear();
    if (!trayNote_.empty() && nowSec() > trayNoteUntil_) trayNote_.clear();
    if (connectRequested_) {                        // Enter in the address / code field
        connectRequested_ = false;
        while (!ipText_.empty() && ipText_.back() == L' ') ipText_.pop_back();
        if (ipText_.empty()) beginField(1);
        else if (codeText_.empty()) beginField(2);
        else { endField(); connectToTray(); }
    }
    if (!hkCapturing_ || !hkResultReady_) return;
    const UINT mods = hkGotMods_, vk = hkGotVk_;
    const int target = hkTarget_;
    endHotkeyCapture();
    auto note = [&](const wchar_t* t) { hkNote_ = t; hkNoteUntil_ = nowSec() + 3.0; };
    if (mods == MOD_ALT && (vk == 'L' || vk == 'K' || (int)vk == INSPECT_VK)) { note(L"Used by Notch"); return; }   // Notch's own Alt+L / Alt+;
    if (target == 1) {                                                                                   // the tray's shortcut
        if (mods == missioncontrol_hotkey_mods() && vk == missioncontrol_hotkey_vk()) { note(L"Used by Mission Control"); return; }
        trayHkMods_ = mods; trayHkVk_ = vk;
        notchsettings::saveTrayHotkey(mods, vk);
        return;
    }
    if (mods == trayHkMods_ && vk == trayHkVk_) { note(L"Used by Tray"); return; }
    if (!missioncontrol_set_hotkey(mods, vk)) note(L"Already in use");
}

// ---- Settings > Tray ------------------------------------------------------------------------------------------------------
namespace {
// Text off the clipboard, cut down to what an address / code may contain.
std::wstring clipboardForField(bool digitsOnly) {
    std::wstring out;
    if (!OpenClipboard(nullptr)) return out;
    if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
        if (const wchar_t* t = (const wchar_t*)GlobalLock(h)) {
            for (const wchar_t* p = t; *p && out.size() < 64; ++p) {
                const wchar_t ch = *p;
                const bool digit = ch >= L'0' && ch <= L'9';
                if (digit || (!digitsOnly && ((ch >= L'a' && ch <= L'z') || (ch >= L'A' && ch <= L'Z') || ch == L'.' || ch == L':' || ch == L'-'))) out += ch;
            }
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
    return out;
}
// The local copy of another PC's tray lives here (one folder per address).
std::wstring remoteCacheDir(const std::wstring& host) {
    wchar_t buf[MAX_PATH * 2];
    const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH * 2);
    std::wstring d = (n > 0 && n < MAX_PATH * 2) ? std::wstring(buf) : std::wstring(L".");
    std::wstring h = host;
    for (auto& ch : h) if (!iswalnum(ch) && ch != L'.' && ch != L'-') ch = L'_';
    d += L"\\NotchOverlay\\Remote\\" + h;
    SHCreateDirectoryExW(nullptr, d.c_str(), nullptr);
    return d;
}
}

void Overlay::setTrayNote(const wchar_t* text) { trayNote_ = text; trayNoteUntil_ = nowSec() + 3.0; }
void Overlay::beginField(int which) { endHotkeyCapture(); fieldFocus_ = which; }

std::wstring Overlay::shareInfoText() {
    if (!shareOn_) return L"";
    const double now = nowSec();
    if (now > shareAddrAt_ + 5.0) { shareAddr_ = traysync::localAddress(); shareAddrAt_ = now; }
    if (!shareHost_.running()) { const std::wstring e = shareHost_.lastError(); return e.empty() ? L"Not running" : e; }
    if (shareAddr_.empty()) return L"No network \u00b7 code " + shareCode_;
    return L"Address " + shareAddr_ + L" \u00b7 code " + shareCode_;
}

std::wstring Overlay::traySigText() {
    return trayNote_ + L"|" + ipText_ + L"|" + codeText_ + L"|" + std::to_wstring(fieldFocus_) + L"|" +
           std::to_wstring((int)std::lround(shareSwitchT_.pos * 1000.0f)) + L"|" + shareInfoText() + L"|" +
           (connectActive_ ? shareClient_.status() : std::wstring()) + L"|" + notchsettings::hotkeyText(trayHkMods_, trayHkVk_) + L"|" +
           std::to_wstring(hkTarget_) + L"|" + tray_.dir();
}

void Overlay::fillTrayPage(PullFrame& pf) {
    pf.trayDir = tray_.dir();
    pf.trayHkCapturing = hkCapturing_ && hkTarget_ == 1;
    pf.hkCapturing = hkCapturing_ && hkTarget_ == 0;
    pf.trayHkText = notchsettings::hotkeyText(trayHkMods_, trayHkVk_);
    pf.shareSwitch = shareSwitchT_.pos;
    pf.shareInfo = shareInfoText();
    pf.ipText = ipText_; pf.codeText = codeText_; pf.fieldFocus = fieldFocus_;
    pf.connected = connectActive_ && shareClient_.state() != traysync::ClientState::BadCode;
    pf.connStatus = connectActive_ ? shareClient_.status() : std::wstring();
    pf.trayNote = trayNote_;
}

void Overlay::toggleTrayFromHotkey() {
    if (blinds_ != Blinds::None || mode_ == Mode::Mirror) return;
    if (mode_ == Mode::Tray) { if (!oleDragActive_) enterIdle(); return; }          // second press closes it
    if (bubbleOpen_) closeBubble();
    if (mode_ == Mode::Active) deactivateTyping(true);
    if (mode_ == Mode::Player) scrubbing_ = false;
    if (mode_ == Mode::Notify) endNotification();
    if (pull_.pressed()) pull_.cancel();
    trayPulling_ = false;
    ensureShown();
    if (h_.value() < 1.0) w_.snap(NOTCH_SLIT_W);                                    // opening from hidden: grows out of the slit
    tray_.rescan();
    hoverGraceUntil_ = nowSec() + 0.5;
    enterTray();
}

void Overlay::pickTrayFolder() {
    if (connectActive_) { setTrayNote(L"Disconnect first"); return; }               // the tray is another PC's folder right now
    IFileOpenDialog* dlg = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg))) || !dlg) return;
    DWORD opts = 0; dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    dlg->SetTitle(L"Choose the tray folder");
    dlg->SetOkButtonLabel(L"Choose");
    {   // start in the current tray folder
        IShellItem* cur = nullptr;
        if (SUCCEEDED(SHCreateItemFromParsingName(tray_.dir().c_str(), nullptr, IID_PPV_ARGS(&cur))) && cur) { dlg->SetFolder(cur); cur->Release(); }
    }
    std::wstring picked;
    if (SUCCEEDED(dlg->Show(settingsHwnd_))) {
        IShellItem* it = nullptr;
        if (SUCCEEDED(dlg->GetResult(&it)) && it) {
            PWSTR p = nullptr;
            if (SUCCEEDED(it->GetDisplayName(SIGDN_FILESYSPATH, &p)) && p) { picked = p; CoTaskMemFree(p); }
            it->Release();
        }
    }
    dlg->Release();
    if (picked.empty() || _wcsicmp(picked.c_str(), tray_.dir().c_str()) == 0) return;
    const bool hasFiles = tray_.count() > 0;
    if (hasFiles) {
        const int ans = MessageBoxW(settingsHwnd_, L"Move the files that are in the tray now to the new folder?", L"Tray folder",
                                    MB_YESNO | MB_ICONQUESTION | MB_SETFOREGROUND | MB_TOPMOST);
        if (ans == IDYES) {
            const int failed = tray_.moveFilesTo(picked);
            if (failed > 0) setTrayNote(L"Some files could not be moved");
        }
    }
    if (!tray_.setDir(picked)) { setTrayNote(L"Can\u2019t use that folder"); return; }
    if (shareOn_) shareHost_.setDir(tray_.dir());
}

void Overlay::setShare(bool on) {
    if (on && connectActive_) disconnectFromTray();                                 // a tray is either shared or borrowed, never both
    if (on) {
        if (shareCode_.empty()) { shareCode_ = traysync::newCode(); notchsettings::saveShareCode(shareCode_); }
        if (!shareHost_.start(tray_.dir(), shareCode_)) {
            const std::wstring e = shareHost_.lastError();
            setTrayNote(e.empty() ? L"Couldn\u2019t start sharing" : e.c_str());
            on = false;
        }
    } else {
        shareHost_.stop();
    }
    shareOn_ = on;
    shareAddrAt_ = -100.0;
    notchsettings::saveShareEnabled(on);
    shareSwitchT_.target = on ? 1.0f : 0.0f;
}

void Overlay::connectToTray() {
    while (!ipText_.empty() && ipText_.back() == L' ') ipText_.pop_back();
    if (ipText_.empty()) { beginField(1); return; }
    if (codeText_.empty()) { beginField(2); return; }
    if (shareOn_) setShare(false);
    shareClient_.stop();
    const std::wstring cache = remoteCacheDir(ipText_);
    if (!tray_.setDir(cache, false)) { setTrayNote(L"Couldn\u2019t prepare the local copy"); return; }
    shareClient_.start(ipText_, codeText_, cache);
    connectActive_ = true;
    notchsettings::saveConnect(ipText_, codeText_);
    notchsettings::saveConnectActive(true);
}

void Overlay::disconnectFromTray() {
    shareClient_.stop();
    connectActive_ = false;
    notchsettings::saveConnectActive(false);
    tray_.restoreSavedDir();                                                         // back to the folder chosen in Settings
}

RECT Overlay::bubbleRectScreen() const {
    RECT wr; GetWindowRect(hwnd_, &wr);
    RECT r;
    r.left   = wr.left + (LONG)(bubbleCx_ - pull::BUBBLE_W / 2.0f);
    r.right  = wr.left + (LONG)(bubbleCx_ + pull::BUBBLE_W / 2.0f);
    r.top    = wr.top  + (LONG)(bubbleCy_ - pull::BUBBLE_H / 2.0f);
    r.bottom = wr.top  + (LONG)(bubbleCy_ + pull::BUBBLE_H / 2.0f);
    return r;
}

// A press while a popup is open inside the notch's window (the placeholder tiles, or Settings while it is still growing out
// of the circle). Returns true if it landed on the popup, so it never reaches the notch underneath. A press outside the popup
// is not ours: click-off (interruptOverlay) closes it. The finished Settings popup is its own window: see settingsWndProc.
bool Overlay::handleBubbleClick(POINT screenPt) {
    if (!bubbleOpen_) return false;
    RECT wr; GetWindowRect(hwnd_, &wr);
    const float x = (float)(screenPt.x - wr.left), y = (float)(screenPt.y - wr.top);
    return pull::bubbleBox(bubbleCx_, bubbleCy_).contains(x, y);
}

// ---- the Settings popup's own window ------------------------------------------------------------------------------------
// The popup is drawn by a second Renderer onto its own 900x680 surface, centred there, and only the popup's rectangle (plus
// shadow margin) is handed to UpdateLayeredWindow -- so it is exactly the same picture as inside the notch, in a window you
// can put anywhere. Coordinates below: "local" = that surface's, with the popup centred at (WINDOW_W/2, WINDOW_H/2).
namespace {
constexpr float SW_BX = WINDOW_W / 2.0f, SW_BY = WINDOW_H / 2.0f;
constexpr int   SW_CROP_X = WINDOW_W / 2 - pull::SETTINGS_WIN_W / 2, SW_CROP_Y = WINDOW_H / 2 - pull::SETTINGS_WIN_H / 2;
}

LRESULT CALLBACK Overlay::SettingsWndProcStatic(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    Overlay* self = nullptr;
    if (msg == WM_NCCREATE) {
        self = reinterpret_cast<Overlay*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)self);
    } else {
        self = reinterpret_cast<Overlay*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self) return self->settingsWndProc(hwnd, msg, wp, lp);
    return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT Overlay::settingsWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
        case WM_LBUTTONDOWN: {
            if (settingsClosing_) return 0;                                         // on its way out
            const float x = (float)(GET_X_LPARAM(lp) + SW_CROP_X), y = (float)(GET_Y_LPARAM(lp) + SW_CROP_Y);
            if (!pull::bubbleBox(SW_BX, SW_BY).contains(x, y)) return 0;           // the soft shadow around it
            if (pull::closeButtonBox(SW_BX, SW_BY).contains(x, y)) { closeSettingsWindow(); return 0; }
            endField();                                                              // typing stops on any click (the field's own click starts it again)
            for (int i = 0; i < pull::settingsPageCount(devMode_); ++i) {           // sidebar: switch section
                if (!pull::sidebarItemBox(SW_BX, SW_BY, i).contains(x, y)) continue;
                if (bubblePage_ != i) { bubblePage_ = i; endHotkeyCapture(); endField(); hkNote_.clear(); hoStep_ = 0; }
                return 0;
            }
            if (bubblePage_ == (int)pull::SettingsPage::General) {
                for (int i = 0; i < pull::GEN_ROWS; ++i) {                          // the whole row is the hit target
                    if (!pull::genRowBox(SW_BX, SW_BY, i).contains(x, y)) continue;
                    bool on = false;
                    if (i == (int)pull::GenRow::DevMode)         { setDevMode(!devMode_); return 0; }     // (it moves its own switch)
                    if (i == (int)pull::GenRow::MacWindows)      { on = !windowchrome_master();   windowchrome_set_master(on); }
                    else if (i == (int)pull::GenRow::MacButtons) { on = !windowchrome_buttons();  windowchrome_set_buttons(on); }
                    else                                         { on = !windowchrome_squircle(); windowchrome_set_squircle(on); }
                    genT_[i].target = on ? 1.0f : 0.0f;                             // persisted + applied by WindowChrome
                    return 0;
                }
                if (pull::genCardBox(SW_BX, SW_BY).contains(x, y)) return 0;       // dead space inside the card
            }
            if (bubblePage_ == (int)pull::SettingsPage::Notch) {
                for (int idx = 0; idx < 2; ++idx) {
                    if (pull::segmentBox(SW_BX, SW_BY, 0, idx).contains(x, y)) {       // shape: applied live, the next frame draws it
                        g_notchIsland = (idx == 1); notchsettings::saveNotchIsland(g_notchIsland);
                        if (mode_ == Mode::Hover && !pendingContent_) {       // the open pill morphs into the other shape's size
                            w_.set(scaledW(hoverW()), 0.30, 0.85); h_.set(hoverH(), 0.30, 0.85);
                        }
                        return 0;
                    }
                    if (pull::segmentBox(SW_BX, SW_BY, 1, idx).contains(x, y)) {       // width: - / + in 5 % steps
                        const int cur = (int)std::lround(g_notchWidthScale * 100.0);
                        const int nxt = std::clamp(cur + (idx == 0 ? -1 : 1) * pull::NOTCH_W_STEP, pull::NOTCH_W_MIN, pull::NOTCH_W_MAX);
                        if (nxt != cur) {
                            if (h_.value() > 1.0 && w_.target() > NOTCH_SLIT_W + 1.0)   // an open notch glides to its new width
                                w_.set(w_.target() * (nxt / (double)cur), 0.30, 0.85);
                            g_notchWidthScale = nxt / 100.0; notchsettings::saveNotchWidthPct(nxt);
                        }
                        return 0;
                    }
                }
                if (pull::mcCardBox(SW_BX, SW_BY).contains(x, y)) return 0;
            }
            if (bubblePage_ == (int)pull::SettingsPage::MissionControl) {
                if (pull::mcRowBox(SW_BX, SW_BY, (int)pull::McRow::Enable).contains(x, y)) {      // the whole row is the hit target
                    const bool on = !missioncontrol_enabled();
                    missioncontrol_set_enabled(on);                 // persists + (un)registers the hotkey / the tray icon
                    mcSwitchT_.target = on ? 1.0f : 0.0f;
                    return 0;
                }
                if (pull::hotkeyButtonBox(SW_BX, SW_BY).contains(x, y) || pull::hotkeyPillBox(SW_BX, SW_BY).contains(x, y)) {
                    if (hkCapturing_ && hkTarget_ == 0) endHotkeyCapture(); else beginHotkeyCapture(0);
                    return 0;
                }
                for (int idx = 0; idx < 2; ++idx) {                                // the two segmented controls
                    if (pull::segmentBox(SW_BX, SW_BY, (int)pull::McRow::Windows, idx).contains(x, y)) { missioncontrol_set_window_visible_only(idx == 0); return 0; }
                    if (pull::segmentBox(SW_BX, SW_BY, (int)pull::McRow::Screens, idx).contains(x, y)) { missioncontrol_set_screen_main_only(idx == 1); return 0; }
                }
                if (pull::mcCardBox(SW_BX, SW_BY).contains(x, y)) return 0;      // dead space inside the card
            }
            if (bubblePage_ == (int)pull::SettingsPage::Developer && devMode_) {
                if (pull::devButtonBox(SW_BX, SW_BY).contains(x, y)) {                              // Link / Unlink / Cancel
                    const claudebackend::State st = claude_.state();
                    if (st == claudebackend::State::Unavailable) return 0;
                    if (st == claudebackend::State::Linking) claude_.cancelLink();
                    else if (claude_.linked()) claude_.unlink();
                    else { claude_.beginLink(); closeSettingsWindow(); }                           // the sign-in window takes the screen: this popup steps aside
                    return 0;
                }
                if (pull::devRowBox(SW_BX, SW_BY, (int)pull::DevRow::Backend).contains(x, y)) {
                    claudeOn_ = !claudeOn_; notchsettings::saveClaudeEnabled(claudeOn_);
                    devT_[0].target = claudeOn_ ? 1.0f : 0.0f;
                    if (claudeOn_) {
                        if (claude_.state() == claudebackend::State::Unavailable) {}                 // nothing can start (the row says why)
                        else if (!claude_.linked()) { claudeSawLinking_ = false; claude_.beginLink(); closeSettingsWindow(); }   // asks for the sign-in straight away
                        else claude_.warm();
                    }
                    return 0;
                }
                if (pull::devRowBox(SW_BX, SW_BY, (int)pull::DevRow::Remember).contains(x, y)) {
                    claudeRemember_ = !claudeRemember_; notchsettings::saveClaudeRemember(claudeRemember_);
                    devT_[1].target = claudeRemember_ ? 1.0f : 0.0f;
                    return 0;
                }
                return 0;
            }
            if (bubblePage_ == (int)pull::SettingsPage::Handoff) {
                if (hoStep_ == 0) {
                    if (pull::hoRowBox(SW_BX, SW_BY, 0).contains(x, y)) {                         // the whole row toggles the pinch
                        handoffPinchOn_ = !handoffPinchOn_; notchsettings::saveHandoffPinch(handoffPinchOn_);
                        hoPinchT_.target = handoffPinchOn_ ? 1.0f : 0.0f;
                        return 0;
                    }
                    if (pull::hoPreviewBox(SW_BX, SW_BY).contains(x, y)) { requestHandoffAnim(true); return 0; }
                    if (pull::hoStartBox(SW_BX, SW_BY).contains(x, y) || pull::hoPromoBox(SW_BX, SW_BY).contains(x, y)) { hoStep_ = 1; return 0; }
                } else {
                    if (pull::hoBackBox(SW_BX, SW_BY).contains(x, y)) { --hoStep_; return 0; }
                    if (pull::hoNextBox(SW_BX, SW_BY).contains(x, y)) { hoStep_ = hoStep_ >= pull::HO_STEPS ? 0 : hoStep_ + 1; return 0; }
                }
                return 0;
            }
            if (bubblePage_ == (int)pull::SettingsPage::Tray) {
                if (pull::trayOpenBox(SW_BX, SW_BY).contains(x, y))   { tray_.openFolder(); return 0; }
                if (pull::trayChangeBox(SW_BX, SW_BY).contains(x, y)) { endHotkeyCapture(); pickTrayFolder(); return 0; }
                if (pull::trayHotkeyButtonBox(SW_BX, SW_BY).contains(x, y) || pull::trayHotkeyPillBox(SW_BX, SW_BY).contains(x, y)) {
                    if (hkCapturing_ && hkTarget_ == 1) endHotkeyCapture(); else beginHotkeyCapture(1);
                    return 0;
                }
                if (pull::trayRowBox(SW_BX, SW_BY, (int)pull::TrayRow::Share).contains(x, y)) {
                    if (connectActive_) setTrayNote(L"Disconnect first"); else setShare(!shareOn_);
                    return 0;
                }
                if (pull::trayAddressFieldBox(SW_BX, SW_BY).contains(x, y)) { beginField(1); return 0; }
                if (pull::trayCodeFieldBox(SW_BX, SW_BY).contains(x, y))    { beginField(2); return 0; }
                if (pull::trayConnectBox(SW_BX, SW_BY).contains(x, y)) {
                    if (connectActive_ && shareClient_.state() != traysync::ClientState::BadCode) disconnectFromTray(); else connectToTray();
                    return 0;
                }
                if (pull::trayCardBox(SW_BX, SW_BY).contains(x, y)) return 0;
            }
            POINT cur; GetCursorPos(&cur);                                          // anywhere else: pick the window up
            settingsGrab_ = { cur.x - settingsPos_.x, cur.y - settingsPos_.y };
            settingsDrag_ = true;
            SetCapture(hwnd);
            return 0;
        }
        case WM_MOUSELEAVE:
            settingsCloseHot_ = false;
            return 0;
        case WM_MOUSEMOVE:
            {   // hover on the red dot (it shows its x), and ask for a WM_MOUSELEAVE so it can stop
                const float hx = (float)(GET_X_LPARAM(lp) + SW_CROP_X), hy = (float)(GET_Y_LPARAM(lp) + SW_CROP_Y);
                settingsCloseHot_ = !settingsClosing_ && pull::closeButtonBox(SW_BX, SW_BY).contains(hx, hy);
                TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd, 0 };
                TrackMouseEvent(&tme);
            }
            if (settingsDrag_) {
                POINT cur; GetCursorPos(&cur);
                // anywhere on any monitor -- just never lose the title strip off the edges of the desktop
                const int vx = GetSystemMetrics(SM_XVIRTUALSCREEN), vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
                const int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN), vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
                settingsPos_.x = std::clamp((int)(cur.x - settingsGrab_.x), vx - pull::SETTINGS_WIN_W + 160, vx + vw - 160);
                settingsPos_.y = std::clamp((int)(cur.y - settingsGrab_.y), vy - (int)pull::SETTINGS_WIN_MARGIN, vy + vh - 90);
                SetWindowPos(hwnd, nullptr, settingsPos_.x, settingsPos_.y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            }
            return 0;
        case WM_LBUTTONUP:
        case WM_CAPTURECHANGED:
            if (settingsDrag_) { settingsDrag_ = false; if (msg == WM_LBUTTONUP && GetCapture() == hwnd) ReleaseCapture(); }
            return 0;
        default: break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void Overlay::openSettingsWindow(int cx, int cy) {
    if (!settingsHwnd_) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = SettingsWndProcStatic;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"NotchSettingsWndClass";
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        RegisterClassExW(&wc);
        settingsHwnd_ = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                                        wc.lpszClassName, L"Notch Settings", WS_POPUP, cx, cy,
                                        pull::SETTINGS_WIN_W, pull::SETTINGS_WIN_H, nullptr, nullptr, wc.hInstance, this);
        if (!settingsHwnd_ || !settingsRenderer_.init(settingsHwnd_)) return;
    }
    settingsPos_ = { cx - pull::SETTINGS_WIN_W / 2, cy - pull::SETTINGS_WIN_H / 2 };   // exactly over the popup that just finished growing
    bubblePage_ = 0; hkNote_.clear(); endHotkeyCapture(); endField(); hoStep_ = 0;
    mcSwitchT_.snap(missioncontrol_enabled() ? 1.0f : 0.0f);
    shareSwitchT_.tune(0.28f, 0.62f); shareSwitchT_.snap(shareOn_ ? 1.0f : 0.0f);
    syncGeneralSwitches();
    settingsHome_ = settingsPos_;
    settingsT_.snap(1.0f); settingsClosing_ = false; settingsCloseHot_ = false;
    settingsOpen_ = true; settingsDrag_ = false;
    renderSettingsWindow(true);                                                          // first frame before it appears
    SetWindowPos(settingsHwnd_, HWND_TOPMOST, settingsPos_.x, settingsPos_.y, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

// Closing keeps the animation the popup always had -- it shrinks back into a circle. If the window is still where it first
// appeared, the notch's own window takes it over and plays the original shrink back up into the pull circle it grew from. If it
// has been moved, it shrinks into a circle in place (the circle it grew from is no longer anywhere near it).
void Overlay::closeSettingsWindow() {
    endHotkeyCapture(); endField();
    settingsDrag_ = false;
    if (GetCapture() == settingsHwnd_) ReleaseCapture();
    if (!settingsOpen_ || settingsClosing_) return;
    if (settingsPos_.x == settingsHome_.x && settingsPos_.y == settingsHome_.y) {
        if (settingsHwnd_) ShowWindow(settingsHwnd_, SW_HIDE);
        settingsOpen_ = false;
        bubbleTile_ = (int)pull::Tile::Settings; bubbleOpen_ = false;
        bubbleT_.snap(1.0f); bubbleT_.target = 0.0f;               // the popup, at full size, now owned by the notch's window ...
        updateClickThrough();                                      // ... which shrinks it back to the circle
    } else {
        settingsClosing_ = true;
        settingsT_.target = 0.0f;
    }
}

void Overlay::renderSettingsWindow(bool force) {
    if (!settingsOpen_ || !settingsHwnd_) return;
    const std::wstring hkText = notchsettings::hotkeyText(missioncontrol_hotkey_mods(), missioncontrol_hotkey_vk());
    const float t = settingsT_.pos;
    const std::wstring sig = std::to_wstring((int)std::lround(mcSwitchT_.pos * 1000.0f)) + L"|" + std::to_wstring((int)std::lround(t * 1000.0f)) +
                             (settingsCloseHot_ ? L"h|" : L"-|") + std::to_wstring(bubblePage_) + L"|" +
                             (hkCapturing_ ? L"1" : L"0") + L"|" + hkNote_ + L"|" + hkText + L"|" +
                             (missioncontrol_window_visible_only() ? L"v" : L"a") + (missioncontrol_screen_main_only() ? L"m" : L"a") +
                             std::to_wstring(GetSystemMetrics(SM_CMONITORS)) + L"|" + traySigText() + L"|" +
                             std::to_wstring((int)std::lround(genT_[0].pos * 1000.0f)) + L"," + std::to_wstring((int)std::lround(genT_[1].pos * 1000.0f)) + L"," +
                             std::to_wstring((int)std::lround(genT_[2].pos * 1000.0f)) + L"," + std::to_wstring((int)std::lround(genT_[3].pos * 1000.0f)) + L"|" +
                             std::to_wstring((int)std::lround(g_notchWidthScale * 100.0)) + (g_notchIsland ? L"I" : L"N") + std::to_wstring(hoStep_) + (airplay_.active() ? L"c" : L"w") +
                             std::to_wstring((int)std::lround(hoPinchT_.pos * 1000.0f)) + L"|" + (devMode_ ? L"D" : L"-") +
                             std::to_wstring((int)std::lround(devT_[0].pos * 1000.0f)) + L"," + std::to_wstring((int)std::lround(devT_[1].pos * 1000.0f)) + L"," +
                             std::to_wstring((int)claude_.state()) + L"," + claude_.statusText();
    if (!force && sig == settingsSig_) return;
    settingsSig_ = sig;

    FrameParams fp;                                           // everything left at zero: Renderer draws only the popup
    PullFrame pf;
    pf.bubble = true; pf.bubbleOnly = true; pf.bubbleT = t; pf.bubbleTile = (int)pull::Tile::Settings; pf.closeHot = settingsCloseHot_;
    pf.mcSwitch = mcSwitchT_.pos; pf.settingsPage = bubblePage_; pf.hkCapturing = hkCapturing_; pf.hkNote = hkNote_; pf.hkText = hkText;
    fillDevPage(pf);
    pf.mcWinVisible = missioncontrol_window_visible_only(); pf.mcScreenMain = missioncontrol_screen_main_only(); pf.monitors = GetSystemMetrics(SM_CMONITORS);
    fillTrayPage(pf);
    pf.hoPinch = hoPinchT_.pos; pf.hoStep = hoStep_; pf.hoConnected = airplay_.active(); pf.hoName = AIRPLAY_NAME;
    pf.bFromX = pf.bCx = SW_BX; pf.bFromY = pf.bCy = SW_BY;
    pf.bFromW = 68.0f; pf.bFromH = 68.0f; pf.bFromR = 34.0f;   // the circle it shrinks into when it closes
    fp.pull = pf;
    settingsRenderer_.render(fp);

    SIZE sz{ pull::SETTINGS_WIN_W, pull::SETTINGS_WIN_H };
    POINT src{ SW_CROP_X, SW_CROP_Y }, dst = settingsPos_;
    BLENDFUNCTION blend{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    UpdateLayeredWindow(settingsHwnd_, nullptr, &dst, &sz, settingsRenderer_.memDC(), &src, 0, &blend, ULW_ALPHA);
}

RECT Overlay::settingsBubbleRectScreen() const {
    const int m = (int)pull::SETTINGS_WIN_MARGIN;
    return { settingsPos_.x + m, settingsPos_.y + m, settingsPos_.x + pull::SETTINGS_WIN_W - m, settingsPos_.y + pull::SETTINGS_WIN_H - m };
}

bool Overlay::escForSettings() {
    if (fieldFocus_ != 0) { endField(); hkEscGraceUntil_ = nowSec() + 0.4; return true; }      // Esc while typing an address: just stop typing
    if (hkCapturing_) { endHotkeyCapture(); hkEscGraceUntil_ = nowSec() + 0.4; return true; }   // Esc while recording: just stop recording
    if (nowSec() < hkEscGraceUntil_) return true;                                              // ... that Esc was already used up
    if (!settingsOpen_) return false;
    POINT pt; GetCursorPos(&pt);
    const RECT r = settingsBubbleRectScreen();
    if (!PtInRect(&r, pt)) return false;                      // Esc elsewhere on the desktop is not for the popup
    closeSettingsWindow();
    return true;
}

void Overlay::handleClick(POINT screenPt) {
    lbuttonDownTime_ = nowSec();
    if (callPillOn_ && claude_.inCall() && (mode_ == Mode::Hover || mode_ == Mode::Pending) && pendingContent_ && *pendingContent_ == L"voicecall") {
        RECT wr; GetWindowRect(hwnd_, &wr);
        const float cx = (float)(screenPt.x - wr.left), cy = (float)(screenPt.y - wr.top);
        const callpill::Geom g = callGeomNow();
        if (g.expanded && g.hang.contains(cx, cy)) { claude_.endCall(); callStatus_ = L"ending"; return; }
        if (g.expanded && g.mute.contains(cx, cy)) { callMuted_ = !callMuted_; claude_.muteCall(callMuted_); return; }
        return;                                            // the rest of the pill does nothing during a call (no typing box, no player)
    }
    if (mode_ == Mode::Notify && cardOpen_) { onSuggestClick(screenPt, false); return; }
    if (mode_ == Mode::Notify) {
        RECT hit = hoverHitRectScreen();
        if (g_listOpen) {
            // Expanded list: a row opens that notification's chat/app, "Clear" empties the list; the
            // gaps do nothing (Esc or a click elsewhere closes it, see interruptOverlay).
            RECT wr; GetWindowRect(hwnd_, &wr);
            const float cx = (float)(screenPt.x - wr.left), cy = (float)(screenPt.y - wr.top);
            const float w = (float)w_.value();
            const int rows = unread::visibleRows((int)g_unread.size(), listMaxH());
            const unread::ListGeom geo = unread::list(WINDOW_W / 2.0f - w / 2.0f, WINDOW_W / 2.0f + w / 2.0f, 0.0f, rows);
            if (geo.clear.contains(cx, cy)) {
                g_unread.clear();
                endNotification();
            } else {
                for (int i = 0; i < geo.rows; ++i) {
                    if (!geo.row[i].contains(cx, cy)) continue;
                    const unread::Entry e = g_unread.items()[(size_t)i];   // copy: removal invalidates the reference
                    if (auto ev = eventOf(e)) NotificationMonitor::activate(*ev);
                    g_unread.removeSeq(e.seq);
                    endNotification();
                    break;
                }
            }
            return;
        }
        if (curNotif_ && PtInRect(&hit, screenPt)) {
            NotificationMonitor::activate(*curNotif_);            // open that chat / app
            g_unread.removeData(curNotif_.get());                 // opened = read
            if (suggestOn())
                for (const auto& it : suggest_.pending(nowSec()))
                    if (it->source.get() == curNotif_.get()) suggest_.remove(it);
        }
        endNotification();
        return;
    }
    if (mode_ == Mode::Hover) {
        RECT wr; GetWindowRect(hwnd_, &wr);
        POINT client{ screenPt.x - wr.left, screenPt.y - wr.top };

        // The sparkle (right of the unread chip): everything the brain has waiting.
        if (suggestOn() && !pendingContent_ && sparkCount_ > 0) {
            const float x0p = WINDOW_W / 2.0f - (float)w_.value() / 2.0f;
            if (sg::spark(x0p, (float)h_.value()).hit.contains((float)client.x, (float)client.y)) { openSuggestHub(); return; }
        }

        // The unread chip (icons + "+N") sits at the pill's left; a click on it opens the list.
        if (!g_unread.empty() && !pendingContent_) {
            const float x0p = WINDOW_W / 2.0f - (float)w_.value() / 2.0f;
            const unread::ChipGeom cg = unread::chip(x0p, (float)h_.value(), std::min(g_unread.groupCount(), unread::MAX_ICONS),
                                                     (int)unread::countLabel(g_unread.size()).size());
            if (cg.hit.contains((float)client.x, (float)client.y)) {
                const double now = nowSec();
                g_listOpen = true;
                g_listCount = g_unread.size();
                g_rowText.clear();
                notifQueue_.clear();                              // anything queued is already in the list
                curNotif_.reset();
                inspectUntil_ = 0.0; hoverGraceUntil_ = 0.0;
                mode_ = Mode::Notify;
                notifShownAt_ = now;
                notifExpanded_ = true;
                notifDeadline_ = now + unread::LIST_OPEN_SECONDS;   // cursor resting on it keeps it open (pumpNotifications)
                animateSize(NOTIF_W, unread::listHeight((int)g_unread.size(), listMaxH()));
                animateR(NOTIF_R);
                cr_.set(0); cg_.set(0); cb_.set(0);
                animateContent(true);
                updateClickThrough();
                return;
            }
        }

        int badgeCount = (int)tray_.files().size();
        if (badgeCount > 0) {
            RECT badgeZone{ WINDOW_W / 2 + (int)(w_.value() / 2) - TRAY_BADGE_ZONE_W, 0,
                            WINDOW_W / 2 + (int)(w_.value() / 2), (int)h_.value() + 16 };
            if (PtInRect(&badgeZone, client)) { enterTray(); return; }
        }
        if (terminal_.isDocked() && std::abs(client.x - WINDOW_W / 2) <= 22 && client.y <= (int)h_.value() + 8) {   // click the orb in the notch: the chat opens from it
            terminal_.openFromNotch();
            enterIdle();
            return;
        }
        // matches the left-edge click zone (x0 + PADDING), not the
        // right edge -- see Python's _point_in_hint_zone, which measures
        // from x0, not x1
        RECT hintZone{ WINDOW_W / 2 - (int)(w_.value() / 2), 0,
                       WINDOW_W / 2 - (int)(w_.value() / 2) + HINT_ZONE_W, (int)h_.value() + 16 };
        if (PtInRect(&hintZone, client)) { enterActive(); return; }

        // Clicking anywhere on the pill body opens the player if either the
        // key-3 "music" test content is showing, or something is actually
        // playing system-wide (the persistent mini-visualizer case) --
        // matches Python's `current_content == "music" or
        // now_playing_snapshot.get("playing")` gate, not just the test state.
        bool showingMusicTest = pendingContent_ && *pendingContent_ == L"music";
        bool somethingPlaying = nowPlaying().playing;
        RECT hoverRect = hoverHitRectScreen();
        if ((showingMusicTest || somethingPlaying) && PtInRect(&hoverRect, screenPt)) {
            enterPlayer();
            return;
        }
        enterActive();
        return;
    }
    if (mode_ == Mode::Tray) {
        auto rects = chipRectsLogical();
        RECT wr; GetWindowRect(hwnd_, &wr);
        POINT client{ screenPt.x - wr.left, screenPt.y - wr.top };
        bool hitChip = false;
        SHORT ctrlDown = GetKeyState(VK_CONTROL);
        for (size_t i = 0; i < rects.size(); ++i) {
            if (PtInRect(&rects[i], client)) {
                hitChip = true;
                tray_.toggleSelect((int)i, (ctrlDown & 0x8000) != 0);
                pressedChipIndex_ = (int)i;
                pressedChipOrigin_ = screenPt;
                // click-to-copy: put this chip on the OS clipboard immediately,
                // same as the Python build's "click a chip" behavior
                break;
            }
        }
        if (!hitChip) {
            tray_.clearSelection();
            rubberBanding_ = true;
            rubberOrigin_ = screenPt;
        }
        return;
    }
    if (mode_ == Mode::Player) {
        RECT wr; GetWindowRect(hwnd_, &wr);
        POINT client{ screenPt.x - wr.left, screenPt.y - wr.top };

        // mirrors Renderer::drawPlayer's layout math exactly -- x0/x1/y0
        // here must describe the same box that function was given
        float cxp = WINDOW_W / 2.0f;
        float w = (float)w_.value();
        float x0 = cxp - w / 2.0f, x1 = cxp + w / 2.0f;
        float px = x0 + PLAYER_PAD;
        float barY = (float)PLAYER_PAD + PLAYER_ART + 30.0f; // y0 == 0
        float barX0 = px, barX1 = x1 - PLAYER_PAD;
        float cy = barY + 34.0f;
        float cx = (barX0 + barX1) / 2.0f;
        float gapPx = (float)PLAYER_ICON_GAP;

        auto isNear = [&](float cxHit, float cyHit, float r) {
            float dx = (float)client.x - cxHit, dy = (float)client.y - cyHit;
            return dx * dx + dy * dy <= r * r;
        };

        RECT barHit{ (LONG)barX0, (LONG)(barY - PLAYER_PROGRESS_HIT_PAD),
                     (LONG)barX1, (LONG)(barY + PLAYER_PROGRESS_H + PLAYER_PROGRESS_HIT_PAD) };
        if (PtInRect(&barHit, client)) {
            // start a live drag, matching Python's _scrubbing/_scrub_frac:
            // seek immediately for responsiveness, but keep tracking the
            // cursor via onMouseMove until button-up so the bar visually
            // follows the drag instead of only updating on release.
            scrubbing_ = !airplay_.active();
            float span = std::max(1.0f, barX1 - barX0);
            scrubFrac_ = std::clamp(((float)client.x - barX0) / span, 0.0f, 1.0f);
            auto snap = nowPlaying();
            if (snap.duration > 0 && !airplay_.active()) {
                double target = scrubFrac_ * snap.duration;
                media_.seek(target);
                localSeekOverride_ = target;
                localSeekActionTime_ = nowSec();
            }
            playerCollapseDeadline_ = nowSec() + PLAYER_LINGER_SECONDS;
            return;
        }

        if (isNear(cx - gapPx - 4.0f, cy, PLAYER_ICON_HIT_R)) {
            if (!airplay_.active()) media_.skipPrevious();
            playerCollapseDeadline_ = nowSec() + PLAYER_LINGER_SECONDS;
            return;
        }
        if (isNear(cx, cy, PLAYER_ICON_HIT_R)) {
            bool wasPlaying = localPlayingOverride_.value_or(nowPlaying().playing);
            if (!airplay_.active()) {
                localPlayingOverride_ = !wasPlaying;
                localPlayingActionTime_ = nowSec();
                media_.togglePlayPause();
            }
            playerCollapseDeadline_ = nowSec() + PLAYER_LINGER_SECONDS;
            return;
        }
        if (isNear(cx + gapPx + 4.0f, cy, PLAYER_ICON_HIT_R)) {
            if (!airplay_.active()) media_.skipNext();
            playerCollapseDeadline_ = nowSec() + PLAYER_LINGER_SECONDS;
            return;
        }
    }
}

void Overlay::onLButtonUp(POINT screenPt) {
    (void)screenPt;
    if (pull_.pressed()) finishPull();
    lbuttonDownTime_ = -1.0;
    pressedChipIndex_ = -1;
    if (rubberBanding_) {
        rubberBanding_ = false;
        rubberRectLogical_.reset();
    }
    if (scrubbing_) {
        scrubbing_ = false;
        auto snap = nowPlaying();
        if (snap.duration > 0 && !airplay_.active()) {
            double target = scrubFrac_ * snap.duration;
            media_.seek(target);
            localSeekOverride_ = target;
            localSeekActionTime_ = nowSec();
        }
    }
}

void Overlay::onRButtonDown(POINT screenPt) {
    if (mode_ == Mode::Mirror) { mirrorHidden_ = true; mirrorPress_ = mirrorResize_ = false; enterIdle(); return; }   // closes the picture; the phone keeps mirroring
    if (mode_ == Mode::Notify && cardOpen_) onSuggestClick(screenPt, true);
}

// ---- suggestions ---------------------------------------------------------------------------------------
// Interruption tiers (decided by the brain's gate, see Brain.h):
//   Pop    -> the card slides out (a reply it is sure about, a one-time code ...), 9 s, paused while the cursor is on it
//   Pulse  -> a small pill with one word ("Reply", "Done"); click it for the card
//   Silent -> nothing moves; the sparkle in the hover pill counts it and opens the card
// Esc / a click elsewhere closes the card; whatever it showed and nobody touched counts as a soft "no".
SuggestContext Overlay::suggestCtx() const {
    SuggestContext c;
    c.now = nowSec();
    c.notchBusy = mode_ != Mode::Idle || blinds_ != Blinds::None || curNotif_ != nullptr;
    return c;
}

std::vector<sg::RowSpec> Overlay::suggestSpecs() {
    std::vector<sg::RowSpec> out;
    for (const auto& it : cardItems_) {
        CardText& ct = cardText_[it->id];
        if (ct.chipW.size() != it->chips.size()) {
            ct.chipW.clear();
            for (const auto& ch : it->chips) ct.chipW.push_back(renderer_.measureChip(ch.label));
            ct.width = 0.0f;                                         // the text columns depend on the chips: cut again
        }
        sg::RowSpec s;
        s.stacked = sg::stackedKind(it->kind);
        s.chipTextW = ct.chipW;
        out.push_back(std::move(s));
    }
    return out;
}

void Overlay::showSuggestCard(std::vector<std::shared_ptr<sg::Item>> items, bool peek) {
    if (items.empty()) return;
    ensureShown();
    if (h_.value() < 1.0) w_.snap(NOTCH_SLIT_W);
    if ((int)items.size() > sg::MAX_ROWS) items.resize((size_t)sg::MAX_ROWS);
    g_listOpen = false;
    curNotif_.reset();
    cardItems_ = std::move(items);
    cardText_.clear(); cardWhy_.clear();
    cardOpen_ = true;
    cardPeek_ = peek;
    inspectUntil_ = 0.0; hoverGraceUntil_ = 0.0;

    const double now = nowSec();
    mode_ = Mode::Notify;
    notifShownAt_ = now;
    notifExpanded_ = true;                   // (the "widen after the picture" step is the popup's, not ours)
    cr_.set(0); cg_.set(0); cb_.set(0);
    if (peek) {
        notifDeadline_ = now + SUGGEST_PEEK_SECONDS;
        animateSize(sg::PEEK_W, sg::PEEK_H); animateR(sg::PEEK_H / 2.0);
    } else {
        notifDeadline_ = now + SUGGEST_CARD_SECONDS;
        const auto specs = suggestSpecs();
        while (cardItems_.size() > 1 && sg::rowsThatFit(specs, listMaxH()) < (int)cardItems_.size()) cardItems_.pop_back();
        animateSize(NOTIF_W, sg::cardHeight(suggestSpecs(), listMaxH())); animateR(NOTIF_R);
    }
    animateContent(true);
    updateClickThrough();
}

void Overlay::openSuggestHub() {
    auto items = suggest_.pending(nowSec());
    if (items.empty()) return;
    showSuggestCard(std::move(items), false);
    notifDeadline_ = nowSec() + SUGGEST_HUB_SECONDS;   // cursor resting on it keeps it open (pumpNotifications)
}

void Overlay::relayoutSuggestCard() {
    if (cardItems_.empty() || cardPeek_) return;
    animateH(sg::cardHeight(suggestSpecs(), listMaxH()));
}

void Overlay::endSuggest() {
    if (!cardOpen_) return;
    for (const auto& it : cardItems_) suggest_.ignored(it);        // shown and left alone (no-op for anything accepted / dismissed)
    cardItems_.clear();
    cardText_.clear(); cardWhy_.clear();
    cardOpen_ = cardPeek_ = false;
}

// Keeps the brain's sensors turning (foreground app, clipboard counter, Downloads, now playing) at ~8 Hz: all cheap and
// event-driven underneath. New suggestions come back as decisions.
void Overlay::pumpSuggestions() {
    if (cardOpen_ && mode_ != Mode::Notify) endSuggest();   // something else took the notch (Alt+L, Esc ...): the card is gone
    if (!suggestOn()) {
        sparkCount_ = 0;
        if (cardOpen_ && mode_ == Mode::Notify) endNotification();
        return;
    }
    const double now = nowSec();
    if (now >= suggestNextPoll_) {
        suggestNextPoll_ = now + 0.12;
        const SuggestContext ctx = suggestCtx();
        std::vector<SuggestDecision> out;
        suggest_.tick(ctx, out);
        const NowPlayingSnapshot snap = nowPlaying();
        double pos = snap.position;
        if (snap.playing && snap.position_ts > 0.0) pos += std::max(0.0, now - snap.position_ts);   // the snapshot is a few hundred ms old
        if (snap.duration > 0.0) pos = std::min(pos, snap.duration);
        suggest_.onMedia(snap.title, snap.artist, snap.playing, pos, snap.duration, ctx, out);
        handleSuggestions(out);

        const size_t n = suggest_.pending(now).size();
        if (n > sparkCount_) sparkPulseAt_ = now;                    // something new arrived: the sparkle pops
        sparkCount_ = n;
    }

    // Keep an open card in step with the engine: drop what expired or was resolved, follow the row count.
    if (mode_ == Mode::Notify && cardOpen_) {
        const size_t before = cardItems_.size();
        cardItems_.erase(std::remove_if(cardItems_.begin(), cardItems_.end(),
                                        [&](const std::shared_ptr<sg::Item>& it) { return it->resolved || now >= it->expires; }),
                         cardItems_.end());
        if (cardItems_.empty()) { endNotification(); return; }
        if (cardItems_.size() != before) relayoutSuggestCard();
    }
}

void Overlay::handleSuggestions(std::vector<SuggestDecision>& ds) {
    for (const auto& d : ds) {
        if (!d.item) continue;
        if (mode_ != Mode::Idle || blinds_ != Blinds::None || cardOpen_) continue;   // the notch is busy: it waits in the hub
        if (d.tier == brain::Tier::Pop) {
            suggest_.markShown(d.item, brain::Tier::Pop);
            showSuggestCard({ d.item }, false);
        } else if (d.tier == brain::Tier::Pulse) {
            suggest_.markShown(d.item, brain::Tier::Pulse);
            showSuggestCard({ d.item }, true);
        }
    }
}

SuggestView Overlay::buildSuggestView(const POINT* cursorClient) {
    SuggestView v;
    v.maxH = listMaxH();
    if (cardItems_.empty()) return v;

    if (cardPeek_) {
        v.peek = true;
        v.peekKind = cardItems_.front()->kind;
        v.peekText = sg::peekWord(v.peekKind);
        v.peekMore = cardItems_.size() > 1 ? 1.0f : 0.0f;
        return v;
    }

    v.specs = suggestSpecs();
    const float cx = WINDOW_W / 2.0f;
    const float x0 = cx - (float)w_.value() / 2.0f, x1 = cx + (float)w_.value() / 2.0f;
    const sg::CardGeom geo = sg::layout(x0, x1, v.specs, v.maxH);
    // text is cut for the width the card will settle at, not the mid-spring one (so it doesn't re-cut every frame)
    const float tx0 = cx - (float)w_.target() / 2.0f, tx1 = cx + (float)w_.target() / 2.0f;
    const sg::CardGeom settled = sg::layout(tx0, tx1, v.specs, v.maxH);

    for (int i = 0; i < geo.shown && i < (int)cardItems_.size(); ++i) {
        const std::shared_ptr<sg::Item>& it = cardItems_[(size_t)i];
        const sg::RowGeom& rg = geo.rows[(size_t)i];
        const float textW = sg::textWidthOf(settled.rows[(size_t)i]);
        CardText& ct = cardText_[it->id];
        if (std::fabs(ct.width - textW) > 0.5f) {
            ct.width = textW;
            ct.title = renderer_.fitNotifText(capChars(it->title), true, textW);
            ct.sub = renderer_.fitNotifText(capChars(it->subtitle), false, textW);
            for (uint64_t k = 0; k < 8; ++k) cardWhy_.erase(it->id * 16 + k);
        }

        SuggestRowView r;
        r.kind = it->kind;
        r.glyph = sg::glyphOf(it->kind);
        if (auto ev = std::static_pointer_cast<NotifEvent>(it->source)) { r.avatar = ev->avatar; r.appIcon = ev->appIcon; }
        r.initial = initialOf(it->title, it->appName);
        r.color = paletteColor(it->title.empty() ? it->appName : it->title);
        r.title = ct.title;
        r.subtitle = ct.sub;

        int hotChip = -1;
        for (size_t k = 0; k < it->chips.size(); ++k) {
            SuggestChipView cv;
            cv.label = it->chips[k].label;
            cv.hot = cursorClient && k < rg.chips.size() && rg.chips[k].contains((float)cursorClient->x, (float)cursorClient->y);
            if (cv.hot) hotChip = (int)k;
            r.chips.push_back(std::move(cv));
        }
        r.hotHead = cursorClient && hotChip < 0 && rg.head.contains((float)cursorClient->x, (float)cursorClient->y);

        // "why this?": while the cursor is on a chip, the detail line explains it (trust is what makes people keep this on)
        if (hotChip >= 0 && !it->chips[(size_t)hotChip].why.empty()) {
            const uint64_t key = it->id * 16 + (uint64_t)hotChip;
            auto w = cardWhy_.find(key);
            if (w == cardWhy_.end()) w = cardWhy_.emplace(key, renderer_.fitNotifText(capChars(it->chips[(size_t)hotChip].why), false, textW)).first;
            r.subtitle = w->second;
        }
        v.rows.push_back(std::move(r));
    }
    return v;
}

// Left click: a chip performs its action, the avatar/text opens the chat it came from. Right click: "not like this".
bool Overlay::onSuggestClick(POINT screenPt, bool rightClick) {
    if (!cardOpen_ || cardItems_.empty()) return false;
    RECT wr; GetWindowRect(hwnd_, &wr);
    const float px = (float)(screenPt.x - wr.left), py = (float)(screenPt.y - wr.top);
    const double now = nowSec();

    if (cardPeek_) {                                           // the small pill: a click opens the card with everything waiting
        if (rightClick) {                                      // right-click on the pill: not now
            const auto it = cardItems_.front();
            suggest_.dismiss(it);
            endNotification();
            return true;
        }
        auto items = suggest_.pending(now);
        const auto lead = cardItems_.front();
        items.erase(std::remove(items.begin(), items.end(), lead), items.end());
        items.insert(items.begin(), lead);
        showSuggestCard(std::move(items), false);
        notifDeadline_ = now + SUGGEST_CARD_SECONDS;
        return true;
    }

    const auto specs = suggestSpecs();
    const float cx = WINDOW_W / 2.0f, w = (float)w_.value();
    const sg::CardGeom geo = sg::layout(cx - w / 2.0f, cx + w / 2.0f, specs, listMaxH());

    for (int i = 0; i < geo.shown && i < (int)cardItems_.size(); ++i) {
        const sg::RowGeom& rg = geo.rows[(size_t)i];
        if (!rg.row.contains(px, py)) continue;
        const std::shared_ptr<sg::Item> item = cardItems_[(size_t)i];       // copy: the list changes below

        auto drop = [&]() {                                                  // this row is done: close the card when it was the last
            cardItems_.erase(std::remove(cardItems_.begin(), cardItems_.end(), item), cardItems_.end());
            cardText_.erase(item->id);
            if (cardItems_.empty()) endNotification(); else { relayoutSuggestCard(); notifDeadline_ = now + SUGGEST_CARD_SECONDS; }
        };

        if (rightClick) { suggest_.dismiss(item); drop(); return true; }

        for (size_t k = 0; k < rg.chips.size() && k < item->chips.size(); ++k) {
            if (!rg.chips[k].contains(px, py)) continue;
            const SuggestResult res = suggest_.accept(item, k, suggestCtx());
            if (res == SuggestResult::NeedPlay) {                            // "play it again?": rewind and play
                if (!airplay_.active()) {
                    const NowPlayingSnapshot snap = nowPlaying();
                    media_.seek(0.0);
                    if (!snap.playing) media_.togglePlayPause();
                    localPlayingOverride_ = true;
                    localPlayingActionTime_ = now;
                }
            }
            drop();
            if (res == SuggestResult::Copied) showReply(L"Copied \u2713");   // the only action with nothing else to see
            else if (res == SuggestResult::Failed) showReply(L"\u26A0 Couldn't do that.");
            return true;
        }
        if (rg.head.contains(px, py) && (item->kind == sg::Kind::Reply || item->kind == sg::Kind::Code)) {
            if (auto ev = std::static_pointer_cast<NotifEvent>(item->source)) {
                NotificationMonitor::activate(*ev);                          // open that chat
                g_unread.removeData(ev.get());
            }
            suggest_.remove(item);
            drop();
        }
        return true;                                                         // the gaps do nothing
    }
    return true;
}

// Local text-box commands for the brain: what it does, what it knows, and how to make it forget.
bool Overlay::runSuggestCommand(const std::wstring& text) {
    std::wstring t = text;
    std::transform(t.begin(), t.end(), t.begin(), [](wchar_t c) { return (wchar_t)towlower(c); });
    auto say = [&](const std::wstring& msg) { deactivateTyping(true); showReply(msg); return true; };

    if (t == L"suggestions off") { suggest_.setEnabled(false); return say(L"Suggestions are off."); }
    if (t == L"suggestions autosend on")  { suggest_.setAutoSend(true);  return say(L"Clicking a reply now sends it."); }
    if (t == L"suggestions autosend off") { suggest_.setAutoSend(false); return say(L"Clicking a reply only pastes it."); }
    if (t == L"suggestions on")  { suggest_.setEnabled(true);  return say(L"Suggestions are on."); }
    if (t == L"what do you know" || t == L"suggestions status") return say(suggest_.status());
    if (t == L"show remembered replies" || t == L"list remembered replies" || t == L"show saved replies") {
        const auto examples = suggest_.rememberedReplyExamples();
        if (examples.empty()) return say(L"No replies are saved yet.");
        std::wstring msg = L"Saved reply examples (incoming messages are hidden):";
        const size_t limit = 8;
        for (size_t i = 0; i < examples.size() && i < limit; ++i) {
            msg += L"\n\u2022 " + examples[i].first + L": \u201c" + examples[i].second + L"\u201d";
        }
        if (examples.size() > limit) msg += L"\n\u2026 and " + std::to_wstring(examples.size() - limit) + L" more.";
        return say(msg);
    }
    if (t == L"forget everything") { suggest_.forgetEverything(); return say(L"Forgot everything it had learned."); }
    if (t.rfind(L"forget ", 0) == 0) {
        std::wstring name = text.substr(7);
        const size_t a = name.find_first_not_of(L" \t"), b = name.find_last_not_of(L" \t");
        name = a == std::wstring::npos ? L"" : name.substr(a, b - a + 1);
        if (name.empty()) return false;
        const size_t n = suggest_.forgetContact(name);
        return say(n ? L"Forgot " + std::to_wstring(n) + L" replies to " + name + L"." : L"It doesn't remember anything about " + name + L".");
    }
    if (t == L"suggestions eager on")  { suggest_.setEager(true);  return say(L"Eager mode on: relaxed thresholds and cooldowns until you turn it off or restart."); }
    if (t == L"suggestions eager off") { suggest_.setEager(false); return say(L"Eager mode off."); }
    if (t == L"test suggestion" || t == L"suggestion test") {      // the real brain's best guesses right now, thresholds and gate ignored
        deactivateTyping(true);
        std::wstring none;
        auto items = suggest_.forceSuggest(suggestCtx(), none);
        if (items.empty()) showReply(L"Nothing to suggest yet: " + (none.empty() ? std::wstring(L"it has learned nothing so far") : none) + L".");
        else showSuggestCard(std::move(items), false);
        return true;
    }
    if (t.rfind(L"test reply", 0) == 0) {                          // test reply <message>   |   test reply as <contact>: <message>
        std::wstring rest = text.size() > 10 ? text.substr(10) : L"";
        const size_t a = rest.find_first_not_of(L" \t");
        rest = a == std::wstring::npos ? L"" : rest.substr(a);
        std::wstring contact = L"test";
        if (rest.size() > 3 && towlower(rest[0]) == L'a' && towlower(rest[1]) == L's' && rest[2] == L' ') {
            const size_t colon = rest.find(L':');
            if (colon != std::wstring::npos) {
                contact = rest.substr(3, colon - 3);
                const size_t c0 = contact.find_first_not_of(L" \t"), c1 = contact.find_last_not_of(L" \t");
                contact = c0 == std::wstring::npos ? L"test" : contact.substr(c0, c1 - c0 + 1);
                rest = rest.substr(colon + 1);
                const size_t r0 = rest.find_first_not_of(L" \t");
                rest = r0 == std::wstring::npos ? L"" : rest.substr(r0);
            }
        }
        if (rest.empty()) return say(L"Usage: test reply <message>   or   test reply as <contact>: <message>");
        deactivateTyping(true);
        std::wstring none;
        auto items = suggest_.testReply(contact, rest, suggestCtx(), none);
        if (items.empty()) showReply(L"No reply to suggest: " + none + L".");
        else showSuggestCard(std::move(items), false);
        return true;
    }
    return false;
}

void Overlay::onKeyDown(WPARAM key) {
    if (mode_ == Mode::Active) {
        if (key == VK_ESCAPE) { interruptOverlay(); }
        else if (key == VK_RETURN) { sendActiveText(); }
        else if (key == VK_BACK) {
            if (!inputText_.empty()) inputText_.pop_back();
            recalcActiveHeight();
            activeDeadline_ = nowSec() + ACTIVE_IDLE_SECONDS;
        }
        return;
    }
    if (key == VK_ESCAPE) {
        if (mode_ == Mode::Player || mode_ == Mode::Tray || mode_ == Mode::Reply || mode_ == Mode::Pending || mode_ == Mode::Notify || mode_ == Mode::Mirror)
            interruptOverlay();
        else
            DestroyWindow(hwnd_);
        return;
    }
    if (key == 'D') { debug_ = !debug_; return; }
    if (key >= '1' && key <= '4') { setState(key - '1'); return; }
    if (mode_ == Mode::Tray && key == VK_DELETE) {
        tray_.deleteSelected();
    }
}

void Overlay::onChar(wchar_t ch) {
    if (mode_ != Mode::Active) return;
    if (ch < 32 || ch == 127) return; // control keys are handled in onKeyDown
    inputText_ += ch;
    recalcActiveHeight();
    activeDeadline_ = nowSec() + ACTIVE_IDLE_SECONDS;
}

// ---------------------------------------------------------------------
void Overlay::pollHotkeysAndClipboard() {
    // Alt+L: open the chat from anywhere, a keyboard alternative to
    // clicking the hint icon. Edge-triggered (fires once per press).
    //
    // The "Alt gets stuck down forever" bug: it happens when a hotkey
    // handler steals the foreground window (SetForegroundWindow, which
    // enterActive() does) while Alt is still physically held. Windows ties
    // Alt's key-up to system/menu handling (WM_SYSKEYUP), and when the
    // foreground window changes mid-press, that key-up sometimes never
    // reaches anyone -- so the OS keeps reporting Alt as held to every app
    // until the user taps Alt again by hand. Polling alone doesn't avoid
    // this, so once the hotkey actually fires, synthesize the Alt key-up
    // ourselves right after stealing focus instead of hoping the real one
    // arrives (matches the Python original).
    bool altDown = (GetAsyncKeyState(VK_MENU) & 0x8000) != 0;
    bool lDown = (GetAsyncKeyState('L') & 0x8000) != 0;
    bool altLNow = altDown && lDown; // (kept for reference; the trigger below uses L's own edge)
    // Fire from any mode except Active itself -- previously gated to
    // Idle/Hover only, which is why re-pressing Alt+L did nothing once a
    // response was in flight (Pending), a reply was showing (Reply), or
    // the tray/player card was open. Re-firing while already Active is
    // still excluded so it doesn't nuke text the user is mid-typing.
    {   // Alt+K: start / hang up the Claude call from anywhere (edge-triggered; polled, so the key itself still reaches the foreground app)
        const bool kDown = altDown && !(GetAsyncKeyState(VK_SHIFT) & 0x8000) && !(GetAsyncKeyState(VK_CONTROL) & 0x8000) && (GetAsyncKeyState('K') & 0x8000) != 0;
        if (kDown && !callHkWasDown_) {
            std::wstring ans;
            if (callPillOn_ || claude_.inCall()) callCommand(L"hang up", ans);
            else { callCommand(L"call claude", ans); if (ans != L"Calling Claude\u2026" && mode_ != Mode::Active) showReply(ans); }
        }
        callHkWasDown_ = kDown;
    }
    if (trayToggleRequested_) { trayToggleRequested_ = false; toggleTrayFromHotkey(); }
    bool fireHotkey = hotkeyRequested_ || (altDown && lDown && !hotkeyAltLWasDown_);
    hotkeyRequested_ = false;
    if (fireHotkey && mode_ != Mode::Active && blinds_ == Blinds::None) {
        // clear transient drag/scrub state from whatever was open so
        // jumping straight into Active doesn't leave it dangling
        if (mode_ == Mode::Tray) {
            rubberBanding_ = false;
            rubberRectLogical_.reset();
            pressedChipIndex_ = -1;
        }
        if (mode_ == Mode::Player) scrubbing_ = false;
        enterActive();

        maskAltTap();
    }
    hotkeyAltLWasDown_ = lDown;

    if (inspectRequested_) {
        inspectRequested_ = false;
        if (blinds_ == Blinds::None) { enterInspect(); maskAltTap(); }
    } // edge on L itself: a stuck-down L can never re-fire on a bare Alt press

    // Global Esc: works regardless of which window has real keyboard focus
    // (this overlay only ever takes focus in Mode::Active). Idle is left
    // alone here on purpose -- interruptOverlay() no-ops there, and we
    // don't want an unrelated Esc press elsewhere on the desktop to quit
    // the app.
    bool escDown = (GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0;
    if (escDown && !escWasDown_ && !terminal_.onEscape() && !apps_.onEscape() && !spaces_.onEscape() && !escForSettings()) interruptOverlay();
    escWasDown_ = escDown;

    // Global click-off: dismiss whatever's open the instant the mouse
    // button goes down anywhere outside the notch's current footprint --
    // another app's window, or bare desktop, doesn't matter. Position-
    // based rather than message- or focus-based, so it isn't dependent on
    // WM_KILLFOCUS (which only fires for Mode::Active, and unreliably even
    // then -- clicking empty desktop is a focus no-op for topmost/layered
    // windows on Windows).
    // Click-off happens on RELEASE, never on press: a press outside the notch only ARMS it, and it fires when the button
    // comes up outside the notch too. So grabbing a file elsewhere and dragging it in never closes the tray (the release
    // lands on it), and nothing can vanish while a button is held.
    const bool btnDown = ((GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0) || ((GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0);
    {
        POINT pt; GetCursorPos(&pt);
        RECT hit = hoverHitRectScreen();
        const RECT br = bubbleRectScreen();
        const RECT sr = settingsBubbleRectScreen();
        const bool inside = PtInRect(&hit, pt) || (bubbleOpen_ && PtInRect(&br, pt)) || (settingsOpen_ && PtInRect(&sr, pt));
        if (btnDown && !glblLButtonWasDown_ && fieldFocus_ != 0 && !(settingsOpen_ && PtInRect(&sr, pt))) endField();   // clicked away from the field: stop eating keys
        if (btnDown && !glblLButtonWasDown_) clickOffArmed_ = !inside;
        if (!btnDown && glblLButtonWasDown_) {
            if (clickOffArmed_ && !inside && !dragOutInFlight_ && mode_ != Mode::Mirror) interruptOverlay();   // a live mirror ignores click-off
            clickOffArmed_ = false;
        }
    }
    glblLButtonWasDown_ = btnDown;
    if (settingsDrag_ && !btnDown) { settingsDrag_ = false; if (GetCapture() == settingsHwnd_) ReleaseCapture(); }   // lost the button-up: never stay stuck to the cursor
    pollHotkeyCapture();

    // Ctrl+V while the tray is open and hovered: paste clipboard as a new
    // chip. Polled via GetAsyncKeyState (edge-detected) rather than a
    // normal keypress so it works regardless of OS focus, matching the
    // Python build's rationale -- this window intentionally never takes
    // real OS focus except while actively typing.
    bool ctrlDown = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
    bool vDown = (GetAsyncKeyState('V') & 0x8000) != 0;
    bool comboNow = ctrlDown && vDown;
    if (comboNow && !ctrlVWasDown_ && mode_ == Mode::Tray) {
        tray_.importFromClipboard();
    }
    ctrlVWasDown_ = comboNow;

    bool delDown = (GetAsyncKeyState(VK_DELETE) & 0x8000) != 0;
    if (delDown && !deleteWasDown_ && mode_ == Mode::Tray) {
        tray_.deleteSelected();
    }
    deleteWasDown_ = delDown;
}

// ---- ITrayDropSink -----------------------------------------------------
// A file being dragged near the notch never opens the tray any more: it opens only when you pull the notch down
// (drivePull), and then stays open. These callbacks only run while our window is hittable (tray or hover pill showing).
void Overlay::OnDragEnterFiles(POINTL) {
    if (mode_ != Mode::Tray) return;
    oleDragActive_ = true;
    trayHot_ = true;
}
void Overlay::OnDragOver(POINTL) {
    if (mode_ == Mode::Tray) { oleDragActive_ = true; trayHot_ = true; }
}
void Overlay::OnDragLeave() {
    oleDragActive_ = false;
    trayHot_ = false;
}
void Overlay::OnDropFiles(const std::vector<std::wstring>& paths, POINTL) {
    oleDragActive_ = false;
    trayHot_ = false;
    const std::wstring& dir = tray_.dir();
    for (auto& p : paths) {
        // dragging a chip out and letting go back on the tray must not copy the file onto itself as "name (1)"
        if (!dir.empty() && _wcsnicmp(p.c_str(), dir.c_str(), dir.size()) == 0) continue;
        tray_.importFile(p);
    }
}

// ---------------------------------------------------------------------
void Overlay::onTimerTick() {
    ULONGLONG nowMs = GetTickCount64();
    double dt = (nowMs - lastTickMs_) / 1000.0;
    lastTickMs_ = nowMs;

    // Idle/Pending are WS_EX_TRANSPARENT (see updateClickThrough) -- real
    // WM_MOUSEMOVE messages never reach this window in those modes, Windows
    // delivers them to whatever's underneath instead. And even in Hover
    // (not click-through), Windows doesn't reliably deliver a final
    // WM_MOUSEMOVE for the exact instant the cursor exits the window's
    // rectangle, so waiting on that message alone can leave hover "stuck".
    // Poll the cursor every tick instead, unconditionally, same as the
    // Python build's _update_state() -- onMouseMove() itself already only
    // acts on Idle/Pending/Hover, so this is a no-op the rest of the time.
    {
        POINT pt; GetCursorPos(&pt);
        onMouseMove(pt);
    }
    tickHandoff();
    // pull gesture: resolve a button-up we never got a message for; drop the gesture if something else took the notch over
    if (pull_.pressed() && !(GetAsyncKeyState(VK_LBUTTON) & 0x8000)) finishPull();
    if (pull_.pressed() && mode_ != Mode::Hover && !(mode_ == Mode::Tray && trayPulling_)) { pull_.cancel(); trayPulling_ = false; if (GetCapture() == hwnd_) ReleaseCapture(); }
    pull_.tick((float)dt);
    drivePull();
    bubbleT_.step((float)dt);
    if (settingsOpen_) {
        settingsT_.step((float)dt);
        if (settingsClosing_ && settingsT_.pos < 0.02f) {          // shrunk away: the window goes
            settingsClosing_ = false; settingsOpen_ = false;
            if (settingsHwnd_) ShowWindow(settingsHwnd_, SW_HIDE);
        }
    }
    spaces_.tick(dt);
    apps_.tick(dt);
    terminal_.tick(dt);
    mcSwitchT_.step((float)dt);
    shareSwitchT_.step((float)dt);
    for (auto& g : genT_) g.step((float)dt);
    for (auto& d : devT_) d.step((float)dt);
    hoPinchT_.step((float)dt);
    if (!bubbleOpen_ && bubbleT_.target == 0.0f && bubbleT_.pos < 0.02f) bubbleT_.snap(0.0f);
    updateClickThrough();

    // Top-edge hover and the "blister" are ONE animation (Blister.h). While the notch is idle, the pill itself
    // grows out of the screen edge as the cursor approaches the top-centre: a soft bulge first, then it spreads
    // into the full hover notch. It is driven through the same width/height springs as everything else, so it is
    // smooth and reversible. The moment the cursor is on the trigger strip the pill is already (nearly) full size,
    // and the mode simply flips to Hover -- there is no second opening animation to wait for.
    {
        static bool wasGrowing = false;
        POINT bp; GetCursorPos(&bp);
        const int screenW = GetSystemMetrics(SM_CXSCREEN);
        const bool onOrb = terminal_.dragging();                 // while the chat window is carried, the notch does not react to the cursor
        const bool inStrip = !onOrb && bp.y >= 0 && bp.y <= HOVER_EDGE_PX && std::abs(bp.x - screenW / 2) <= HOVER_EDGE_HALF_W;
        const bool idleFree = mode_ == Mode::Idle && blinds_ == Blinds::None && !pendingContent_ && !onOrb;
        if (mode_ != Mode::Idle) g_blister.disarm();            // after it was open, the cursor must leave before it can grow again
        if (!inStrip) hoverArmed_ = true;                        // Esc with the mouse parked on the strip must not reopen it
        const bool canShow = idleFree && (hoverArmed_ || !inStrip);
        const blister::Zone zone{ (float)HOVER_EDGE_HALF_W, (float)HOVER_EDGE_PX, 110.0f, 75.0f };
        g_blister.update(canShow, (float)bp.x, (float)bp.y, screenW / 2.0f, nowSec(), dt, zone);
        if (g_blister.active()) g_morphLatch = true;

        if (idleFree) {
            if (inStrip && hoverArmed_) {                        // arrived: commit straight to Hover, from wherever the pill is now
                hoverArmed_ = false;
                g_morphLatch = true;
                hoverGraceUntil_ = nowSec() + HOVER_OPEN_GRACE;
                g_blister.notifyCommitted();
                wasGrowing = false;
                enterHover();
            } else if (g_blister.takeCommit()) {                // rested near it for a second: it realises you want it
                g_morphLatch = true;
                hoverGraceUntil_ = nowSec() + blister::OPEN_GRACE;   // the cursor still has to travel to it
                g_blister.notifyCommitted();
                wasGrowing = false;
                enterHover();
            } else if (g_blister.active()) {                    // approaching: the pill follows the cursor
                const blister::Size sz = blister::sizeFor(g_blister.morph(), (float)hoverW(), (float)hoverH());
                w_.set(scaledW(sz.w), SPRING_HOVER_W_RESP, SPRING_HOVER_W_DAMP);
                h_.set(sz.h, SPRING_HOVER_H_RESP, SPRING_HOVER_H_DAMP);
                wasGrowing = true;
            } else if (wasGrowing) {                             // the cursor backed off: deflate smoothly to hidden
                wasGrowing = false;
                w_.set(NOTCH_SLIT_W, SPRING_HOVER_W_RESP, SPRING_HOVER_W_DAMP);
                h_.set(0.0, SPRING_HOVER_H_RESP, SPRING_HOVER_H_DAMP);
            }
        } else {
            wasGrowing = false;
        }
        if (mode_ != Mode::Idle && mode_ != Mode::Hover) g_morphLatch = false;
        if (mode_ == Mode::Idle && h_.value() < 0.5) g_morphLatch = false;
        hoverDwellStart_ = -1.0;
    }

    pollHotkeysAndClipboard();
    assistantTick();
    claudeTick();
    tickBlinds();
    drainKeys();
    maintainHooks();

    // An empty text box that nobody touches closes itself.
    if (mode_ == Mode::Active && inputText_.empty() && nowSec() >= activeDeadline_) interruptOverlay();

    pumpNotifications();
    pumpSuggestions();
    pumpAirPlay();
    pumpMirror();

    if (mode_ == Mode::Reply && nowSec() >= replyDeadline_) enterIdle();
    callPillTick();
    if (mode_ == Mode::Player && nowSec() >= playerCollapseDeadline_) {
        POINT pt; GetCursorPos(&pt);
        RECT hit = hoverHitRectScreen();
        if (!PtInRect(&hit, pt)) enterIdle(); else playerCollapseDeadline_ = nowSec() + 0.5;
    }

    // re-assert z-order a few times a second, exactly like the Python build.
    // Always topmost -- the old demotion heuristic (drop below a maximized/
    // fullscreen app it geometrically overlapped) assumed that app was
    // actually drawing over the notch's screen region, which doesn't hold
    // on this monitor setup: the notch stays visible/clickable regardless
    // of what's maximized, so demoting it only broke click detection.
    topmostTimer_ += dt;
    if (topmostTimer_ >= 0.5) {
        topmostTimer_ = 0.0;
        if (shown_) setZOrder(true, true);
        if (settingsOpen_) SetWindowPos(settingsHwnd_, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        spaces_.keepOnTop();
        apps_.keepOnTop();
        terminal_.keepOnTop();
        if (blinds_ != Blinds::None && blindsHwnd_)
            SetWindowPos(blindsHwnd_, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }

    // tray folder can change externally -- rescan periodically
    trayRescanTimer_ += dt;
    if (trayRescanTimer_ >= 1.5) {
        trayRescanTimer_ = 0.0;
        tray_.rescan();
    }

    // animate + draw
    w_.update(); h_.update(); r_.update();
    {   // 120Hz only while the shape is actually moving; back to 60Hz at rest
        bool moving = !w_.settled() || !h_.settled() || !r_.settled() || g_blister.animating() ||
                      pull_.view().active || !bubbleT_.settled() || !mcSwitchT_.settled() || !shareSwitchT_.settled() || !genT_[0].settled() || !genT_[1].settled() || !genT_[2].settled() || !genT_[3].settled() || !devT_[0].settled() || !devT_[1].settled() || !hoPinchT_.settled() || (settingsOpen_ && !settingsT_.settled()) || spaces_.animating() || terminal_.animating() || apps_.animating() ||
                      blinds_ == Blinds::Closing || blinds_ == Blinds::Retracting;
        const bool mirrorLive = mirrorWanted_ && !mirrorHidden_ && (mode_ == Mode::Mirror || mirrorFloating_);
        const UINT want = moving ? TIMER_MS_FAST : (mirrorLive ? TIMER_MS_MIRROR : TIMER_MS);
        if (want != timerMs_) {
            timerMs_ = want;
            fastTimer_ = moving;
            SetTimer(hwnd_, TIMER_ID, want, nullptr);
        }
    }
    cr_.update(); cg_.update(); cb_.update();
    double alpha = contentAlpha_.update();

    auto snap = nowPlaying();

    // Music popup: a new track starts playing while the notch is hidden ->
    // slide the player card out for a moment (PLAYER_LINGER_SECONDS), then retract.
    if (blinds_ == Blinds::None && mode_ == Mode::Idle && trackSeen_ && snap.playing && !handoffPending_ && !handoffGo_ && !handoffPopPending_ && !pinch_.active() &&
        !snap.title.empty() && snap.title != lastTrackTitle_) {
        enterPlayer();
    }
    if (!snap.title.empty()) { lastTrackTitle_ = snap.title; trackSeen_ = true; }

#ifdef NOTCH_DEBUG_LOGS   // off by default: this appended to a file forever while the notch just sat there
    {
        // TEMPORARY: log exactly what Overlay itself reads from
        // nowPlaying(), timestamped the same way MediaMonitor's own
        // log is, so we can directly compare the two side by side instead
        // of eyeballing a screenshot against a log file. Throttled to
        // roughly once a second so it doesn't spam at 60Hz.
        static double lastOverlayLog = 0.0;
        double t = nowSec();
        if (t - lastOverlayLog >= 1.0) {
            lastOverlayLog = t;
            FILE* f = nullptr;
            _wfopen_s(&f, L"overlay_debug.log", L"a");
            if (f) {
                fwprintf(f, L"[%.2f] Overlay read: playing=%d title=\"%s\"\n", t, (int)snap.playing, snap.title.c_str());
                fclose(f);
            }
        }
    }
#endif
    double energyTarget = snap.playing ? 1.0 : 0.12; // small resting bump when idle, matches Python
    if (energyTarget != musicEnergyTarget_) {
        musicEnergyTarget_ = energyTarget;
        musicEnergy_.set(energyTarget, 0.4);
    }
    double energy = musicEnergy_.update();

    if (reopenSettingsAt_ > 0.0 && nowSec() >= reopenSettingsAt_) {      // see create(): after the restart
        reopenSettingsAt_ = 0.0;
        if (!settingsOpen_) {
            openSettingsWindow(GetSystemMetrics(SM_CXSCREEN) / 2, 80 + (int)(pull::BUBBLE_H / 2.0f));
            bubblePage_ = (int)pull::SettingsPage::MissionControl;     // the restart came from a Mission Control option: back on its page
            settingsHome_ = { INT_MIN, INT_MIN };                     // never "back where it came from": closing shrinks it in place
        }
    }
    // The Settings popup has finished growing out of the pull circle: hand it over to its own window, same spot, same picture.
    if (bubbleOpen_ && bubbleTile_ == (int)pull::Tile::Settings && bubbleT_.target == 1.0f && bubbleT_.settled(0.006f)) {
        RECT wr; GetWindowRect(hwnd_, &wr);
        openSettingsWindow(wr.left + (int)std::lround(bubbleCx_), wr.top + (int)std::lround(bubbleCy_));
        if (settingsOpen_) { bubbleOpen_ = false; bubbleT_.snap(0.0f); updateClickThrough(); }
    }
    renderSettingsWindow();                                   // cheap: redraws only when something about it changed

    // Hidden-by-default: the window exists only while something is showing
    // (any non-idle mode) or still retracting. Nothing is drawn otherwise.
    const bool pullShown = pull_.view().active || bubbleOpen_ || bubbleT_.pos > 0.01f || dragProbe_;
    bool wantShown = (mode_ != Mode::Idle) || h_.value() >= 0.5 || pullShown;
    if (wantShown) ensureShown();
    else if (shown_) { ShowWindow(hwnd_, SW_HIDE); shown_ = false; }
    if (!shown_) return;

    FrameParams fp;
    // clamp the corner radius so a nearly-collapsed pill never draws inside-out arcs
    fp.w = (float)w_.value(); fp.h = (float)h_.value(); fp.r = (float)std::min(r_.value(), h_.value() / 2.0);
    fp.color = { (uint8_t)cr_.value(), (uint8_t)cg_.value(), (uint8_t)cb_.value() };
    fp.content_alpha = (float)alpha;
    fp.tray_badge = (mode_ == Mode::Idle || mode_ == Mode::Hover) ? (int)tray_.files().size() : 0;
    {   // pull-down gesture: RendererPull draws the dislodged tray / neck / circle / selector / popup
        const pull::View pv = pull_.view();
        PullFrame pf; bool any = false;
        if (pv.active) {
            // fp.w / h / r stay the notch's own springs: while the tray is off the edge they are the size the body shrinks from
            pf.v = pv; pf.pill = true; any = true;
        }
        if (bubbleOpen_ || bubbleT_.pos > 0.01f) {
            pf.bubble = true; pf.bubbleT = bubbleT_.pos; pf.bubbleTile = bubbleTile_; pf.mcSwitch = mcSwitchT_.pos;
            pf.settingsPage = bubblePage_; pf.hkCapturing = hkCapturing_; pf.hkNote = hkNote_;
            fillDevPage(pf);
            pf.hkText = notchsettings::hotkeyText(missioncontrol_hotkey_mods(), missioncontrol_hotkey_vk());
            pf.mcWinVisible = missioncontrol_window_visible_only(); pf.mcScreenMain = missioncontrol_screen_main_only(); pf.monitors = GetSystemMetrics(SM_CMONITORS);
            pf.bFromX = bubbleFromX_; pf.bFromY = bubbleFromY_; pf.bCx = bubbleCx_; pf.bCy = bubbleCy_;
            pf.bFromW = bubbleFromW_; pf.bFromH = bubbleFromH_; pf.bFromR = bubbleFromR_;
            any = true;
        }
        if (dragProbe_) {
            RECT wr; GetWindowRect(hwnd_, &wr);
            RECT z = dragZoneRectScreen();
            pf.probe = RECT{ z.left - wr.left, z.top - wr.top, z.right - wr.left, z.bottom - wr.top };
            any = true;
        }
        if (any) fp.pull = pf;
    }


    if (mode_ == Mode::Active) {
        fp.content = L"typing";
        fp.text_lines = displayLines_;
        double ct = nowSec() - caretT0_, ca = 1.0;       // solid while typing, then a soft fade-blink
        if (ct > 0.55) {
            double ph = std::fmod(ct - 0.55, 1.1) / 1.1;
            ca = std::clamp((0.5 + 0.5 * std::cos(6.283185307 * ph) - 0.12) / 0.5, 0.0, 1.0);
        }
        fp.caret_alpha = (float)ca;
    } else if (mode_ == Mode::Reply) {
        fp.content = L"reply";
        fp.text_lines = displayLines_.empty() ? std::vector<std::wstring>{replyText_} : displayLines_;
    } else if (mode_ == Mode::Notify && cardOpen_) {
        fp.content = L"suggest";
        RECT wr; GetWindowRect(hwnd_, &wr);
        POINT cur; GetCursorPos(&cur);
        POINT cc{ cur.x - wr.left, cur.y - wr.top };
        fp.sugg = buildSuggestView(&cc);
    } else if (mode_ == Mode::Notify && g_listOpen) {
        fp.content = L"unreadlist";
        RECT wr; GetWindowRect(hwnd_, &wr);
        POINT cur; GetCursorPos(&cur);
        POINT cc{ cur.x - wr.left, cur.y - wr.top };
        fp.ulist = buildListView(renderer_, nowSec(), (float)w_.target(), (float)w_.value(), &cc);
    } else if (mode_ == Mode::Notify && curNotif_) {
        fp.content = L"notify";
        NotifView v = notifView_;
        v.avatar_t = (float)easeOutBack((nowSec() - notifShownAt_ - NOTIF_AVATAR_DELAY) / NOTIF_AVATAR_S);
        fp.notif = std::move(v);
    } else if (mode_ == Mode::Tray) {
        fp.content = L"tray";
        fp.tray_files = tray_.toChipViews();
        fp.tray_hot = trayHot_;
        fp.tray_rubber_rect = rubberRectLogical_;
    } else if (mode_ == Mode::Mirror && !mirrorPic_.empty()) {
        fp.content = L"mirror";
        MirrorView mv; mv.bgra = mirrorPic_.data(); mv.w = mirrorPic_.width; mv.h = mirrorPic_.height; mv.seq = mirrorPic_.seq;
        mv.cornerFrac = mirrorLook_.corner; mv.notchW = mirrorLook_.notchW; mv.notchH = mirrorLook_.notchH;
        fp.mirror = mv;
    } else if (mode_ == Mode::Player) {
        fp.content = L"player";
        if (handoffAt_ >= 0.0 && handView_.glow > 0.0f) fp.hand = handView_;
        PlayerSnapshot ps;

        // Optimistic playing state: show what we just clicked immediately,
        // and only hand off to the real polled value once enough time has
        // passed since the LAST click for SMTC to actually settle.
        //
        // We used to release the override the instant a poll's value
        // matched what we expected -- but SMTC's PlaybackStatus isn't
        // guaranteed monotonic while it's mid-transition after a command;
        // it can transiently report a stale/wrong value, "match" by
        // coincidence, get trusted immediately, then the real settled
        // value arrives a poll later and the icon visibly flips back and
        // forth. A time-based settle window sidesteps that race entirely:
        // we simply don't trust any polled value until nothing new has
        // happened for a bit, by which point SMTC has had time to settle.
        bool playingDisplay = snap.playing;
        if (localPlayingOverride_) {
            if (nowSec() - localPlayingActionTime_ > 1.8) {
                localPlayingOverride_.reset();
                playingDisplay = snap.playing;
            } else {
                playingDisplay = *localPlayingOverride_;
            }
        }
        ps.playing = playingDisplay;

        ps.title = snap.title; ps.artist = snap.artist;
        ps.duration = snap.duration;
        if (scrubbing_) {
            // dragging: show the cursor's position instantly, don't let the
            // real (stale, pre-seek) OS position fight it
            ps.position = scrubFrac_ * snap.duration;
        } else if (localSeekOverride_) {
            if (nowSec() - localSeekActionTime_ > 1.8) {
                localSeekOverride_.reset();
                if (snap.playing) ps.position = snap.position + (nowSec() - snap.position_ts);
                else ps.position = snap.position;
            } else {
                ps.position = *localSeekOverride_ + (playingDisplay ? (nowSec() - localSeekActionTime_) : 0.0);
            }
        } else {
            if (snap.playing) {
                // not dragging: smoothly advance the scrubber between the
                // ~1.5s MediaMonitor polls instead of visibly stepping once per
                // poll, matching Python's player_snap interpolation
                ps.position = snap.position + (nowSec() - snap.position_ts);
            } else {
                ps.position = snap.position;
            }
        }
        ps.art = snap.thumb;
        ps.accent = snap.color;
        {   // which transport button is under the cursor (same centres as onLButtonDown's hit tests)
            RECT pwr; GetWindowRect(hwnd_, &pwr);
            POINT pc; GetCursorPos(&pc);
            const float mx = (float)(pc.x - pwr.left), my = (float)(pc.y - pwr.top);
            const float pw = (float)w_.value(), cxp = WINDOW_W / 2.0f;
            const float pbx0 = cxp - pw / 2.0f + PLAYER_PAD, pbx1 = cxp + pw / 2.0f - PLAYER_PAD;
            const float pcy = (float)PLAYER_PAD + PLAYER_ART + 30.0f + 34.0f, pcx = (pbx0 + pbx1) / 2.0f;
            const float g = (float)PLAYER_ICON_GAP;
            const float cxs[3] = { pcx - g - 4.0f, pcx, pcx + g + 4.0f };
            for (int i = 0; i < 3; ++i) {
                float dx = mx - cxs[i], dy = my - pcy;
                if (dx * dx + dy * dy <= (float)(PLAYER_ICON_HIT_R * PLAYER_ICON_HIT_R)) { ps.hoverBtn = i + 1; break; }
            }
            ps.pressBtn = ps.hoverBtn != 0 && !scrubbing_ && (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
        }
        fp.player = ps;
    } else if (pendingContent_ && alpha > 0.02) {
        fp.content = pendingContent_;
        if (*pendingContent_ == L"music") {
            fp.music_bar_levels = musicWaveLevels(nowSec());
            for (auto& v : *fp.music_bar_levels) v *= (float)energy;
            fp.music_bar_color = snap.color;
        } else if (*pendingContent_ == L"voicecall") {
            VoiceCallView vv;
            const double tnow = nowSec();
            const std::wstring& st = callStatus_;
            vv.time = tnow; vv.muted = callMuted_; vv.speaking = st == L"speaking";
            // Real levels when Windows gives them (Claude's voice = our WebView2's audio session, you = the microphone); until then,
            // or if it can't, a gentle synthetic motion so the pill is never dead. "Claude is talking" comes from the output level
            // (more reliable than the page's own text), with the page's word as the fallback.
            const bool live = callStartAt_ > 0.0 && st != L"ending";
            const bool metered = live && (callMeter_.ok() || callMeter_.micOk());
            if (metered) vv.speaking = callMeter_.ok() ? callSpeakGate_.on : (st == L"speaking");
            if (st == L"connecting" || st.empty()) { vv.status = L"Calling\u2026"; vv.level = 0.0f; }
            else if (st == L"ending")              { vv.status = L"Hanging up\u2026"; vv.level = 0.0f; }
            else if (vv.speaking)                  { vv.status = L"Claude"; vv.level = metered ? callOutS_.v : 0.55f + 0.35f * (float)std::sin(tnow * 5.0); }
            else if (st == L"thinking")            { vv.status = L"Thinking\u2026"; vv.level = 0.12f; }
            else { vv.status = callMuted_ ? L"Muted" : L"Listening"; vv.level = metered ? callMicS_.v : 0.18f + 0.10f * (float)std::sin(tnow * 2.2); }
            if (callStartAt_ > 0.0) {
                const int sec = std::max(0, (int)(tnow - callStartAt_));
                wchar_t tb[16]; swprintf(tb, 16, L"%02d:%02d", sec / 60, sec % 60);
                vv.timer = tb;
            }
            const callpill::Geom g = callGeomNow();
            if (g.expanded) {
                RECT wr; GetWindowRect(hwnd_, &wr);
                POINT cur; GetCursorPos(&cur);
                const float mx = (float)(cur.x - wr.left), my = (float)(cur.y - wr.top);
                vv.hangHot = g.hang.contains(mx, my); vv.muteHot = g.mute.contains(mx, my);
            }
            fp.voice = vv;
        }
    }

    // Morph: while the pill is still bulge-like (or blurred / leaning) draw the one continuous outline; once it is
    // a plain hover notch, fall back to the ordinary pill (the two agree to < 0.1 px at that point, see Renderer).
    if (g_morphLatch && (mode_ == Mode::Idle || mode_ == Mode::Hover) && !pendingContent_) {
        MorphView mv;
        mv.fill  = blister::fillOf(fp.h, (float)hoverH());
        mv.soft  = blister::softOf(fp.h);
        mv.alpha = blister::alphaOf(fp.h);
        mv.lean  = g_blister.lean() * (1.0f - mv.fill);
        if (mv.fill < 0.995f || mv.soft > 0.01f || std::fabs(mv.lean) > 0.05f) fp.morph = mv;
    }

    // Unread chip: only on the plain hover pill (a call/music pill has its own content). It fades in with
    // the pill's own opening spring, so it never shows on a slit or a half-open pill.
    if (!g_unread.empty() && (mode_ == Mode::Hover || mode_ == Mode::Idle) && !pendingContent_ && blinds_ == Blinds::None) {
        const float a = (float)(std::clamp((h_.value() - 16.0) / 10.0, 0.0, 1.0) * std::clamp((w_.value() - 110.0) / 50.0, 0.0, 1.0));
        if (a > 0.02f) {
            RECT wr; GetWindowRect(hwnd_, &wr);
            POINT cur; GetCursorPos(&cur);
            const float x0p = WINDOW_W / 2.0f - fp.w / 2.0f;
            const unread::ChipGeom cg = unread::chip(x0p, fp.h, std::min(g_unread.groupCount(), unread::MAX_ICONS),
                                                     (int)unread::countLabel(g_unread.size()).size());
            const bool hot = cg.hit.contains((float)(cur.x - wr.left), (float)(cur.y - wr.top));
            fp.unread_chip = buildChipView(a, nowSec(), hot);
        }
    }

    // Suggestion sparkle: only on the plain hover pill, fading in with its opening spring like the unread chip.
    if (suggestOn() && sparkCount_ > 0 && (mode_ == Mode::Hover || mode_ == Mode::Idle) && !pendingContent_ && blinds_ == Blinds::None) {
        const float a = (float)(std::clamp((h_.value() - 16.0) / 10.0, 0.0, 1.0) * std::clamp((w_.value() - 150.0) / 40.0, 0.0, 1.0));
        if (a > 0.02f) {
            RECT wr; GetWindowRect(hwnd_, &wr);
            POINT cur; GetCursorPos(&cur);
            const float x0p = WINDOW_W / 2.0f - fp.w / 2.0f;
            const sg::SparkGeom sp = sg::spark(x0p, fp.h);
            SuggestSparkView sv;
            sv.alpha = a;
            sv.count = (int)sparkCount_;
            sv.pulse = (float)std::clamp(1.0 - (nowSec() - sparkPulseAt_) / 0.6, 0.0, 1.0);
            sv.hot = sp.hit.contains((float)(cur.x - wr.left), (float)(cur.y - wr.top));
            fp.spark = sv;
        }
    }

    // The docked assistant lives IN the notch: its orb sits in the middle of the pill whenever the pill is open and idle.
    fp.assistant_orb = (terminal_.isDocked() && (mode_ == Mode::Hover || mode_ == Mode::Idle))
        ? (float)(std::clamp((h_.value() - 16.0) / 10.0, 0.0, 1.0) * std::clamp((w_.value() - 110.0) / 50.0, 0.0, 1.0)) : 0.0f;
    fp.assistant_time = nowSec();

    // Hover-pill "live activity": playing app's icon on the left, bouncing gradient bars on the right.
    // Paused (but a track exists) -> the bars rest as dots, like Apple's.
    if (mode_ != Mode::Player && (snap.playing || !snap.title.empty())) {
        std::vector<float> levels(MINI_BARS, 0.0f);
        if (snap.playing) {
            levels = musicWaveLevels(nowSec(), MINI_BARS);
            for (auto& v : levels) v *= (float)energy;
        }
        fp.mini_vis_levels = levels;
        fp.mini_vis_color = snap.color;
        fp.mini_vis_alpha = (float)(std::clamp((h_.value() - 16.0) / 10.0, 0.0, 1.0) * std::clamp((w_.value() - 110.0) / 50.0, 0.0, 1.0));
        if (snap.appId != g_miniIconApp || (!g_miniIcon && nowSec() - g_miniIconTriedAt > 3.0)) {
            g_miniIconApp = snap.appId;
            g_miniIconTriedAt = nowSec();
            g_miniIcon = (snap.appId == L"AirPlay") ? AirPlayReceiver::glyph() : loadAppIconForAppId(snap.appId);
        }
        fp.mini_app_icon = g_miniIcon;
    }

#ifdef NOTCH_DEBUG_LOGS
    {
        // TEMPORARY: confirm the mini-vis bar values and album-art color
        // are actually changing/populated over time, not frozen.
        static double lastMiniVisLog = 0.0;
        double t2 = nowSec();
        if (t2 - lastMiniVisLog >= 1.0) {
            lastMiniVisLog = t2;
            FILE* f = nullptr;
            _wfopen_s(&f, L"overlay_debug.log", L"a");
            if (f) {
                if (fp.mini_vis_levels) {
                    fwprintf(f, L"[%.2f] mini_vis bar0=%.3f color=(%d,%d,%d)\n", t2,
                             (*fp.mini_vis_levels)[0], snap.color.r, snap.color.g, snap.color.b);
                } else {
                    fwprintf(f, L"[%.2f] mini_vis: not set this frame\n", t2);
                }
                fclose(f);
            }
        }
    }

#endif

    if (debug_) {
        fp.debug_str = L"mode=" + std::to_wstring((int)mode_) +
            L" playing=" + std::to_wstring(snap.playing) +
            L" energy=" + std::to_wstring(energy) +
            L" content=" + (fp.content ? *fp.content : L"(none)") +
            L" mini_vis=" + std::to_wstring(fp.mini_vis_levels.has_value());
    }

    renderer_.render(fp);

    SIZE sz = renderer_.size();
    POINT ptZero{0, 0};
    BLENDFUNCTION blend{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    RECT wr; GetWindowRect(hwnd_, &wr);
    POINT wpos{ wr.left, wr.top };
    UpdateLayeredWindow(hwnd_, nullptr, &wpos, &sz, renderer_.memDC(), &ptZero, 0, &blend, ULW_ALPHA);
}

// ---------------------------------------------------------------------
// hidden-by-default helpers
void Overlay::ensureShown() {
    if (shown_) return;
    shown_ = true;
    ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
    setZOrder(true, true);
}

void Overlay::hideNotchNow() {
    if (shown_) { ShowWindow(hwnd_, SW_HIDE); shown_ = false; }
    w_.snap(NOTCH_SLIT_W); h_.snap(0.0); r_.snap(STATES[0].r);
}

// ---------------------------------------------------------------------
// "close blinds": fake sleep for non-OLED screens.
//   Closing    notch grows until it covers every monitor (solid black)
//   Holding    brief pause at full black
//   Asleep     real monitor power-off; input is guarded, first real input wakes
//   Retracting overlay shrinks away (after wake, or after an Esc/click cancel)
LRESULT CALLBACK Overlay::BlindsWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_SETCURSOR: SetCursor(nullptr); return TRUE; // no cursor over the black
        case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
        default: return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

void Overlay::startBlinds() {
    if (blinds_ != Blinds::None || !blindsHwnd_) return;

    // Grab the notch's current footprint first -- the expansion starts from it.
    blindsStart_ = pillRectScreen();
    blindsStartR_ = std::max(1, (int)std::min(r_.value(), h_.value() / 2.0));
    blindsVirt_ = RECT{};
    EnumDisplayMonitors(nullptr, nullptr, unionMonitorProc, (LPARAM)&blindsVirt_);

    // Get the notch itself out of the way (blinds take over from the same shape).
    deactivateTyping(true);
    enterIdle();
    hideNotchNow();

    SetWindowPos(blindsHwnd_, HWND_TOPMOST, blindsVirt_.left, blindsVirt_.top,
                 blindsVirt_.right - blindsVirt_.left, blindsVirt_.bottom - blindsVirt_.top,
                 SWP_NOACTIVATE);

    // Start the four edge springs exactly on the notch's footprint, then aim them at the
    // full desktop: sideways fast, downward slower.
    const double vw = blindsVirt_.right - blindsVirt_.left, vh = blindsVirt_.bottom - blindsVirt_.top;
    blindsL_.snap(blindsStart_.left   - blindsVirt_.left);
    blindsR_.snap(blindsStart_.right  - blindsVirt_.left);
    blindsT_.snap(blindsStart_.top    - blindsVirt_.top);
    blindsB_.snap(blindsStart_.bottom - blindsVirt_.top);
    blindsL_.set(0.0, BLINDS_X_OUT_RESP, BLINDS_X_OUT_DAMP);
    blindsR_.set(vw,  BLINDS_X_OUT_RESP, BLINDS_X_OUT_DAMP);
    blindsT_.set(0.0, BLINDS_Y_OUT_RESP, BLINDS_Y_OUT_DAMP);
    blindsB_.set(vh,  BLINDS_Y_OUT_RESP, BLINDS_Y_OUT_DAMP);

    applyBlindsRegion();                          // clip to the notch shape before showing
    ShowWindow(blindsHwnd_, SW_SHOWNOACTIVATE);
    blinds_ = Blinds::Closing;
}

// Builds the black shape from the four edge springs: a flat top flush with the screen
// edge, concave flares where it meets that edge (same as the notch), rounded bottom
// corners whose radius melts away as the shape reaches the bottom of the desktop.
// Edges that overshoot the desktop are simply clipped by the window.
void Overlay::applyBlindsRegion() {
    const double vw = blindsVirt_.right - blindsVirt_.left, vh = blindsVirt_.bottom - blindsVirt_.top;
    const double sb = blindsStart_.bottom - blindsVirt_.top;
    const bool flush = (blindsStart_.top - blindsVirt_.top) <= 0;
    double L = std::clamp(blindsL_.value(), 0.0, vw), R = std::clamp(blindsR_.value(), 0.0, vw);
    double T = std::clamp(blindsT_.value(), 0.0, vh), B = std::clamp(blindsB_.value(), 0.0, vh);

    if (R - L < 1.0 || B - T < 1.0) {                 // nothing visible yet / any more
        SetWindowRgn(blindsHwnd_, CreateRectRgn(0, 0, 0, 0), TRUE);
        return;
    }
    double pv = (vh - sb) > 1.0 ? std::clamp((B - sb) / (vh - sb), 0.0, 1.0) : 1.0; // how far it has poured
    double rad = std::min({ blindsStartR_ * (1.0 - pv), (B - T) / 2.0, (R - L) / 2.0 });
    int l = (int)std::lround(L), t = (int)std::lround(T), r = (int)std::lround(R), b = (int)std::lround(B);

    HRGN rgn;
    if (rad < 1.0) {
        rgn = CreateRectRgn(l, t, r, b);
    } else {
        int rr = (int)std::lround(rad);
        int ext = flush ? 2 * rr : 0; // push the rounded TOP corners above the screen edge so only the bottom ones show
        rgn = CreateRoundRectRgn(l, t - ext, r + 1, b + 1, 2 * rr, 2 * rr);
    }

    if (flush) {
        int rf = (int)std::lround(std::min((double)FLARE_R, (B - T) / 3.0));
        if (rf >= 1) {
            auto addFlare = [&](int sx, int cx) { // square hugging the corner minus a circle = the concave wedge
                HRGN sq = CreateRectRgn(sx, t, sx + rf, t + rf);
                HRGN ci = CreateEllipticRgn(cx - rf, t, cx + rf + 1, t + 2 * rf + 1);
                CombineRgn(sq, sq, ci, RGN_DIFF);
                CombineRgn(rgn, rgn, sq, RGN_OR);
                DeleteObject(sq); DeleteObject(ci);
            };
            addFlare(l - rf, l - rf);   // left:  square [l-rf, l], circle centred (l-rf, t+rf)
            addFlare(r, r + rf);        // right: square [r, r+rf], circle centred (r+rf, t+rf)
        }
    }
    SetWindowRgn(blindsHwnd_, rgn, TRUE); // TRUE = repaint the newly uncovered area; the system owns rgn now
}

// speed scales the response times: 1.0 = normal (cancel), <1 = quicker (wake).
void Overlay::beginBlindsRetract(double seconds) {
    const double k = std::clamp(seconds / BLINDS_RETRACT_SECONDS, 0.3, 2.0);
    const double sl = blindsStart_.left  - blindsVirt_.left, sr = blindsStart_.right - blindsVirt_.left;
    const double st = blindsStart_.top   - blindsVirt_.top;
    // Bottom edge leads (pulls up first), sides follow; everything folds into the top edge
    // at the notch's width -- no bounce on the way out.
    blindsB_.set(st, BLINDS_Y_IN_RESP * k, 1.0);
    blindsT_.set(st, BLINDS_Y_IN_RESP * k, 1.0);
    blindsL_.set(sl, BLINDS_X_IN_RESP * k, 1.0);
    blindsR_.set(sr, BLINDS_X_IN_RESP * k, 1.0);
    blinds_ = Blinds::Retracting;
    applyBlindsRegion(); // Holding has no region; put it back so shrinking is continuous
}

void Overlay::cancelBlinds() {
    if (blinds_ == Blinds::Closing || blinds_ == Blinds::Holding)
        beginBlindsRetract(BLINDS_RETRACT_SECONDS);
}

void Overlay::endBlinds() {
    ShowWindow(blindsHwnd_, SW_HIDE);
    SetWindowRgn(blindsHwnd_, nullptr, TRUE);
    blinds_ = Blinds::None;
}

void Overlay::goToSleep() {
    // Same call screen_sleep.pyw uses.
    PostMessageW(HWND_BROADCAST, WM_SYSCOMMAND, (WPARAM)SC_MONITORPOWER, (LPARAM)2);
    blinds_ = Blinds::Asleep;
    blindsWakeRequested_ = false;
    pollBaselineSet_ = false;
    blindsGraceUntil_ = nowSec() + BLINDS_INPUT_GRACE;
    installInputGuard();
}

void Overlay::wakeFromSleep() {
    hookLingerUntil_ = nowSec() + BLINDS_HOOK_LINGER; // guard now only eats the tail of the wake press
    // The wake input itself was swallowed, so turn the monitors on explicitly.
    PostMessageW(HWND_BROADCAST, WM_SYSCOMMAND, (WPARAM)SC_MONITORPOWER, (LPARAM)-1);
    SetThreadExecutionState(ES_DISPLAY_REQUIRED);
    beginBlindsRetract(BLINDS_WAKE_SECONDS); // also flips blinds_ out of Asleep
    mouse_event(MOUSEEVENTF_MOVE, 0, 0, 0, 0); // injected, so our own hook lets it through
}

void Overlay::tickBlinds() {
    phone_.setBlindsClosed(blinds_ != Blinds::None && blinds_ != Blinds::Retracting); // for /status
    if (blinds_ == Blinds::None) return;
    double t = nowSec();
    switch (blinds_) {
        case Blinds::Closing:
        case Blinds::Retracting: {
            blindsL_.update(); blindsR_.update(); blindsT_.update(); blindsB_.update();
            applyBlindsRegion();
            const double vw = blindsVirt_.right - blindsVirt_.left, vh = blindsVirt_.bottom - blindsVirt_.top;
            if (blinds_ == Blinds::Closing) {
                // done when every edge has reached (or, being underdamped, crossed) the desktop's edge
                if (blindsL_.value() <= 0.5 && blindsR_.value() >= vw - 0.5 && blindsB_.value() >= vh - 0.5) {
                    blindsL_.snap(0.0); blindsR_.snap(vw); blindsT_.snap(0.0); blindsB_.snap(vh);
                    SetWindowRgn(blindsHwnd_, nullptr, TRUE); // full window, no clipping
                    blinds_ = Blinds::Holding;
                    blindsHoldUntil_ = t + BLINDS_HOLD_SECONDS;
                }
            } else if (blindsB_.value() - blindsT_.value() < 0.75) {
                endBlinds();                                   // folded back into the top edge
            }
            break;
        }
        case Blinds::Holding:
            if (t >= blindsHoldUntil_) goToSleep();
            break;
        case Blinds::Asleep:
            if (blindsWakeRequested_) { wakeFromSleep(); break; }
            if (!kbHook_ && !mouseHook_ && t >= blindsGraceUntil_) {
                // Fallback if the input hooks couldn't be installed: watch the
                // system's last-input timestamp instead (can't swallow the press).
                LASTINPUTINFO li{ sizeof(li) };
                if (GetLastInputInfo(&li)) {
                    if (!pollBaselineSet_) { pollBaselineTick_ = li.dwTime; pollBaselineSet_ = true; }
                    else if (li.dwTime != pollBaselineTick_) wakeFromSleep();
                }
            }
            break;
        default:
            break;
    }
}

// ---- input guard: swallow input while the screens are off -----------------
// During the grace period every real input is eaten (monitors often send a
// stray signal right after powering down). After it, the first real input is
// eaten too and flags a wake, so that click/keypress can't land on whatever
// window is underneath. Injected input (our own wake nudge) always passes.
bool Overlay::swallowInput(bool isMove) {
    if (blinds_ == Blinds::Asleep) {
        if (nowSec() >= blindsGraceUntil_) blindsWakeRequested_ = true;
        return true;
    }
    if (!isMove && nowSec() < hookLingerUntil_) return true; // tail of the wake press (key-up, click-up)
    return false;
}

LRESULT CALLBACK Overlay::KbHookProc(int code, WPARAM wp, LPARAM lp) {
    if (code == HC_ACTION && s_instance_) {
        auto* k = reinterpret_cast<KBDLLHOOKSTRUCT*>(lp);
        if (!(k->flags & LLKHF_INJECTED) && s_instance_->onKeyboardHook(wp, k)) return 1;
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

// One keyboard hook, two jobs: (1) while the text box is open, turn key
// presses into text and swallow them so they never reach the app underneath;
// (2) while the screens are off, swallow everything (see swallowInput).
// Returns true to swallow the event. Runs on the UI thread and only queues
// work -- the tick does the rest.
bool Overlay::onKeyboardHook(WPARAM wp, const KBDLLHOOKSTRUCT* k) {
    if (swallowInput(false)) return true; // blinds guard

    const DWORD vk = k->vkCode;
    const bool down = (wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN);
    auto held = [](int v) { return (GetAsyncKeyState(v) & 0x8000) != 0; };

    // Settings popup: recording a new Mission Control shortcut. Every key is eaten so the combination never reaches an
    // app; modifiers are tracked here (an eaten key never shows up in GetAsyncKeyState). The first other key pressed while
    // a modifier is held is the shortcut; a bare Esc cancels; a key with no modifier is ignored (a shortcut needs one).
    {
        UINT m = 0;
        switch (vk) {
            case VK_SHIFT: case VK_LSHIFT: case VK_RSHIFT:     m = MOD_SHIFT;   break;
            case VK_CONTROL: case VK_LCONTROL: case VK_RCONTROL: m = MOD_CONTROL; break;
            case VK_MENU: case VK_LMENU: case VK_RMENU:        m = MOD_ALT;     break;
            case VK_LWIN: case VK_RWIN:                        m = MOD_WIN;     break;
            default: break;
        }
        if (m && !down && (hkHeldMods_ & m)) { hkHeldMods_ &= ~m; return true; }   // the release of a modifier whose press we ate
        if (hkCapturing_ && down) {
            if (m) { hkHeldMods_ |= m; return true; }
            if (vk == VK_ESCAPE && hkHeldMods_ == 0) hkCancelRequested_ = true;
            else if (hkHeldMods_ != 0) { hkGotMods_ = hkHeldMods_; hkGotVk_ = vk; hkResultReady_ = true; }
            if (vk < 256) swallowedDown_.set(vk);               // its key-up gets eaten too (see below)
            return true;
        }
    }

    // A key-up always follows the fate of its key-down: if we ate the press,
    // eat the release too, so no app is left thinking a key is stuck down.
    if (!down) {
        // The L of the Alt+L that opened the box: Windows already saw that key-down, so its
        // key-up must reach Windows too -- swallowing it leaves L "held down" forever in the
        // system's key state, which made a lone Alt press look like Alt+L.
        if (vk == 'L' && suppressL_) { suppressL_ = false; return false; }
        if ((int)vk == INSPECT_VK && inspectHeld_) { inspectHeld_ = false; return true; } // the Alt+; we ate
        if (vk < 256 && swallowedDown_.test(vk)) { swallowedDown_.reset(vk); return true; }
        return false;
    }
    // Settings > Tray: typing into the address / code field. Every key is eaten while a field has focus (click elsewhere, Esc or
    // Enter ends it). Layout-proof: digits come from the key itself, the rest through the current layout when that gives ASCII.
    if (fieldFocus_ != 0 && settingsOpen_) {
        switch (vk) {                                                                        // modifiers pass through (they are read with GetAsyncKeyState below)
            case VK_SHIFT: case VK_LSHIFT: case VK_RSHIFT: case VK_CONTROL: case VK_LCONTROL: case VK_RCONTROL:
            case VK_MENU: case VK_LMENU: case VK_RMENU: case VK_LWIN: case VK_RWIN: return false;
            default: break;
        }
        if (vk < 256) swallowedDown_.set(vk);
        std::wstring& txt = (fieldFocus_ == 1) ? ipText_ : codeText_;
        const size_t maxLen = fieldFocus_ == 1 ? 21 : 6;
        const bool digitsOnly = fieldFocus_ == 2;
        const bool shift = held(VK_SHIFT), ctrl = held(VK_CONTROL);
        if (vk == VK_ESCAPE) hkCancelRequested_ = true;                                      // an eaten key never shows in GetAsyncKeyState: tell the tick (pollHotkeyCapture)
        else if (vk == VK_RETURN) connectRequested_ = true;
        else if (vk == VK_TAB) fieldFocus_ = (fieldFocus_ == 1) ? 2 : 1;
        else if (vk == VK_BACK) { if (!txt.empty()) txt.pop_back(); }
        else if (vk == VK_DELETE) txt.clear();
        else if (ctrl && vk == 'V') { for (wchar_t ch : clipboardForField(digitsOnly)) if (txt.size() < maxLen) txt += ch; }
        else if (!ctrl && !held(VK_MENU)) {
            wchar_t ch = 0;
            if (vk >= '0' && vk <= '9' && !shift) ch = (wchar_t)vk;
            else if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) ch = (wchar_t)(L'0' + (vk - VK_NUMPAD0));
            else if (!digitsOnly) {
                BYTE ks[256] = {}; if (shift) ks[VK_SHIFT] = 0x80;
                wchar_t tb[4] = {};
                const HKL layout = GetKeyboardLayout(GetWindowThreadProcessId(GetForegroundWindow(), nullptr));
                if (ToUnicodeEx(vk, k->scanCode, ks, tb, 4, 4, layout) == 1) {
                    const wchar_t t0 = tb[0];
                    if ((t0 >= L'a' && t0 <= L'z') || (t0 >= L'A' && t0 <= L'Z') || t0 == L'.' || t0 == L':' || t0 == L'-') ch = (wchar_t)towlower(t0);
                }
                if (!ch) {                                                                   // non-Latin layout (Hebrew ...): fall back to the US key positions
                    if (vk == VK_OEM_PERIOD || vk == VK_DECIMAL) ch = L'.';
                    else if (vk == VK_OEM_1 && shift) ch = L':';
                    else if (vk == VK_OEM_MINUS && !shift) ch = L'-';
                    else if (vk >= 'A' && vk <= 'Z') ch = (wchar_t)(vk - 'A' + L'a');
                }
            }
            if (ch && txt.size() < maxLen) txt += ch;
        }
        return true;
    }
    // The tray's own shortcut (Settings > Tray): same treatment as Mission Control's -- eaten here so no other program sees it.
    if (!hkCapturing_ && trayHotkeyEnabled_ && vk == trayHkVk_ && blinds_ == Blinds::None) {
        UINT have = 0;
        if (held(VK_CONTROL)) have |= MOD_CONTROL;
        if (held(VK_MENU))    have |= MOD_ALT;
        if (held(VK_SHIFT))   have |= MOD_SHIFT;
        if (held(VK_LWIN) || held(VK_RWIN)) have |= MOD_WIN;
        if (have == trayHkMods_) {
            const bool first = (vk < 256) && !swallowedDown_.test(vk);
            if (vk < 256) swallowedDown_.set(vk);
            if (first) {
                trayToggleRequested_ = true;                  // the tick opens / closes it
                if (trayHkMods_ & MOD_ALT) maskAltTap();
            }
            return true;
        }
    }

    // The global hotkey lives HERE, not in the poll: a polled key still reaches
    // the focused app (Notepad would type the "l"), the way a real Windows hotkey
    // (Win+D) never does. So Alt+L is eaten outright -- key-down now, key-up via
    // swallowedDown_ -- and the tick is told to open the box. Ctrl/Win combos
    // pass through (Ctrl+Alt is AltGr, i.e. real typing on some layouts).
    if (vk == 'L' && mode_ != Mode::Active && blinds_ == Blinds::None &&
        held(VK_MENU) && !held(VK_CONTROL) && !held(VK_LWIN) && !held(VK_RWIN)) {
        hotkeyRequested_ = true;
        swallowedDown_.set('L');
        return true;
    }

    // Mission Control's hotkey: handled here too, for the same reason as Alt+L -- a hook sees the key before any program
    // that has registered the same combination (graphics-driver overlays love Alt+R), so it always works. The exact modifier
    // set must match. Key-repeat is eaten without toggling again; the key-up goes with the key-down (swallowedDown_).
    if (!hkCapturing_ && missioncontrol_enabled() && vk == missioncontrol_hotkey_vk() && blinds_ == Blinds::None) {
        const UINT want = missioncontrol_hotkey_mods();
        UINT have = 0;
        if (held(VK_CONTROL)) have |= MOD_CONTROL;
        if (held(VK_MENU))    have |= MOD_ALT;
        if (held(VK_SHIFT))   have |= MOD_SHIFT;
        if (held(VK_LWIN) || held(VK_RWIN)) have |= MOD_WIN;
        if (have == want) {
            const bool first = (vk < 256) && !swallowedDown_.test(vk);
            if (vk < 256) swallowedDown_.set(vk);
            if (first) {
                missioncontrol_toggle();
                if (want & MOD_ALT) maskAltTap();             // a lone Alt release must not open the foreground app's menu bar
            }
            return true;
        }
    }

    // Alt+; = "inspect": same treatment. inspectHeld_ (not swallowedDown_, which the
    // no-key-held safety net in maintainHooks clears) makes key-repeat a no-op so holding
    // the keys can't toggle the popup open and shut.
    if ((int)vk == INSPECT_VK && mode_ != Mode::Active && blinds_ == Blinds::None &&
        held(VK_MENU) && !held(VK_CONTROL) && !held(VK_LWIN) && !held(VK_RWIN)) {
        inspectLastSeen_ = nowSec();
        if (!inspectHeld_) { inspectHeld_ = true; inspectRequested_ = true; }
        return true;
    }

    // Not the notch's own typing: the brain may be learning how the user answers the chat that just notified them.
    // (Cheap unless exactly that is going on; nothing is stored raw, see Suggest.h.)
    if (mode_ != Mode::Active && suggestOn())
        suggest_.onKeyDown(vk, k->scanCode, held(VK_SHIFT), held(VK_CONTROL), held(VK_MENU));

    if (mode_ != Mode::Active) return false;

    switch (vk) { // modifiers always pass through untouched
        case VK_SHIFT: case VK_LSHIFT: case VK_RSHIFT:
        case VK_CONTROL: case VK_LCONTROL: case VK_RCONTROL:
        case VK_MENU: case VK_LMENU: case VK_RMENU:
        case VK_LWIN: case VK_RWIN: case VK_CAPITAL:
            return false;
    }
    auto eat = [&]() { if (vk < 256) swallowedDown_.set(vk); return true; };

    bool ctrl = held(VK_CONTROL), alt = held(VK_MENU), win = held(VK_LWIN) || held(VK_RWIN);

    // The Alt+L that opened the box: never let its L (or key-repeat) become text.
    if (vk == 'L' && suppressL_) return true;              // key-repeat of the opening L: hide it, no bookkeeping
    if (vk == 'L' && alt && !ctrl) return eat();           // a second Alt+L while open: swallow the pair

    if (win) return false;                 // Win+anything belongs to the OS
    if (alt && !ctrl) return false;        // Alt+Tab etc. (Ctrl+Alt is AltGr = real typing)
    if (ctrl && !alt) {                    // Ctrl combos: paste is ours, the rest pass through
        if (vk != 'V') return false;
        for (wchar_t ch : clipboardText()) keyQueue_.push_back({ 0, ch });
        return eat();
    }

    if (vk == VK_ESCAPE || vk == VK_RETURN || vk == VK_BACK) {
        keyQueue_.push_back({ (int)vk, 0 });
        return eat();
    }

    // Translate through the layout of whatever window has focus (so Hebrew,
    // English, etc. all type correctly). Flag 4 = don't disturb dead-key state.
    BYTE ks[256] = {};
    ks[VK_SHIFT] = held(VK_SHIFT) ? 0x80 : 0;
    ks[VK_LSHIFT] = held(VK_LSHIFT) ? 0x80 : 0;
    ks[VK_RSHIFT] = held(VK_RSHIFT) ? 0x80 : 0;
    ks[VK_CONTROL] = ctrl ? 0x80 : 0;
    ks[VK_MENU] = alt ? 0x80 : 0;
    ks[VK_CAPITAL] = (BYTE)(GetKeyState(VK_CAPITAL) & 1);
    HWND fg = GetForegroundWindow();
    HKL hkl = GetKeyboardLayout(fg ? GetWindowThreadProcessId(fg, nullptr) : 0);
    wchar_t buf[8] = {};
    int n = ToUnicodeEx(vk, k->scanCode, ks, buf, 8, 4, hkl);
    for (int i = 0; i < n; ++i) keyQueue_.push_back({ 0, buf[i] });
    return eat(); // typing mode: everything else (arrows, F-keys, dead keys) is swallowed silently
}

void Overlay::drainKeys() {
    if (keyQueue_.empty()) return;
    auto q = std::move(keyQueue_);
    keyQueue_.clear();
    for (const auto& e : q) {
        if (mode_ != Mode::Active) break;
        if (e.vk) onKeyDown((WPARAM)e.vk); else onChar(e.ch);
    }
}

bool Overlay::ensureKbHook() {
    s_instance_ = this;
    if (!kbHook_) kbHook_ = SetWindowsHookExW(WH_KEYBOARD_LL, KbHookProc, GetModuleHandleW(nullptr), 0);
    return kbHook_ != nullptr;
}

// Keyboard hook: always on (it owns the Alt+L hotkey, the typing capture and the
// sleep guard). Mouse hook: only for the sleep guard, removed as soon as it isn't needed.
void Overlay::maintainHooks() {
    if (mode_ != Mode::Active) {
        suppressL_ = false;
        // safety net: forget "waiting for key-up" for keys that are already physically up
        if (swallowedDown_.any())
            for (int v = 0; v < 256; ++v)
                if (swallowedDown_.test(v) && !(GetAsyncKeyState(v) & 0x8000)) swallowedDown_.reset(v);
    }
    // key-repeat re-arrives every ~30ms while Alt+; is held; if it goes quiet the key is up (its key-up was missed)
    if (inspectHeld_ && nowSec() - inspectLastSeen_ > 1.5) inspectHeld_ = false;
    bool lingering = nowSec() < hookLingerUntil_;
    bool needMouse = blinds_ == Blinds::Asleep || lingering;
    // The keyboard hook is permanent now: Alt+L has to be eaten before any app sees it.
    // (Re-install if Windows dropped it, or if it was never installed.)
    if (!kbHook_) ensureKbHook();
    if (!needMouse && mouseHook_) { UnhookWindowsHookEx(mouseHook_); mouseHook_ = nullptr; }
}

LRESULT CALLBACK Overlay::MouseHookProc(int code, WPARAM wp, LPARAM lp) {
    if (code == HC_ACTION && s_instance_) {
        auto* m = reinterpret_cast<MSLLHOOKSTRUCT*>(lp);
        if (!(m->flags & LLMHF_INJECTED) && s_instance_->swallowInput(wp == WM_MOUSEMOVE)) return 1;
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

void Overlay::installInputGuard() {
    s_instance_ = this;
    HINSTANCE hi = GetModuleHandleW(nullptr);
    if (!kbHook_) kbHook_ = SetWindowsHookExW(WH_KEYBOARD_LL, KbHookProc, hi, 0);
    if (!mouseHook_) mouseHook_ = SetWindowsHookExW(WH_MOUSE_LL, MouseHookProc, hi, 0);
}

void Overlay::removeInputGuard() {
    if (kbHook_) { UnhookWindowsHookEx(kbHook_); kbHook_ = nullptr; }
    if (mouseHook_) { UnhookWindowsHookEx(mouseHook_); mouseHook_ = nullptr; }
}
