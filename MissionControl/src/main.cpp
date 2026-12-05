// Mission Control for Windows - C++ / OpenGL edition (1:1 port of mission_control.pyw)
// Hotkey Alt+R | Tray icon | TCP 59872 (toggle) and 59873 (trackpad) - compatible with the original.
// System headers first (global scope), then everything of Mission Control's own
// goes in namespace `missioncontrol` so its names can't clash with Notch's when
// both are linked into one exe. The project headers re-include these (no-ops).
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <dwmapi.h>
#include <algorithm>
namespace Gdiplus { using std::min; using std::max; }
#include <gdiplus.h>
#include <string>
#include <vector>
#include <map>
#include <set>
#include <array>
#include <memory>
#include <mutex>
#include <atomic>
#include <thread>
#include <functional>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <optional>
#include <tuple>
#include <condition_variable>
#include <GL/gl.h>
#include <windowsx.h>
#include <shldisp.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#include "NotchSettings.h"   // Notch/: the Settings popup's persisted switches (found via the Notch include dir)

namespace missioncontrol {
#include "common.h"
#include "wincap.h"
#include "gfx.h"

static const wchar_t* WND_CLASS = L"MissionControlGL";
static const int      TOGGLE_PORT = 59872, TRACKPAD_PORT = 59873;
static const UINT     WM_TRAYMSG = WM_APP + 1;

struct CardData {
    WinInfo win; Pos pos; double cx, cy, cw, ch;
    GLuint tex_id = 0, label_tex = 0; int label_w = 0, label_h = 0; double hover = 0.0; bool pinned = false;
    CardData(const WinInfo& w, const Pos& p, bool pin)
        : win(w), pos(p), cx(p.from_x), cy(p.from_y), cw(p.from_w), ch(p.from_h), pinned(pin) {}
};
using CardPtr = std::shared_ptr<CardData>;

struct FullLayout { std::vector<WinInfo> wins; std::vector<Pos> pos; std::vector<Monitor> mons; Rect4 area; };

class MissionControl;
static MissionControl* g_mc = nullptr;
// Master switch (Notch's Settings popup). Off = no hotkey, no tray icon, no trackpad / socket triggers, and it
// closes if it is showing. The window thread itself keeps running so turning it back on is instant.
static std::atomic<bool> g_enabled{true};
// The Show / Hide hotkey (Notch's Settings popup can change it). MOD_* bits + a virtual-key code; default Alt+R.
static std::atomic<UINT> g_hk_mods{MOD_ALT}, g_hk_vk{'R'};
// "Which windows" / "Which screens" (they used to live in a gear panel inside Mission Control; now in Notch's Settings popup).
// Mirrors of MissionControl::settings that the Notch thread may read; the real values are only touched on the MC thread.
static std::atomic<bool> g_win_visible_only{false}, g_screen_main_only{false};

class MissionControl {
public:
    // window / GL
    HWND hwnd = nullptr; HDC hdc = nullptr; HGLRC rc = nullptr;
    int sw = 0, sh = 0, vx = 0, vy = 0; double dpi_scale = 1.0;
    std::vector<Monitor> mons; Settings settings;
    GLuint card_prog = 0, bg_prog = 0, ov_prog = 0, bg_vao = 0, bg_vbo = 0, card_vao = 0, card_vbo = 0, ov_vao = 0, ov_vbo = 0, bg_tex = 0;
    bool running = true;

    // state
    std::atomic<bool> visible{false}, scrubbing{false};
    double alpha = 0.0; std::vector<CardPtr> cards; std::map<std::string, bool> pins;
    std::map<HWND, ImagePtr> thumb_cache; std::mutex thumb_mtx;
    std::mutex layout_mtx; bool layout_busy = false;
    int anim_dir = 0; double anim_start = 0; std::vector<std::array<double, 4>> anim_from, anim_to; std::function<void()> anim_done;
    double scrub_t = 0, dismiss_t = 0; bool dismissing = false;
    CardPtr drag_card; double drag_ox = 0, drag_oy = 0; bool dragging = false; int press_x = 0, press_y = 0;
    bool solo_pull = false, pull_minimize_started = false; double pull_fade_from = 1, pull_fade_to = 1, pull_fade_start = 0;
    double drag_target_x = 0, drag_target_y = 0, drag_vel_x = 0, drag_vel_y = 0, drag_started_at = 0, drag_start_x = 0, drag_start_y = 0;
    bool drag_orig_has_mon = false; int drag_orig_mon[4] = {0, 0, 0, 0};
    std::string edge_candidate; double edge_entered_at = 0; std::optional<Monitor> solo_monitor;
    std::vector<std::pair<HWND, bool>> solo_minimized; std::mutex solo_mtx; std::atomic<bool> solo_cancel{false};
    bool pull_fading_back = false;
    std::vector<std::array<double, 4>> drag_slots; std::vector<CardPtr> card_order; // kept for parity
    std::shared_ptr<Image> pending_wp; std::mutex wp_mtx; std::string wp_key;
    std::vector<std::function<void()>> action_queue; std::mutex action_mtx;
    bool close_btn_hovered = false;
    // popup
    bool popup_open = false; double popup_alpha = 0, popup_scale = 0.85, popup_anim_t = 0; bool popup_cancel_hov = false, popup_confirm_hov = false;
    std::map<std::pair<bool, bool>, Tex> popup_cache;
    int relayout_token = 0;
    std::optional<Tex> pin_tex, close_tex[2];
    double last_frame = 0; double frame_dt = 0;
    std::map<HWND, double> fs_snap_at; std::mutex fs_snap_mtx;   // throttle for fullscreen window snapshots
    double release_at = 0;   // when the dragged card was dropped (its lift scale eases back to 1 over the zoom)
    std::atomic<bool> activation_busy{false};   // the picked window is still being restored/placed/focused behind the overlay

    // ── init ─────────────────────────────────────────────────────────────────
    bool init(HINSTANCE hi) {
        settings = load_settings(); mons = get_monitors();
        Rect4 area; active_area(mons, settings, area); vx = area.x; vy = area.y; sw = area.w; sh = area.h;
        WNDCLASSEXW wc{}; wc.cbSize = sizeof wc; wc.style = CS_OWNDC; wc.lpfnWndProc = &MissionControl::WndProc;
        wc.hInstance = hi; wc.hCursor = LoadCursorW(nullptr, IDC_ARROW); wc.lpszClassName = WND_CLASS;
        RegisterClassExW(&wc);
        // 1px shorter than the screen so DWM never treats it as exclusive fullscreen (same trick as the Python)
        hwnd = CreateWindowExW(0, WND_CLASS, L"Mission Control", WS_POPUP, vx, vy, sw, sh - 1, nullptr, nullptr, hi, nullptr);
        if (!hwnd) return false;
        hdc = GetDC(hwnd);
        PIXELFORMATDESCRIPTOR pfd{}; pfd.nSize = sizeof pfd; pfd.nVersion = 1;
        pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
        pfd.iPixelType = PFD_TYPE_RGBA; pfd.cColorBits = 32; pfd.cAlphaBits = 8; pfd.iLayerType = PFD_MAIN_PLANE;
        int pf = ChoosePixelFormat(hdc, &pfd); SetPixelFormat(hdc, pf, &pfd);
        HGLRC legacy = wglCreateContext(hdc); wglMakeCurrent(hdc, legacy);
        typedef HGLRC(WINAPI * PFNCTX)(HDC, HGLRC, const int*);
        auto createAttribs = (PFNCTX)wglGetProcAddress("wglCreateContextAttribsARB");
        const int attrs[] = {0x2091, 3, 0x2092, 3, 0x9126, 0x00000001, 0};
        rc = createAttribs ? createAttribs(hdc, nullptr, attrs) : nullptr;
        if (!rc) { MessageBoxW(nullptr, L"OpenGL 3.3 core is not available.", L"Mission Control", MB_ICONERROR); return false; }
        wglMakeCurrent(nullptr, nullptr); wglDeleteContext(legacy); wglMakeCurrent(hdc, rc);
        load_gl_functions();
        // DPI scale (SDL was in physical-pixel mode, so the Python used GetDpiForSystem)
        dpi_scale = GetDpiForSystem() / 96.0; g_UI_SCALE = dpi_scale;
        LONG ex = GetWindowLongW(hwnd, GWL_EXSTYLE); SetWindowLongW(hwnd, GWL_EXSTYLE, ex | WS_EX_LAYERED);
        SetLayeredWindowAttributes(hwnd, 0, 255, LWA_ALPHA);
        SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        ShowWindow(hwnd, SW_HIDE);
        ensure_window_rect();

        glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        card_prog = compile_program(CARD_VERT, CARD_FRAG);
        bg_prog = compile_program(BG_VERT, BG_FRAG);
        ov_prog = compile_program(CARD_VERT, OVERLAY_FRAG);   // overlay vertex shader == card vertex shader
        const float bgv[16] = {-1, -1, 0, 0, 1, -1, 1, 0, -1, 1, 0, 1, 1, 1, 1, 1};
        make_vao(bg_vao, bg_vbo, bgv, GL_STATIC_DRAW);
        const float dummy[16] = {0};
        make_vao(card_vao, card_vbo, dummy, GL_DYNAMIC_DRAW);
        make_vao(ov_vao, ov_vbo, dummy, GL_DYNAMIC_DRAW);

        pins = load_pins();
        wglMakeCurrent(hdc, rc);
        std::thread([this] { precache_wp(); }).detach();
        std::thread([this] { precache_layout(); }).detach();
        std::thread([this] { snapshot_keeper(); }).detach();
        start_event_hooks();
        dlog("=== started: build with fullscreen-window support (v2) ===");
        return true;
    }
    static void make_vao(GLuint& vao, GLuint& vbo, const float* data, GLenum usage) {
        glGenVertexArrays(1, &vao); glGenBuffers(1, &vbo); glBindVertexArray(vao); glBindBuffer(GL_ARRAY_BUFFER, vbo);
        glBufferData(GL_ARRAY_BUFFER, 16 * sizeof(float), data, usage);
        glEnableVertexAttribArray(0); glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 16, (void*)0);
        glEnableVertexAttribArray(1); glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 16, (void*)8);
        glBindVertexArray(0);
    }

    // ── queue ────────────────────────────────────────────────────────────────
    void queue(std::function<void()> fn) { std::lock_guard<std::mutex> l(action_mtx); action_queue.push_back(std::move(fn)); }

    // ── snapshot keeper / event hooks ────────────────────────────────────────
    void put_thumb(HWND h, ImagePtr im) { std::lock_guard<std::mutex> l(thumb_mtx); thumb_cache[h] = im; }
    ImagePtr get_thumb(HWND h) { std::lock_guard<std::mutex> l(thumb_mtx); auto it = thumb_cache.find(h); return it == thumb_cache.end() ? nullptr : it->second; }
    bool have_thumb(HWND h) { std::lock_guard<std::mutex> l(thumb_mtx); return thumb_cache.count(h) > 0; }

    // Fullscreen windows (games, F11 video) are snapshotted at most every `every` seconds so the keeper never hitches them.
    bool fs_snap_due(HWND h, double every) {
        std::lock_guard<std::mutex> l(fs_snap_mtx); double t = now_s();
        auto it = fs_snap_at.find(h); if (it != fs_snap_at.end() && t - it->second < every) return false;
        fs_snap_at[h] = t; return true;
    }
    // Just before the overlay appears: grab the foreground fullscreen window straight from the screen
    // (PrintWindow returns black for many exclusive-fullscreen apps), so its card starts out identical to what is on screen.
    void snap_fullscreen_foreground(const std::vector<WinInfo>& wins) {
        HWND fg = GetForegroundWindow(); if (!fg || fg == hwnd) return;
        for (auto& w : wins) if (w.hwnd == fg && w.fullscreen) {
            auto img = capture_thumb(fg, false, true); if (img) put_thumb(fg, img); return; }
    }
    void snapshot_keeper() {
        sleep_s(3.0); int tick = 9;
        for (;;) {
            sleep_s(tick != 9 ? 2.0 : 0.1); tick++;
            try {
                if (visible || scrubbing || !hwnd) continue;
                HWND fg = GetForegroundWindow();
                if (fg && fg != hwnd && IsWindowVisible(fg) && !IsIconic(fg) && !is_cloaked(fg) &&
                    !SKIP_TITLES.count(win_text(fg)) && (!is_fullscreen(fg) || fs_snap_due(fg, 15.0))) {
                    auto img = capture_thumb(fg, false, true); if (img) put_thumb(fg, img);
                }
                if (tick % 2 == 0) {
                    std::vector<HWND> ws;
                    for (auto& w : get_open_windows(get_monitors())) if (!w.minimised && w.hwnd != fg && (!w.fullscreen || fs_snap_due(w.hwnd, 15.0))) ws.push_back(w.hwnd);
                    if (!ws.empty() && !(visible || scrubbing)) {
                        std::vector<ImagePtr> res(ws.size());
                        parallel_for(ws.size(), 6, [&](size_t i) { res[i] = capture_thumb(ws[i]); });
                        for (size_t i = 0; i < ws.size(); i++) if (res[i] && !(visible || scrubbing)) put_thumb(ws[i], res[i]);
                    }
                }
            } catch (...) {}
        }
    }
    void snap_now(HWND h) {
        try {
            if (!h || h == hwnd || visible || scrubbing || !IsWindow(h) || !IsWindowVisible(h) || IsIconic(h) || is_cloaked(h)) return;
            if (SKIP_TITLES.count(win_text(h))) return;
            if (is_toolwindow(h)) return;
            if (is_fullscreen(h) && !fs_snap_due(h, 5.0)) return;
            HWND fg = GetForegroundWindow();
            auto img = capture_thumb(h, false, h == fg); if (img) put_thumb(h, img);
        } catch (...) {}
    }
    void snap_after(HWND h, std::vector<double> delays) {
        for (double d : delays) { sleep_s(d); if (GetForegroundWindow() != h) return; snap_now(h); }
    }
    static void CALLBACK WinEventProc(HWINEVENTHOOK, DWORD ev, HWND h, LONG obj, LONG, DWORD, DWORD) {
        try {
            if (obj != 0 || !h || !g_mc) return;
            if (ev == 0x0016) g_mc->snap_now(h);
            else if (ev == 0x0003) std::thread([h] { g_mc->snap_after(h, {0.5, 1.5}); }).detach();
        } catch (...) {}
    }
    void start_event_hooks() {
        std::thread([] {
            SetWinEventHook(0x0003, 0x0003, nullptr, WinEventProc, 0, 0, 0 /*OUTOFCONTEXT*/);
            SetWinEventHook(0x0016, 0x0016, nullptr, WinEventProc, 0, 0, 0);
            MSG m; while (GetMessageW(&m, nullptr, 0, 0) > 0) { TranslateMessage(&m); DispatchMessageW(&m); }
        }).detach();
    }

    // ── pre-cache ────────────────────────────────────────────────────────────
    void precache_wp() {
        try {
            auto all = get_monitors(); Rect4 a; auto used = active_area(all, settings, a);
            std::wstring path = get_wallpaper_path(); long long mt = 0;
            if (!path.empty()) { std::error_code ec; mt = (long long)fs::last_write_time(path, ec).time_since_epoch().count(); }
            std::string key = w2u(path) + "|" + std::to_string(mt);
            for (auto& m : used) key += "|" + std::to_string(m.l) + "," + std::to_string(m.t) + "," + std::to_string(m.r) + "," + std::to_string(m.b);
            { std::lock_guard<std::mutex> l(wp_mtx); if (key == wp_key && bg_tex && !pending_wp) return; }
            auto img = load_wallpaper_composite(used, a.x, a.y, a.w, a.h);
            if (img) { std::lock_guard<std::mutex> l(wp_mtx); wp_key = key; pending_wp = img; }
        } catch (...) {}
    }
    void ensure_window_rect() {
        if (!hwnd) return; RECT r; GetWindowRect(hwnd, &r);
        if (r.left != vx || r.top != vy || r.right != vx + sw || r.bottom != vy + sh - 1)
            SetWindowPos(hwnd, HWND_TOPMOST, vx, vy, sw, sh - 1, SWP_NOACTIVATE);
    }
    void sync_monitors(const std::vector<Monitor>& m, const Rect4& a) {
        mons = m;
        if (a.x == vx && a.y == vy && a.w == sw && a.h == sh) return;
        vx = a.x; vy = a.y; sw = a.w; sh = a.h; ensure_window_rect();
        { std::lock_guard<std::mutex> l(wp_mtx); wp_key.clear(); }
        std::thread([this] { precache_wp(); }).detach();
    }
    Rect4 primary_rect() {
        for (auto& m : mons) if (m.primary) return {m.l - vx, m.t - vy, m.r - m.l, m.b - m.t};
        auto& m = mons[0]; return {m.l - vx, m.t - vy, m.r - m.l, m.b - m.t};
    }
    void ui_center(int& x, int& y) { Rect4 r = primary_rect(); x = r.x + r.w / 2; y = r.y + r.h / 2; }

    FullLayout compute_full_layout() {
        FullLayout out; out.mons = get_monitors();
        Settings st = settings; Rect4 area; auto used = active_area(out.mons, st, area); out.area = area;
        bool main_only = st.screen_mode == "main";
        auto wins = get_open_windows(out.mons, true);
        if (st.window_mode == "visible") { std::vector<WinInfo> f; for (auto& w : wins) if (!w.minimised) f.push_back(w); wins = f; }
        PosCache pc = load_layout_pos_cache();
        for (size_t mi = 0; mi < used.size(); mi++) {
            auto& m = used[mi]; int mw = m.r - m.l, mh = m.b - m.t; std::vector<WinInfo> local;
            for (auto& w : wins) {
                if (!main_only && w.mon != (int)mi) continue;
                WinInfo w2 = w; w2.rect[0] -= m.l; w2.rect[1] -= m.t; w2.rect[2] -= m.l; w2.rect[3] -= m.t; local.push_back(w2);
            }
            if (local.empty()) continue;
            std::vector<Pos> ll; compute_layout(local, mw, mh, pc, ll);
            int ox = m.l - area.x, oy = m.t - area.y;
            for (auto& pz : ll) { pz.from_x += ox; pz.to_x += ox; pz.from_y += oy; pz.to_y += oy;
                                  pz.has_mon = true; pz.mon[0] = ox; pz.mon[1] = oy; pz.mon[2] = mw; pz.mon[3] = mh; }
            for (auto& w : local) out.wins.push_back(w); for (auto& p : ll) out.pos.push_back(p);
        }
        std::set<std::string> live; for (auto& w : wins) live.insert(std::to_string((unsigned long long)(uintptr_t)w.hwnd));
        PosCache kept; for (auto& kv : pc) if (live.count(kv.first)) kept[kv.first] = kv.second;
        save_layout_pos_cache(kept);
        return out;
    }
    void precache_layout() {
        { std::lock_guard<std::mutex> l(layout_mtx); if (layout_busy) return; layout_busy = true; }
        try {
            auto fl = compute_full_layout();
            std::set<HWND> hs; for (auto& w : fl.wins) hs.insert(w.hwnd);
            std::map<HWND, ImagePtr> nc;
            { std::lock_guard<std::mutex> l(thumb_mtx); for (auto& kv : thumb_cache) if (hs.count(kv.first)) nc[kv.first] = kv.second; }
            for (auto& w : fl.wins) {
                ImagePtr img = (w.minimised || w.fullscreen) ? nullptr : capture_thumb(w.hwnd);   // fullscreen: keep the keeper's throttled snapshot (no grab right as the user returns to a game)
                if (!img) { auto it = nc.find(w.hwnd); if (it != nc.end()) img = it->second; }
                if (!img) img = load_thumb_disk(w.hwnd);
                if (img) nc[w.hwnd] = img;
            }
            { std::lock_guard<std::mutex> l(thumb_mtx); thumb_cache = nc; }
        } catch (...) {}
        std::lock_guard<std::mutex> l(layout_mtx); layout_busy = false;
    }

    // ── show / hide ──────────────────────────────────────────────────────────
    void show_window_clean() {
        if (!hwnd) return; ensure_window_rect();
        HWND fgw = GetForegroundWindow(); DWORD ft = fgw ? GetWindowThreadProcessId(fgw, nullptr) : 0, ct = GetCurrentThreadId();
        if (ft && ft != ct) AttachThreadInput(ft, ct, TRUE);
        SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
        ShowWindow(hwnd, SW_SHOW); SetForegroundWindow(hwnd); BringWindowToTop(hwnd);
        if (ft && ft != ct) AttachThreadInput(ft, ct, FALSE);
    }
    void show() {
        if (visible || !g_enabled) return; visible = true;
        std::thread([this] {
            auto fl = std::make_shared<FullLayout>(compute_full_layout());
            snap_fullscreen_foreground(fl->wins);
            refresh_thumbs_now(fl->wins, 0.3);
            queue([this, fl] {
                sync_monitors(fl->mons, fl->area); build_cards(fl->wins, fl->pos); apply_thumb_cache();
                show_window_clean(); start_anim_in();
                std::thread([this] { load_thumbs(); }).detach();
            });
        }).detach();
    }
    void hide() {
        if (!visible) return; visible = false;
        start_anim_out([this] { finish_hide(); });
    }
    // The overlay is only removed once the picked window is really on screen underneath it, so the zoom ends on the
    // live window instead of on a gap that Windows then fills with its own (default) animation.
    void finish_hide() {
        if (!activation_busy) { after_hide(); return; }
        std::thread([this] {
            for (int i = 0; i < 150 && activation_busy; i++) sleep_s(0.01);
            DwmFlush();
            queue([this] { after_hide(); });
        }).detach();
    }
    // Re-aim a card that is already zooming (used when the window's true on-screen rect is known only after it has been restored).
    // Keeps the card exactly where it is this frame, so there is no visible jump.
    void retarget_card(const CardPtr& c, double x, double y, double w, double h) {
        c->pos.from_x = py_round(x); c->pos.from_y = py_round(y); c->pos.from_w = py_round(w); c->pos.from_h = py_round(h);
        if (anim_dir != -1) { c->cx = x; c->cy = y; c->cw = w; c->ch = h; return; }   // zoom already finished: just settle on the true rect
        double e = spring_critical(now_s() - anim_start); const double nt[4] = {x, y, w, h};
        for (size_t i = 0; i < cards.size() && i < anim_to.size(); i++) if (cards[i] == c) {
            double cur[4] = {c->cx, c->cy, c->cw, c->ch};
            for (int k = 0; k < 4; k++) { if (e < 0.97) anim_from[i][k] = (cur[k] - nt[k] * e) / (1.0 - e); else anim_from[i][k] = cur[k]; anim_to[i][k] = nt[k]; }
        }
    }
    // Overlay coordinates of a screen-space window rect -> set as the card's zoom target.
    void aim_card_at_screen_rect(const CardPtr& c, const RECT& r) {
        c->pos.from_x = r.left - vx; c->pos.from_y = r.top - vy; c->pos.from_w = std::max<int>(r.right - r.left, 80); c->pos.from_h = std::max<int>(r.bottom - r.top, 50);
    }
    void toggle() { if (!g_enabled) return; if (visible) hide(); else show(); }
    void after_hide() {
        free_textures(); cards.clear(); drag_slots.clear(); card_order.clear();
        drag_card = nullptr; dragging = false; solo_pull = false; edge_candidate.clear(); solo_monitor.reset();
        solo_minimized.clear(); pull_fading_back = false; release_at = 0; close_btn_hovered = false;
        if (hwnd) ShowWindow(hwnd, SW_HIDE);
        std::thread([this] { precache_wp(); }).detach(); std::thread([this] { precache_layout(); }).detach();
    }
    void free_textures() {
        std::vector<GLuint> ids;
        for (auto& c : cards) { if (c->tex_id) { ids.push_back(c->tex_id); c->tex_id = 0; } if (c->label_tex) { ids.push_back(c->label_tex); c->label_tex = 0; } }
        if (!ids.empty()) glDeleteTextures((GLsizei)ids.size(), ids.data());
    }
    void build_cards(const std::vector<WinInfo>& wins, const std::vector<Pos>& layout) {
        free_textures(); cards.clear();
        for (size_t i = 0; i < wins.size(); i++) {
            auto cd = std::make_shared<CardData>(wins[i], layout[i], pins.count(exe_key(wins[i].exe)) > 0);
            try {
                std::wstring title = wins[i].title; if (title.size() > 40) title = title.substr(0, 38) + L"\u2026";
                Tex t = make_label_tex(title); cd->label_tex = t.id; cd->label_w = t.w; cd->label_h = t.h;
            } catch (...) {}
            cards.push_back(cd);
        }
        drag_slots.clear(); for (auto& p : layout) drag_slots.push_back({(double)p.to_x, (double)p.to_y, (double)p.w, (double)p.h});
        card_order = cards;
        std::stable_sort(cards.begin(), cards.end(), [](const CardPtr& a, const CardPtr& b) { return -a->win.z_index < -b->win.z_index; });
    }
    void refresh_thumbs_now(const std::vector<WinInfo>& wins, double budget) {
        std::vector<HWND> todo;
        for (auto& w : wins) if (!w.minimised && !have_thumb(w.hwnd) && !load_thumb_disk(w.hwnd)) todo.push_back(w.hwnd);
        if (todo.empty()) return;
        struct St { std::mutex m; std::condition_variable cv; std::vector<HWND> todo; std::map<HWND, ImagePtr> res; size_t done = 0; std::atomic<size_t> idx{0}; };
        auto st = std::make_shared<St>(); st->todo = todo;
        size_t workers = std::min<size_t>(todo.size(), 8);
        for (size_t w = 0; w < workers; w++)
            std::thread([st] {
                for (;;) { size_t i = st->idx++; if (i >= st->todo.size()) break;
                    ImagePtr im; try { im = capture_thumb(st->todo[i]); } catch (...) {}
                    std::lock_guard<std::mutex> l(st->m); if (im) st->res[st->todo[i]] = im; st->done++; st->cv.notify_all(); }
            }).detach();
        std::unique_lock<std::mutex> l(st->m);
        st->cv.wait_for(l, std::chrono::duration<double>(budget), [&] { return st->done >= st->todo.size(); });
        for (auto& kv : st->res) put_thumb(kv.first, kv.second);
    }
    void load_thumbs() {
        auto snap = cards; if (snap.empty()) return;
        parallel_for(snap.size(), 4, [&](size_t i) { capture_one(snap[i]); });
    }
    void capture_one(const CardPtr& cd) {
        if (!(visible || scrubbing)) return;
        HWND h = cd->win.hwnd; bool mini = cd->win.minimised; ImagePtr raw; std::string src;
        if (!mini) { raw = capture_thumb(h); if (raw) src = "fresh"; }
        if (!raw) { raw = get_thumb(h); if (raw) src = "memory"; }
        if (!raw) { raw = load_thumb_disk(h); if (raw) src = "disk"; }
        if (!raw && mini) { raw = capture_thumb(h, true); if (raw) src = "minimised-print"; }
        if (!raw) { try { raw = make_placeholder(cd->win); } catch (...) {} src = "PLACEHOLDER"; }
        dlog(src + " mini=" + std::to_string((int)mini) + " exe=" + w2u(cd->win.exe) + " " + w2u(cd->win.title.substr(0, 50)));
        if (raw && (src == "memory" || src == "disk" || src == "fresh")) put_thumb(h, raw);
        if (raw && (visible || scrubbing)) {
            auto img = std::make_shared<Image>(fit_aspect(*raw, cd->win));
            queue([this, h, img] {
                CardPtr target; for (auto& c : cards) if (c->win.hwnd == h) { target = c; break; }
                if (!target) return; if (target->tex_id) glDeleteTextures(1, &target->tex_id);
                target->tex_id = upload_texture(*img); });
        }
    }
    void apply_thumb_cache() {
        for (auto& cd : cards) {
            auto raw = get_thumb(cd->win.hwnd); if (!raw) continue;
            try { if (cd->tex_id) glDeleteTextures(1, &cd->tex_id); cd->tex_id = upload_texture(fit_aspect(*raw, cd->win)); } catch (...) {}
        }
    }

    // ── animation ────────────────────────────────────────────────────────────
    void start_anim_in() {
        anim_dir = 1; anim_start = now_s(); alpha = 1.0; anim_from.clear(); anim_to.clear();
        for (auto& c : cards) { anim_from.push_back({c->cx, c->cy, c->cw, c->ch}); anim_to.push_back({(double)c->pos.to_x, (double)c->pos.to_y, (double)c->pos.w, (double)c->pos.h}); }
    }
    void start_anim_out(std::function<void()> done = nullptr) {
        anim_dir = -1; anim_start = now_s(); anim_done = done; anim_from.clear(); anim_to.clear();
        for (auto& c : cards) { anim_from.push_back({c->cx, c->cy, c->cw, c->ch}); anim_to.push_back({(double)c->pos.from_x, (double)c->pos.from_y, (double)c->pos.from_w, (double)c->pos.from_h}); }
    }
    void tick_anim() {
        if (anim_dir == 0) return;
        double t = now_s() - anim_start, e = spring_critical(t);
        alpha = 1.0;
        for (size_t i = 0; i < cards.size() && i < anim_from.size(); i++) {
            auto& f = anim_from[i]; auto& to = anim_to[i]; auto& cd = cards[i];
            cd->cx = f[0] + (to[0] - f[0]) * e; cd->cy = f[1] + (to[1] - f[1]) * e;
            cd->cw = f[2] + (to[2] - f[2]) * e; cd->ch = f[3] + (to[3] - f[3]) * e;
        }
        if (t >= SPRING_SETTLE) { int prev = anim_dir; anim_dir = 0; if (prev == -1 && anim_done) { auto cb = anim_done; anim_done = nullptr; cb(); } }
    }

    // ── scrub (trackpad) ─────────────────────────────────────────────────────
    void scrub(double t) {
        t = std::max(0.0, std::min(1.0, t));
        if (!scrubbing && !visible) {
            scrubbing = true; scrub_t = 0.0; alpha = 1.0;
            std::thread([this] {
                auto fl = std::make_shared<FullLayout>(compute_full_layout()); snap_fullscreen_foreground(fl->wins); refresh_thumbs_now(fl->wins, 0.2);
                queue([this, fl] {
                    if (!scrubbing) return;
                    sync_monitors(fl->mons, fl->area); build_cards(fl->wins, fl->pos); apply_thumb_cache(); show_window_clean();
                    std::thread([this] { load_thumbs(); }).detach(); scrub_set(scrub_t); });
            }).detach();
        }
        scrub_t = t; if (!cards.empty()) scrub_set(t);
    }
    void scrub_set(double t) {
        double e = ease_out_cubic(t);
        for (auto& cd : cards) {
            cd->cx = cd->pos.from_x + (cd->pos.to_x - cd->pos.from_x) * e; cd->cy = cd->pos.from_y + (cd->pos.to_y - cd->pos.from_y) * e;
            cd->cw = cd->pos.from_w + (cd->pos.w - cd->pos.from_w) * e;    cd->ch = cd->pos.from_h + (cd->pos.h - cd->pos.from_h) * e;
        }
    }
    void commit() { if (!scrubbing) return; scrubbing = false; visible = true; start_anim_in(); }
    void commit_fresh() { if (!scrubbing) return; scrubbing = false; visible = true; start_anim_in(); }
    void cancel() { if (!scrubbing) return; scrubbing = false; start_anim_out([this] { after_hide(); }); }
    void dismiss_scrub(double t) {
        if (!visible) return; t = std::max(0.0, std::min(1.0, t));
        if (!dismissing) { dismissing = true; dismiss_t = 0.0; }
        dismiss_t = t; double e = ease_out_cubic(t);
        for (auto& cd : cards) {
            cd->cx = cd->pos.to_x + (cd->pos.from_x - cd->pos.to_x) * e; cd->cy = cd->pos.to_y + (cd->pos.from_y - cd->pos.to_y) * e;
            cd->cw = cd->pos.w + (cd->pos.from_w - cd->pos.w) * e;       cd->ch = cd->pos.h + (cd->pos.from_h - cd->pos.h) * e;
        }
    }
    void dismiss_commit() {
        if (!dismissing) { if (visible) hide(); return; }
        dismissing = false; visible = false; start_anim_out([this] { after_hide(); });
    }
    void dismiss_cancel() { if (!dismissing) return; dismissing = false; start_anim_in(); }

    // ── drag ─────────────────────────────────────────────────────────────────
    CardPtr card_at(double x, double y) {
        for (auto it = cards.rbegin(); it != cards.rend(); ++it) { auto& cd = *it;
            if (cd->cx <= x && x <= cd->cx + cd->cw && cd->cy <= y && y <= cd->cy + cd->ch) return cd; }
        return nullptr;
    }
    struct SlideStep {
        MissionControl* mc; CardPtr card; double start, dur, sx, sy, tx, ty;
        void operator()() const {
            double t = std::min((now_s() - start) / dur, 1.0), e = ease_out_expo(t);
            card->cx = sx + (tx - sx) * e; card->cy = sy + (ty - sy) * e;
            if (t < 1.0) mc->queue(*this); }
    };
    void anim_slide(const CardPtr& card, double tx, double ty, int ms = 160) {
        queue(SlideStep{this, card, now_s(), ms / 1000.0, card->cx, card->cy, tx, ty});
    }
    double other_card_opacity() {
        if ((!dragging || !drag_card) && !pull_fading_back) return 1.0;
        double t = std::min(std::max((now_s() - pull_fade_start) / 0.24, 0.0), 1.0), eased = 1.0 - std::pow(1.0 - t, 3);
        double v = pull_fade_from + (pull_fade_to - pull_fade_from) * eased;
        if (pull_fading_back && t >= 1.0) pull_fading_back = false;
        return v;
    }
    void fade_pull_cards_to(double o) { pull_fade_from = other_card_opacity(); pull_fade_to = o; pull_fade_start = now_s(); }
    Monitor monitor_at_point(double x, double y) {
        for (auto& m : mons) if (m.l <= x && x < m.r && m.t <= y && y < m.b) return m;
        Monitor best = mons[0]; double bd = -1;
        for (auto& m : mons) { double dx = std::max({(double)m.l - x, 0.0, x - m.r}), dy = std::max({(double)m.t - y, 0.0, y - m.b});
            double d = dx * dx + dy * dy; if (bd < 0 || d < bd) { bd = d; best = m; } }
        return best;
    }
    double edge_dwell_progress() {
        if (edge_candidate.empty() || !dragging) return 0.0;
        return std::min(std::max((now_s() - edge_entered_at) / 1.0, 0.0), 1.0);
    }
    void update_edge_dwell() {
        if (solo_pull) return; auto& card = drag_card;
        double left = vx + drag_target_x, top = vy + drag_target_y, right = left + card->cw, bottom = top + card->ch;
        Monitor m = monitor_at_point((left + right) / 2, (top + bottom) / 2);
        card->pos.has_mon = true; card->pos.mon[0] = m.l - vx; card->pos.mon[1] = m.t - vy; card->pos.mon[2] = m.r - m.l; card->pos.mon[3] = m.b - m.t;
        double gl = std::max(0.0, left - m.l), gr = std::max(0.0, m.r - right), gt = std::max(0.0, top - m.t), gb = std::max(0.0, m.b - bottom);
        std::string edge = "left"; double best = gl;
        if (gr < best) { best = gr; edge = "right"; } if (gt < best) { best = gt; edge = "top"; } if (gb < best) { best = gb; edge = "bottom"; }
        double zone = (edge == "left" || edge == "right") ? std::min((m.r - m.l) * 0.28, std::max(120.0, (m.r - m.l) * 0.15))
                                                          : std::min((m.b - m.t) * 0.28, std::max(100.0, (m.b - m.t) * 0.16));
        if (best > zone) { edge_candidate.clear(); edge_entered_at = 0.0; return; }
        if (edge != edge_candidate || !solo_monitor || !(m == *solo_monitor)) {
            edge_candidate = edge; solo_monitor = m; edge_entered_at = now_s(); return; }
        if (now_s() - edge_entered_at >= 1.0) begin_solo_pull(edge, m);
    }
    void step_drag_spring(double dt) {
        if (!dragging || !drag_card) return;
        const double omega = 30.0, damping = 0.82; dt = std::min(std::max(dt, 0.0), 0.04);
        double dw = omega * damping, freq = omega * std::sqrt(1.0 - damping * damping);
        double decay = std::exp(-dw * dt), sn = std::sin(freq * dt), cs = std::cos(freq * dt);
        auto axis = [&](double& pos, double target, double& vel) {
            double off = pos - target, helper = (vel + dw * off) / freq, wave = off * cs + helper * sn;
            double no = wave * decay, nv = decay * (freq * (-off * sn + helper * cs) - dw * wave);
            if (std::abs(no) < 0.12 && std::abs(nv) < 1.0) { no = 0.0; nv = 0.0; }
            pos = target + no; vel = nv; };
        axis(drag_card->cx, drag_target_x, drag_vel_x); axis(drag_card->cy, drag_target_y, drag_vel_y);
    }

    // ── solo pull ────────────────────────────────────────────────────────────
    static void request_window_minimize(HWND h) {
        try {
            if (!IsWindow(h)) return;
            ShowWindowAsync(h, SW_MINIMIZE); ShowWindow(h, SW_MINIMIZE);
            WINDOWPLACEMENT wp{}; wp.length = sizeof wp;
            if (GetWindowPlacement(h, &wp)) { wp.showCmd = SW_SHOWMINIMIZED; SetWindowPlacement(h, &wp); }
            if (!IsIconic(h)) { PostMessageW(h, WM_SYSCOMMAND, SC_MINIMIZE, 0); ShowWindow(h, 11 /*SW_FORCEMINIMIZE*/); }
        } catch (...) {}
    }
    std::vector<std::pair<HWND, bool>> visible_window_states(HWND selected) {
        std::vector<std::pair<HWND, bool>> found;
        struct Ctx { std::vector<std::pair<HWND, bool>>* f; HWND sel, self; } ctx{&found, selected, hwnd};
        EnumWindows([](HWND h, LPARAM lp) -> BOOL {
            auto* c = (Ctx*)lp;
            if (h == c->sel || h == c->self || !IsWindowVisible(h)) return TRUE;
            if (SKIP_TITLES.count(win_text(h))) return TRUE;
            if (is_toolwindow(h) || IsIconic(h)) return TRUE;
            c->f->push_back({h, IsZoomed(h) != 0}); return TRUE; }, (LPARAM)&ctx);
        return found;
    }
    std::vector<std::pair<HWND, bool>> solo_window_states(HWND selected) {
        auto states = visible_window_states(selected);
        auto has = [&](HWND h) { for (auto& s : states) if (s.first == h) return true; return false; };
        for (auto& c : cards) { HWND h = c->win.hwnd;
            if (h != selected && IsWindow(h) && !IsIconic(h) && !has(h)) states.push_back({h, IsZoomed(h) != 0}); }
        return states;
    }
    void begin_solo_pull(const std::string&, const Monitor& m) {
        if (solo_pull) return; solo_pull = true; solo_monitor = m; fade_pull_cards_to(0.0);
        if (pull_minimize_started) return; pull_minimize_started = true;
        HWND selected = drag_card->win.hwnd; auto others = solo_window_states(selected); solo_minimized = others; solo_cancel = false;
        std::thread([this, others] {
            for (auto& o : others) { if (solo_cancel) break; std::lock_guard<std::mutex> l(solo_mtx); if (solo_cancel) break; request_window_minimize(o.first); }
        }).detach();
    }
    void minimize_solo_windows_now(HWND selected) {
        std::lock_guard<std::mutex> l(solo_mtx);
        auto states = solo_minimized;
        for (auto& s : solo_window_states(selected)) { bool f = false; for (auto& e : states) if (e.first == s.first) f = true; if (!f) states.push_back(s); }
        solo_minimized = states; for (auto& s : states) request_window_minimize(s.first);
    }
    static bool shell_minimize_all() {
        HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED); bool ok = false;
        IShellDispatch* sd = nullptr;
        if (SUCCEEDED(CoCreateInstance(CLSID_Shell, nullptr, CLSCTX_INPROC_SERVER, IID_IShellDispatch, (void**)&sd)) && sd) {
            ok = SUCCEEDED(sd->MinimizeAll()); sd->Release(); }
        if (SUCCEEDED(hr)) CoUninitialize();
        return ok;
    }
    // Runs on a worker thread right after the zoom-out has started. The overlay is opaque and topmost, so everything done
    // here (minimising the others, restoring, moving, focusing) happens out of sight; no Windows animation is ever visible.
    void report_real_rect(const CardPtr& card, HWND h) {
        RECT fr{}; if (!IsWindow(h)) return; fr = frame_rect(h);
        double x = fr.left - vx, y = fr.top - vy, w = std::max<LONG>(fr.right - fr.left, 80), ht = std::max<LONG>(fr.bottom - fr.top, 50);
        queue([this, card, x, y, w, ht] { retarget_card(card, x, y, w, ht); });
    }
    void activate_behind_overlay(const CardPtr& card, HWND h) {
        try {
            bool was_iconic = IsWindow(h) && IsIconic(h);
            focus_win(h);
            for (int i = 0; i < 30 && IsWindow(h) && IsIconic(h); i++) sleep_s(0.01);
            if (was_iconic) { sleep_s(0.03); report_real_rect(card, h); }
        } catch (...) {}
        sleep_s(0.06);   // let DWM compose the window before the overlay can go away
        activation_busy = false;
    }
    void finish_pull_after_hide(CardPtr card, HWND selected, double cx, double cy, double cw, double ch, Monitor mon, bool solo, std::vector<std::pair<HWND, bool>> saved) {
        try {
            if (solo) {
                solo_cancel = true;
                if (!shell_minimize_all()) {
                    std::lock_guard<std::mutex> l(solo_mtx);
                    auto states = saved;
                    for (auto& s : solo_window_states(selected)) { bool f = false; for (auto& e : states) if (e.first == s.first) f = true; if (!f) states.push_back(s); }
                    for (int pass = 0; pass < 12; pass++) {
                        std::vector<HWND> pending; for (auto& s : states) if (IsWindow(s.first) && !IsIconic(s.first)) pending.push_back(s.first);
                        if (pending.empty()) break; for (HWND h : pending) request_window_minimize(h); sleep_s(0.10);
                    }
                }
                try { if (IsWindow(selected)) { suppress_dwm_transitions(selected); ShowWindow(selected, SW_RESTORE); ShowWindowAsync(selected, SW_SHOW); } } catch (...) {}
                sleep_s(0.08);
            }
            place_and_focus_win(selected, cx, cy, cw, ch, mon);
            report_real_rect(card, selected);
        } catch (...) {}
        sleep_s(0.06);
        activation_busy = false;
    }
    void restore_solo_windows() {
        solo_cancel = true;
        { std::lock_guard<std::mutex> l(solo_mtx);
          for (auto& s : solo_minimized) if (IsWindow(s.first)) ShowWindow(s.first, s.second ? SW_SHOWMAXIMIZED : SW_RESTORE); }
        solo_minimized.clear(); queue([this] { show_window_clean(); });
    }
    // The window the user picked ends up on top of everything, so its card must be drawn last while zooming back
    // (otherwise e.g. a fullscreen card in front of it would hide it until the overlay disappears).
    void raise_card(const CardPtr& c) {
        auto it = std::find(cards.begin(), cards.end(), c); if (it == cards.end() || std::next(it) == cards.end()) return;
        cards.erase(it); cards.push_back(c);
    }
    void toggle_pin(const CardPtr& c) {
        std::string k = exe_key(c->win.exe);
        if (pins.count(k)) { pins.erase(k); c->pinned = false; } else { pins[k] = true; c->pinned = true; }
        save_pins(pins);
    }

    // ── buttons ──────────────────────────────────────────────────────────────
    Tex& close_tex_get(bool hov) { if (!close_tex[0]) { close_tex[0] = make_close_btn_tex(false); close_tex[1] = make_close_btn_tex(true); } return *close_tex[hov ? 1 : 0]; }
    Tex& pin_tex_get() { if (!pin_tex) pin_tex = make_pin_tex(); return *pin_tex; }
    void close_btn_rect(int& x, int& y, int& w, int& h) {
        Tex& t = close_tex_get(false); Rect4 p = primary_rect(); x = p.x + p.w - MARGIN - t.w; y = p.y + p.h - MARGIN - t.h; w = t.w; h = t.h; }
    bool close_btn_hit(int mx, int my) { int x, y, w, h; close_btn_rect(x, y, w, h); return std::hypot(mx - (x + w / 2), my - (y + h / 2)) <= close_btn_r() + 4; }

    // ── popup ────────────────────────────────────────────────────────────────
    Tex popup_tex(bool c, bool f) { auto k = std::make_pair(c, f); auto it = popup_cache.find(k); if (it != popup_cache.end()) return it->second;
        Tex t = build_popup_tex(c, f); popup_cache[k] = t; return t; }
    void invalidate_popup_cache() { for (auto& kv : popup_cache) glDeleteTextures(1, &kv.second.id); popup_cache.clear(); }
    void popup_btn_rects(Rect4& cancel, Rect4& ok) {
        double u = g_UI_SCALE; int pw = (int)(360 * u), ph = (int)(220 * u), bh = (int)(34 * u), bw = (int)(130 * u), bg = (int)(12 * u);
        int by = ph / 2 + (int)(20 * u), cx = pw / 2 - bg / 2 - bw, ox_ = pw / 2 + bg / 2;
        double s = popup_scale; int sw_ = (int)(pw * s), sh_ = (int)(ph * s), ucx, ucy; ui_center(ucx, ucy);
        int ox = ucx - sw_ / 2, oy = ucy - sh_ / 2;
        auto mp = [&](int rx, int ry, int rw, int rh) { return Rect4{ox + (int)(rx * s), oy + (int)(ry * s), (int)(rw * s), (int)(rh * s)}; };
        cancel = mp(cx, by, bw, bh); ok = mp(ox_, by, bw, bh);
    }
    static bool rect_hit(const Rect4& r, int mx, int my) { return r.x <= mx && mx <= r.x + r.w && r.y <= my && my <= r.y + r.h; }
    void on_close_all() {
        if (popup_open) return; popup_open = true; popup_alpha = 0; popup_scale = 0.85; popup_anim_t = now_s();
        popup_cancel_hov = popup_confirm_hov = false; invalidate_popup_cache();
    }
    void popup_confirm() {
        static const std::set<std::wstring> GENTLE = {L"explorer.exe", L"shellexperiencehost.exe", L"startmenuexperiencehost.exe", L"searchhost.exe",
            L"searchapp.exe", L"sihost.exe", L"taskhostw.exe", L"ctfmon.exe", L"dwm.exe", L"csrss.exe", L"winlogon.exe", L"services.exe", L"lsass.exe",
            L"svchost.exe", L"runtimebroker.exe", L"systemsettings.exe", L"textinputhost.exe", L"applicationframehost.exe"};
        DWORD own = GetCurrentProcessId(); std::vector<HWND> gentle; std::vector<DWORD> force; std::set<DWORD> seen;
        for (auto& c : cards) {
            DWORD pid = c->win.pid; std::wstring exe = lower(c->win.exe);
            if (!pid || pid == own) continue; if (pins.count(exe_key(exe))) continue;
            if (GENTLE.count(exe)) gentle.push_back(c->win.hwnd); else if (!seen.count(pid)) { force.push_back(pid); seen.insert(pid); }
        }
        popup_open = false; invalidate_popup_cache(); hide();
        std::thread([gentle, force] {
            for (HWND h : gentle) PostMessageW(h, WM_CLOSE, 0, 0);
            if (!force.empty()) {
                std::wstring cmd = L"taskkill /F"; for (DWORD p : force) cmd += L" /PID " + std::to_wstring(p);
                STARTUPINFOW si{}; si.cb = sizeof si; PROCESS_INFORMATION pi{};
                if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
                    WaitForSingleObject(pi.hProcess, 10000); CloseHandle(pi.hProcess); CloseHandle(pi.hThread); }
                for (DWORD p : force) { HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, p); if (h) { TerminateProcess(h, 0); CloseHandle(h); } }
            }
        }).detach();
    }
    void popup_cancel() { popup_open = false; invalidate_popup_cache(); }
    void render_popup() {
        if (!popup_open) return;
        double t = std::min((now_s() - popup_anim_t) / 0.18, 1.0), e = 1.0 - std::pow(1.0 - t, 3);
        popup_alpha = 0.6 + 0.4 * e; popup_scale = 0.85 + 0.15 * e;
        int pw = (int)(360 * g_UI_SCALE), ph = (int)(220 * g_UI_SCALE), dw = (int)(pw * popup_scale), dh = (int)(ph * popup_scale), ucx, ucy; ui_center(ucx, ucy);
        glUseProgram(ov_prog); glUniform2f(glGetUniformLocation(ov_prog, "uScreen"), (float)sw, (float)sh);
        glBindVertexArray(ov_vao); glBindBuffer(GL_ARRAY_BUFFER, ov_vbo);
        Tex tx; try { tx = popup_tex(popup_cancel_hov, popup_confirm_hov); } catch (...) { return; }
        draw_overlay_quad(ucx - dw / 2, ucy - dh / 2, dw, dh, tx.id, popup_alpha); glBindVertexArray(0);
    }

    // ── settings (changed from the Settings popup in Notch; see set_window_visible_only / set_screen_main_only) ──
    void set_window_mode(const std::string& m) {
        if ((m != "all" && m != "visible") || m == settings.window_mode) return;
        settings.window_mode = m; save_settings(settings); if (visible) relayout_live(); }
    void set_screen_mode(const std::string& m) {
        if ((m != "all" && m != "main") || m == settings.screen_mode) return;
        settings.screen_mode = m; save_settings(settings); restart_app(); }
    void restart_app();
    void relayout_live() {
        int token = ++relayout_token;
        std::thread([this, token] {
            auto fl = std::make_shared<FullLayout>(compute_full_layout()); refresh_thumbs_now(fl->wins, 0.2);
            queue([this, fl, token] {
                if (token != relayout_token || !visible) return;
                sync_monitors(fl->mons, fl->area); build_cards(fl->wins, fl->pos);
                for (auto& cd : cards) { cd->cx = cd->pos.to_x; cd->cy = cd->pos.to_y; cd->cw = cd->pos.w; cd->ch = cd->pos.h; }
                if (anim_dir == 1) anim_dir = 0; apply_thumb_cache(); std::thread([this] { load_thumbs(); }).detach(); });
        }).detach();
    }

    // ── render ───────────────────────────────────────────────────────────────
    void scissor_card(const CardPtr& cd) {
        if (cd->pos.has_mon) glScissor(cd->pos.mon[0], sh - (cd->pos.mon[1] + cd->pos.mon[3]), cd->pos.mon[2], cd->pos.mon[3]);
        else glScissor(0, 0, sw, sh);
    }
    void draw_overlay_quad(double x, double y, double w, double h, GLuint tid, double a) {
        float x2 = (float)(x + w), y2 = (float)(y + h), fx = (float)x, fy = (float)y;
        float v[16] = {fx, fy, 0, 0, x2, fy, 1, 0, fx, y2, 0, 1, x2, y2, 1, 1};
        glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof v, v);
        glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, tid);
        glUniform1i(glGetUniformLocation(ov_prog, "uTex"), 0); glUniform1f(glGetUniformLocation(ov_prog, "uAlpha"), (float)a);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    }
    double card_scale(const CardPtr& cd, double now) {
        if (cd != drag_card) return 1.0;
        double lift = dragging ? std::min(std::max((now - drag_started_at) / 0.16, 0.0), 1.0) : 0.0;
        double s = 1.0 + 0.045 * (1.0 - std::pow(1.0 - lift, 3)) + 0.035 * edge_dwell_progress();
        if (release_at > 0) { double u = std::min(std::max((now - release_at) / 0.28, 0.0), 1.0); s = 1.0 + (s - 1.0) * (1.0 - ease_out_cubic(u)); }   // land at true size
        return s;
    }
    void render() {
        glViewport(0, 0, sw, sh); glClearColor(0, 0, 0, 0); glClear(GL_COLOR_BUFFER_BIT);
        { std::lock_guard<std::mutex> l(wp_mtx);
          if (pending_wp) { if (bg_tex) glDeleteTextures(1, &bg_tex); bg_tex = upload_texture(*pending_wp); pending_wp = nullptr; } }
        if (alpha < 0.002) return;
        glUseProgram(bg_prog);
        if (bg_tex) {
            glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, bg_tex);
            glUniform1i(glGetUniformLocation(bg_prog, "uTex"), 0); glUniform1f(glGetUniformLocation(bg_prog, "uAlpha"), (float)alpha);
            glUniform1f(glGetUniformLocation(bg_prog, "uDark"), 0.0f);
            glBindVertexArray(bg_vao); glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        } else { glClearColor(0.05f, 0.05f, 0.08f, (float)(alpha * 0.85)); glClear(GL_COLOR_BUFFER_BIT); }

        glUseProgram(card_prog);
        auto ul = [&](const char* n) { return glGetUniformLocation(card_prog, n); };
        glUniform2f(ul("uScreen"), (float)sw, (float)sh); glBindVertexArray(card_vao); glBindBuffer(GL_ARRAY_BUFFER, card_vbo);
        glEnable(GL_SCISSOR_TEST);
        double other_alpha = other_card_opacity(), now = now_s();
        for (auto& cd : cards) {
            scissor_card(cd);
            double x = cd->cx, y = cd->cy, w = std::max(cd->cw, 2.0), h = std::max(cd->ch, 2.0);
            bool is_dragged = cd == drag_card; double scale = card_scale(cd, now), angle = 0.0;
            if (dragging && !is_dragged) { double phase = now * 18.0 + ((unsigned long long)(uintptr_t)cd->win.hwnd % 997) * 0.013; angle = std::sin(phase) * 0.012; }
            double cx = x + w / 2, cy = y + h / 2, hw = w * scale / 2, hh = h * scale / 2, ca = std::cos(angle), sa = std::sin(angle);
            const double corners[4][4] = {{-hw, -hh, 0, 0}, {hw, -hh, 1, 0}, {-hw, hh, 0, 1}, {hw, hh, 1, 1}};
            float v[16]; for (int i = 0; i < 4; i++) { double px = corners[i][0], py = corners[i][1];
                v[i * 4] = (float)(cx + px * ca - py * sa); v[i * 4 + 1] = (float)(cy + px * sa + py * ca); v[i * 4 + 2] = (float)corners[i][2]; v[i * 4 + 3] = (float)corners[i][3]; }
            glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof v, v);
            double flat = 0.0;   // 0 = normal card, 1 = a fullscreen card that has grown back to its real size
            if (cd->win.fullscreen) {
                double span = (double)cd->pos.from_w - cd->pos.w;
                double prog = span > 1.0 ? std::min(std::max((cd->cw - cd->pos.w) / span, 0.0), 1.0) : 1.0;
                double u = std::min(std::max((prog - 0.6) / 0.4, 0.0), 1.0); flat = u * u * (3.0 - 2.0 * u);
            }
            glUniform2f(ul("uSize"), (float)(w * scale), (float)(h * scale)); glUniform1f(ul("uRadius"), (float)(12.0 * (1.0 - flat)));
            glUniform1f(ul("uFlat"), (float)flat);
            glUniform1f(ul("uHover"), (float)cd->hover);
            glUniform1f(ul("uAlpha"), (float)(alpha * (is_dragged ? 1.0 : other_alpha))); glUniform4f(ul("uBg"), 0.10f, 0.10f, 0.12f, 1.0f);
            if (cd->tex_id) { glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, cd->tex_id); glUniform1i(ul("uTex"), 0); glUniform1i(ul("uHasTex"), 1); }
            else glUniform1i(ul("uHasTex"), 0);
            glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        }
        glDisable(GL_SCISSOR_TEST); glBindVertexArray(0);
        render_overlays();
    }
    void render_overlays() {
        if (alpha < 0.002) return;
        glUseProgram(ov_prog); glUniform2f(glGetUniformLocation(ov_prog, "uScreen"), (float)sw, (float)sh);
        glBindVertexArray(ov_vao); glBindBuffer(GL_ARRAY_BUFFER, ov_vbo); glEnable(GL_SCISSOR_TEST);
        double other_alpha = other_card_opacity(), now = now_s();
        for (auto& cd : cards) {
            scissor_card(cd); bool is_dragged = cd == drag_card; double scale = card_scale(cd, now);
            double cw = std::max(cd->cw * scale, 2.0), ch = std::max(cd->ch * scale, 2.0), cx = cd->cx - (cw - cd->cw) / 2, cy = cd->cy - (ch - cd->ch) / 2;
            double card_alpha = is_dragged ? 1.0 : other_alpha;
            if (cd->label_tex && cd->hover > 0.002)
                draw_overlay_quad(cx + (cw - cd->label_w) / 2, cy + ch + 4, cd->label_w, cd->label_h, cd->label_tex, alpha * cd->hover * card_alpha);
            if (cd->pinned) { Tex& p = pin_tex_get(); draw_overlay_quad(cx + cw - p.w - 4, cy + 4, p.w, p.h, p.id, alpha * card_alpha); }
        }
        glDisable(GL_SCISSOR_TEST); glBindVertexArray(0);
        { Tex& b = close_tex_get(close_btn_hovered); int x, y, w, h; close_btn_rect(x, y, w, h);
          glBindVertexArray(ov_vao); glBindBuffer(GL_ARRAY_BUFFER, ov_vbo); draw_overlay_quad(x, y, b.w, b.h, b.id, alpha); glBindVertexArray(0); }
        render_popup();
    }

    // ── input ────────────────────────────────────────────────────────────────
    void on_key_down(WPARAM vk) {
        if (vk != VK_ESCAPE) return;
        if (popup_open) popup_cancel(); else if (visible) hide();
    }
    void on_mouse_down(int button, int mx, int my) {
        if (!visible) return;
        if (button == 1) {
            if (popup_open) { Rect4 c, o; popup_btn_rects(c, o); if (rect_hit(c, mx, my)) popup_cancel(); else if (rect_hit(o, mx, my)) popup_confirm(); return; }
            if (close_btn_hit(mx, my)) { queue([this] { on_close_all(); }); return; }
            auto hit = card_at(mx, my);
            if (!hit) hide();
            else {
                drag_card = hit; drag_ox = mx - hit->cx; drag_oy = my - hit->cy; drag_start_x = hit->cx; drag_start_y = hit->cy;
                drag_orig_has_mon = hit->pos.has_mon; memcpy(drag_orig_mon, hit->pos.mon, sizeof drag_orig_mon);
                press_x = mx; press_y = my; dragging = false;
            }
        } else if (button == 3) {
            if (popup_open) return;
            auto hit = card_at(mx, my); if (hit) toggle_pin(hit);
        }
    }
    void on_mouse_up(int button, int mx, int my) {
        if (!visible) return; if (popup_open) return;
        if (button != 1 || !drag_card) return;
        if (dragging) {
            auto card = drag_card; HWND h = card->win.hwnd;
            drag_target_x = mx - drag_ox; drag_target_y = my - drag_oy;
            if (std::hypot(mx - press_x, my - press_y) <= 45) {
                anim_slide(card, drag_start_x, drag_start_y, 220);
                if (solo_pull) restore_solo_windows();
                pull_fade_from = other_card_opacity(); pull_fade_to = 1.0; pull_fade_start = now_s(); pull_fading_back = true;
                card->pos.has_mon = drag_orig_has_mon; memcpy(card->pos.mon, drag_orig_mon, sizeof drag_orig_mon);
                dragging = false; drag_card = nullptr; solo_pull = false; edge_candidate.clear(); edge_entered_at = 0.0;
                solo_monitor.reset(); pull_minimize_started = false; return;
            }
            card->cx = drag_target_x; card->cy = drag_target_y;
            double rx = vx + card->cx, ry = vy + card->cy, rw = card->cw, rh = card->ch;
            Monitor mon = monitor_at_point(rx + rw / 2, ry + rh / 2); bool solo = solo_pull; auto states = solo_minimized;
            if (solo) minimize_solo_windows_now(h);
            // Zoom the card to where the window will really be dropped, and do the real work NOW, hidden behind the overlay.
            RECT tgt; if (predict_place_rect(h, rx, ry, rw, rh, mon, tgt)) aim_card_at_screen_rect(card, tgt);
            raise_card(card);
            release_at = now_s(); if (!solo) fade_pull_cards_to(1.0);   // other windows stay on the desktop: bring their cards back to full opacity
            activation_busy = true;
            hide();
            std::thread([this, card, h, rx, ry, rw, rh, mon, solo, states] { finish_pull_after_hide(card, h, rx, ry, rw, rh, mon, solo, states); }).detach();
        } else {
            auto card = drag_card; HWND h = card->win.hwnd;
            // Plain click: the card zooms to the window's real position (for a minimised window: where it will restore to),
            // while the window is restored + focused underneath the still-opaque overlay.
            RECT tgt; if (predict_activate_rect(h, tgt)) aim_card_at_screen_rect(card, tgt);
            raise_card(card);
            activation_busy = true;
            hide();
            std::thread([this, card, h] { activate_behind_overlay(card, h); }).detach();
        }
    }
    void on_mouse_move(int mx, int my) {
        if (!visible) return;
        if (popup_open) {
            Rect4 c, o; popup_btn_rects(c, o); bool nc = rect_hit(c, mx, my), nf = rect_hit(o, mx, my);
            if (nc != popup_cancel_hov || nf != popup_confirm_hov) { popup_cancel_hov = nc; popup_confirm_hov = nf; invalidate_popup_cache(); }
            return;
        }
        close_btn_hovered = close_btn_hit(mx, my);
        auto hit = card_at(mx, my);
        for (auto& cd : cards) cd->hover = cd == hit ? std::min(cd->hover + 0.15, 1.0) : std::max(cd->hover - 0.15, 0.0);
        if (drag_card) {
            if (!dragging && (std::abs(mx - press_x) > 6 || std::abs(my - press_y) > 6)) {
                dragging = true; solo_pull = false; pull_minimize_started = false; solo_cancel = false;
                pull_fade_from = 1.0; pull_fade_to = 1.0; pull_fade_start = now_s();
                drag_target_x = drag_card->cx; drag_target_y = drag_card->cy; drag_vel_x = drag_vel_y = 0.0;
                drag_started_at = now_s(); edge_candidate.clear(); edge_entered_at = 0.0; solo_monitor.reset(); fade_pull_cards_to(0.30);
            }
            if (dragging) { drag_target_x = mx - drag_ox; drag_target_y = my - drag_oy; update_edge_dwell(); }
        }
    }

    static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
        MissionControl* mc = g_mc;
        if (mc) switch (m) {
            case WM_KEYDOWN: mc->on_key_down(w); return 0;
            case WM_LBUTTONDOWN: SetCapture(h); mc->on_mouse_down(1, GET_X_LPARAM(l), GET_Y_LPARAM(l)); return 0;
            case WM_RBUTTONDOWN: mc->on_mouse_down(3, GET_X_LPARAM(l), GET_Y_LPARAM(l)); return 0;
            case WM_LBUTTONUP: ReleaseCapture(); mc->on_mouse_up(1, GET_X_LPARAM(l), GET_Y_LPARAM(l)); return 0;
            case WM_MOUSEMOVE: mc->on_mouse_move(GET_X_LPARAM(l), GET_Y_LPARAM(l)); return 0;
            case WM_HOTKEY: mc->queue([mc] { mc->toggle(); }); return 0;
            case WM_CLOSE: mc->running = false; return 0;
            case WM_ERASEBKGND: return 1;
        }
        return DefWindowProcW(h, m, w, l);
    }

    // ── main loop ────────────────────────────────────────────────────────────
    void run() {
        last_frame = now_s();
        while (running) {
            std::vector<std::function<void()>> actions;
            { std::lock_guard<std::mutex> l(action_mtx); actions.swap(action_queue); }
            for (auto& fn : actions) { try { fn(); } catch (...) {} }
            MSG msg; while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                if (msg.message == WM_QUIT) { running = false; break; } TranslateMessage(&msg); DispatchMessageW(&msg); }
            if (!running) break;
            if (dragging) {
                POINT p; GetCursorPos(&p); ScreenToClient(hwnd, &p);
                drag_target_x = p.x - drag_ox; drag_target_y = p.y - drag_oy; update_edge_dwell();
            }
            step_drag_spring(frame_dt); tick_anim(); render(); SwapBuffers(hdc);
            double now = now_s(); double target = last_frame + 1.0 / 120.0;
            if (now < target) { sleep_s(target - now); now = now_s(); }
            frame_dt = now - last_frame; last_frame = now;
        }
    }
};

// ── restart (settings → screen mode) ─────────────────────────────────────────
static NOTIFYICONDATAW g_nid{};
void MissionControl::restart_app() {
    std::thread([this] {
        SetEnvironmentVariableW(L"MC_REOPEN_SETTINGS", L"1");
        STARTUPINFOW si{}; si.cb = sizeof si; PROCESS_INFORMATION pi{};
        std::wstring cmd = GetCommandLineW();
        if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) { dlog("restart failed"); return; }
        CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
        Shell_NotifyIconW(NIM_DELETE, &g_nid); UnregisterHotKey(hwnd, 1);
        sleep_s(0.1); ExitProcess(0);
    }).detach();
}

// ── tray ─────────────────────────────────────────────────────────────────────
static HICON make_tray_icon() {
    Image img; img.alloc(64, 64);
    const int pos[4][2] = {{4, 4}, {34, 4}, {4, 34}, {34, 34}};
    for (auto& p : pos) fillRR(img, p[0], p[1], p[0] + 26, p[1] + 26, 6, 10, 132, 255, 220);
    Gdiplus::Bitmap bm(64, 64, 64 * 4, PixelFormat32bppARGB, img.px.data()); HICON ic = nullptr; bm.GetHICON(&ic); return ic;
}
static LRESULT CALLBACK TrayProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    static UINT taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    if (m == WM_TRAYMSG) {
        if (l == WM_LBUTTONUP) { if (g_mc) g_mc->queue([] { g_mc->toggle(); }); }
        else if (l == WM_RBUTTONUP) {
            HMENU menu = CreatePopupMenu();
            AppendMenuW(menu, MF_STRING, 1, (L"Show / Hide  (" + notchsettings::hotkeyText(g_hk_mods, g_hk_vk) + L")").c_str());
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr); AppendMenuW(menu, MF_STRING, 3, L"Quit");
            SetMenuDefaultItem(menu, 1, FALSE);
            POINT p; GetCursorPos(&p); SetForegroundWindow(h);
            int cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, p.x, p.y, 0, h, nullptr);
            PostMessageW(h, WM_NULL, 0, 0); DestroyMenu(menu);
            if (!g_mc) return 0;
            if (cmd == 1) g_mc->queue([] { g_mc->toggle(); });
            else if (cmd == 3) { Shell_NotifyIconW(NIM_DELETE, &g_nid); g_mc->running = false; PostMessageW(g_mc->hwnd, WM_CLOSE, 0, 0); }
        }
        return 0;
    }
    if (m == taskbarCreated) { if (g_enabled) Shell_NotifyIconW(NIM_ADD, &g_nid); return 0; }
    return DefWindowProcW(h, m, w, l);
}
static void tray_thread(HINSTANCE hi) {
    WNDCLASSEXW wc{}; wc.cbSize = sizeof wc; wc.lpfnWndProc = TrayProc; wc.hInstance = hi; wc.lpszClassName = L"MissionControlTray";
    RegisterClassExW(&wc);
    HWND h = CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, hi, nullptr);
    g_nid.cbSize = sizeof g_nid; g_nid.hWnd = h; g_nid.uID = 1; g_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    g_nid.uCallbackMessage = WM_TRAYMSG; g_nid.hIcon = make_tray_icon(); wcscpy_s(g_nid.szTip, L"Mission Control");
    if (g_enabled) Shell_NotifyIconW(NIM_ADD, &g_nid);
    MSG m; while (GetMessageW(&m, nullptr, 0, 0) > 0) { TranslateMessage(&m); DispatchMessageW(&m); }
}

// ── sockets ──────────────────────────────────────────────────────────────────
static SOCKET bind_retry(int port) {
    for (int i = 0; i < 40; i++) {
        SOCKET s = socket(AF_INET, SOCK_STREAM, 0); int one = 1; setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char*)&one, sizeof one);
        sockaddr_in a{}; a.sin_family = AF_INET; a.sin_port = htons((u_short)port); inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
        if (bind(s, (sockaddr*)&a, sizeof a) == 0) return s;
        closesocket(s); sleep_s(0.25);
    }
    return INVALID_SOCKET;
}
static void listen_trigger() {
    std::thread([] {
        SOCKET s = bind_retry(TOGGLE_PORT); if (s == INVALID_SOCKET) return; listen(s, 5);
        for (;;) { SOCKET c = accept(s, nullptr, nullptr); if (c == INVALID_SOCKET) break; closesocket(c); g_mc->queue([] { g_mc->toggle(); }); }
    }).detach();
}
static void listen_trackpad() {
    std::thread([] {
        SOCKET s = bind_retry(TRACKPAD_PORT); if (s == INVALID_SOCKET) return; listen(s, 10);
        for (;;) {
            SOCKET c = accept(s, nullptr, nullptr); if (c == INVALID_SOCKET) break;
            try {
                std::string data; char buf[256];
                for (;;) { int n = recv(c, buf, sizeof buf, 0); if (n <= 0) break; data.append(buf, n); if (data.find('\n') != std::string::npos || data.size() >= 256) break; }
                closesocket(c);
                size_t a = data.find_first_not_of(" \t\r\n"), b = data.find_last_not_of(" \t\r\n");
                std::string text = a == std::string::npos ? "" : data.substr(a, b - a + 1);
                if (text == "toggle") { g_mc->queue([] { g_mc->toggle(); }); continue; }
                JVal v; if (!json_parse(text, v) || v.t != JVal::Obj) continue;
                std::string cmd; if (auto* c2 = v.get("cmd")) if (c2->t == JVal::Str) cmd = c2->s;
                double t = 0; if (auto* tv = v.get("t")) if (tv->t == JVal::Num) t = tv->n;
                MissionControl* mc = g_mc;
                if (cmd == "toggle") mc->queue([mc] { mc->toggle(); });
                else if (cmd == "progress") mc->queue([mc, t] { mc->scrub(t); });
                else if (cmd == "commit") mc->queue([mc] { mc->commit(); });
                else if (cmd == "commit_fresh") mc->queue([mc] { mc->commit_fresh(); });
                else if (cmd == "cancel") mc->queue([mc] { mc->cancel(); });
                else if (cmd == "dismiss") mc->queue([mc, t] { mc->dismiss_scrub(t); });
                else if (cmd == "dismiss_commit") mc->queue([mc] { mc->dismiss_commit(); });
                else if (cmd == "dismiss_cancel") mc->queue([mc] { mc->dismiss_cancel(); });
            } catch (...) {}
        }
    }).detach();
}

// ── entry ────────────────────────────────────────────────────────────────────
// Called on its own thread from the combined exe's main.cpp (windows are
// thread-affine, so Mission Control creates and pumps everything on that thread).
// Admin elevation, DPI awareness, GDI+ and WSAStartup are done once, process-wide,
// by the combined main.cpp.
int run(HINSTANCE hi) {
    static MissionControl mc; g_mc = &mc;
    g_enabled = notchsettings::loadMissionControlEnabled();
    { UINT m, v; notchsettings::loadMissionControlHotkey(m, v); g_hk_mods = m; g_hk_vk = v; }
    if (!mc.init(hi)) return 1;
    g_win_visible_only = mc.settings.window_mode == "visible"; g_screen_main_only = mc.settings.screen_mode == "main";
    if (g_enabled) RegisterHotKey(mc.hwnd, 1, g_hk_mods | MOD_NOREPEAT, g_hk_vk);
    listen_trigger(); listen_trackpad();
    std::thread(tray_thread, hi).detach();
    // (After a "which screens" change restarts the app, MC_REOPEN_SETTINGS is picked up by Notch, which reopens its Settings popup.)
    mc.run();
    Shell_NotifyIconW(NIM_DELETE, &g_nid);
    return 0;
}

// Turn Mission Control on / off at runtime (called from Notch's Settings popup on the Notch thread; persisted).
// The hotkey must be (un)registered on the thread that owns mc.hwnd, so that part goes through the action queue.
static void set_enabled(bool on) {
    if (g_enabled.exchange(on) == on) return;
    notchsettings::saveMissionControlEnabled(on);
    if (g_mc) g_mc->queue([on] {
        MissionControl* mc = g_mc; if (!mc) return;
        if (on) RegisterHotKey(mc->hwnd, 1, g_hk_mods | MOD_NOREPEAT, g_hk_vk);
        else { UnregisterHotKey(mc->hwnd, 1); if (mc->visible) mc->hide(); }
    });
    if (g_nid.hWnd) Shell_NotifyIconW(on ? NIM_ADD : NIM_DELETE, &g_nid);
}
static bool is_enabled() { return g_enabled; }
// Applied on the MC thread through the action queue. "Which windows" re-lays out live; "which screens" saves and restarts the
// app (as it always did), and the restarted app reopens Notch's Settings popup.
static void set_window_visible_only(bool v) {
    g_win_visible_only = v;
    if (g_mc) g_mc->queue([v] { if (g_mc) g_mc->set_window_mode(v ? "visible" : "all"); });
}
static void set_screen_main_only(bool m) {
    if (g_screen_main_only.exchange(m) == m) return;
    if (g_mc) g_mc->queue([m] { if (g_mc) g_mc->set_screen_mode(m ? "main" : "all"); });
}
static void toggle_from_hotkey() { if (g_enabled && g_mc) g_mc->queue([] { if (g_mc) g_mc->toggle(); }); }

// Change the hotkey at runtime (called from Notch's Settings popup on the Notch thread; persisted).
// Any combination with a modifier is accepted -- even one another program has registered. The hotkey is really caught by
// Notch's keyboard hook (Overlay::onKeyboardHook, which sees keys before any registered hotkey and calls toggle() below);
// the RegisterHotKey here is only a fallback for when that hook is not running, and its failure is harmless. Re-registering
// goes through the action queue because it has to happen on the thread that owns mc.hwnd.
static bool set_hotkey(UINT mods, UINT vk) {
    if ((mods & (MOD_ALT | MOD_CONTROL | MOD_SHIFT | MOD_WIN)) == 0 || vk == 0 || vk > 0xFE) return false;
    if (mods == g_hk_mods && vk == g_hk_vk) return true;
    g_hk_mods = mods; g_hk_vk = vk;
    notchsettings::saveMissionControlHotkey(mods, vk);
    if (g_mc && g_enabled) g_mc->queue([] {
        MissionControl* mc = g_mc; if (!mc) return;
        UnregisterHotKey(mc->hwnd, 1);
        RegisterHotKey(mc->hwnd, 1, g_hk_mods | MOD_NOREPEAT, g_hk_vk);
    });
    return true;
}
} // namespace missioncontrol

int missioncontrol_run(HINSTANCE hi) { return missioncontrol::run(hi); }
bool missioncontrol_enabled() { return missioncontrol::is_enabled(); }
void missioncontrol_set_enabled(bool on) { missioncontrol::set_enabled(on); }
unsigned missioncontrol_hotkey_mods() { return missioncontrol::g_hk_mods; }
unsigned missioncontrol_hotkey_vk()   { return missioncontrol::g_hk_vk; }
bool missioncontrol_set_hotkey(unsigned mods, unsigned vk) { return missioncontrol::set_hotkey(mods, vk); }
bool missioncontrol_window_visible_only() { return missioncontrol::g_win_visible_only; }
bool missioncontrol_screen_main_only()    { return missioncontrol::g_screen_main_only; }
void missioncontrol_set_window_visible_only(bool v) { missioncontrol::set_window_visible_only(v); }
void missioncontrol_set_screen_main_only(bool m)    { missioncontrol::set_screen_main_only(m); }
void missioncontrol_toggle() { missioncontrol::toggle_from_hotkey(); }
