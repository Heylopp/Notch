// Win32 helpers: monitors, window enumeration, capture, persistence, wallpaper, layout engine
#pragma once
#include "common.h"

static const std::set<std::wstring> SKIP_TITLES = {
    L"", L"Program Manager", L"Windows Input Experience", L"Mission Control",
    L"Windows Shell Experience Host", L"Microsoft Text Input Application"};

// ── monitors ─────────────────────────────────────────────────────────────────
struct Monitor {
    int l, t, r, b; bool primary;
    bool operator==(const Monitor& o) const { return l == o.l && t == o.t && r == o.r && b == o.b && primary == o.primary; }
};
inline std::vector<Monitor> get_monitors() {
    std::vector<Monitor> mons;
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR hm, HDC, LPRECT, LPARAM lp) -> BOOL {
        MONITORINFO mi{}; mi.cbSize = sizeof mi;
        if (GetMonitorInfoW(hm, &mi)) {
            auto* v = (std::vector<Monitor>*)lp; RECT r = mi.rcMonitor;
            if (r.right - r.left > 0 && r.bottom - r.top > 0)
                v->push_back({r.left, r.top, r.right, r.bottom, (mi.dwFlags & 1) != 0});
        }
        return TRUE;
    }, (LPARAM)&mons);
    if (mons.empty()) mons.push_back({0, 0, GetSystemMetrics(0), GetSystemMetrics(1), true});
    std::stable_sort(mons.begin(), mons.end(), [](const Monitor& a, const Monitor& b) {
        if (a.primary != b.primary) return a.primary;
        if (a.l != b.l) return a.l < b.l;
        return a.t < b.t; });
    return mons;
}
struct Rect4 { int x, y, w, h; };
inline Rect4 virtual_rect(const std::vector<Monitor>& m) {
    int l = m[0].l, t = m[0].t, r = m[0].r, b = m[0].b;
    for (auto& x : m) { l = std::min(l, x.l); t = std::min(t, x.t); r = std::max(r, x.r); b = std::max(b, x.b); }
    return {l, t, r - l, b - t};
}
struct Settings { std::string window_mode = "all", screen_mode = "all"; };
inline std::vector<Monitor> active_area(const std::vector<Monitor>& mons, const Settings& s, Rect4& area) {
    std::vector<Monitor> used = (s.screen_mode == "main") ? std::vector<Monitor>{mons[0]} : mons;
    area = virtual_rect(used); return used;
}
inline int mon_index(const std::vector<Monitor>& mons, double cx, double cy) {
    int best = 0; double bd = -1;
    for (size_t i = 0; i < mons.size(); i++) {
        auto& m = mons[i];
        if (m.l <= cx && cx < m.r && m.t <= cy && cy < m.b) return (int)i;
        double dx = std::max({(double)m.l - cx, 0.0, cx - m.r}), dy = std::max({(double)m.t - cy, 0.0, cy - m.b});
        double d = dx * dx + dy * dy; if (bd < 0 || d < bd) { bd = d; best = (int)i; }
    }
    return best;
}

// ── persistence ──────────────────────────────────────────────────────────────
inline std::map<std::string, bool> load_pins() {
    std::map<std::string, bool> pins; std::string txt; JVal v;
    if (read_file(app_dir() / L"pinned.json", txt) && json_parse(txt, v) && v.t == JVal::Obj)
        for (auto& kv : v.o) pins[kv.first] = true;
    return pins;
}
inline void save_pins(const std::map<std::string, bool>& pins) {
    std::string o = "{";
    bool first = true;
    for (auto& kv : pins) { o += first ? "\n  " : ",\n  "; first = false; o += json_escape(kv.first) + ": true"; }
    o += first ? "}" : "\n}";
    write_file(app_dir() / L"pinned.json", o);
}
inline Settings load_settings() {
    Settings s; std::string txt; JVal v;
    if (read_file(app_dir() / L"settings.json", txt) && json_parse(txt, v) && v.t == JVal::Obj) {
        if (auto* w = v.get("window_mode")) if (w->t == JVal::Str && (w->s == "all" || w->s == "visible")) s.window_mode = w->s;
        if (auto* w = v.get("screen_mode")) if (w->t == JVal::Str && (w->s == "all" || w->s == "main")) s.screen_mode = w->s;
    }
    return s;
}
inline void save_settings(const Settings& s) {
    write_file(app_dir() / L"settings.json",
        "{\n  \"window_mode\": " + json_escape(s.window_mode) + ",\n  \"screen_mode\": " + json_escape(s.screen_mode) + "\n}");
}
using PosCache = std::map<std::string, std::array<double, 4>>;
inline PosCache load_layout_pos_cache() {
    PosCache c; std::string txt; JVal v;
    if (read_file(app_dir() / L"layout_pos.json", txt) && json_parse(txt, v) && v.t == JVal::Obj)
        for (auto& kv : v.o)
            if (kv.second.t == JVal::Arr && kv.second.a.size() == 4) {
                std::array<double, 4> a{}; bool ok = true;
                for (int i = 0; i < 4; i++) { if (kv.second.a[i].t != JVal::Num) ok = false; else a[i] = kv.second.a[i].n; }
                if (ok) c[kv.first] = a;
            }
    return c;
}
inline void save_layout_pos_cache(const PosCache& c) {
    std::string o = "{"; bool first = true; char b[256];
    for (auto& kv : c) {
        snprintf(b, sizeof b, "[%.17g, %.17g, %.17g, %.17g]", kv.second[0], kv.second[1], kv.second[2], kv.second[3]);
        o += first ? "" : ", "; first = false; o += json_escape(kv.first) + ": " + b;
    }
    write_file(app_dir() / L"layout_pos.json", o + "}");
}
inline std::string exe_key(const std::wstring& exe) {
    return w2u(replace_all(lower(exe), L".exe", L""));
}

// ── disk thumbnail cache ─────────────────────────────────────────────────────
inline fs::path thumb_cache_path(HWND h) {
    wchar_t b[40]; swprintf(b, 40, L"%016llx.jpg", (unsigned long long)(uintptr_t)h);
    return app_dir() / L"thumbcache2" / b;
}
inline void save_thumb_disk(HWND h, const Image& im) { try { saveJpeg(thumb_cache_path(h), im, 85); } catch (...) {} }
inline ImagePtr load_thumb_disk(HWND h) {
    try {
        fs::path p = thumb_cache_path(h); std::error_code ec;
        if (!fs::exists(p, ec)) return nullptr;
        auto im = std::make_shared<Image>();
        if (!loadImageFile(p, *im)) return nullptr;
        for (size_t i = 3; i < im->px.size(); i += 4) im->px[i] = 255;
        if (isBlank(*im)) { fs::remove(p, ec); return nullptr; }
        return im;
    } catch (...) { return nullptr; }
}

// ── window info ──────────────────────────────────────────────────────────────
struct WinInfo {
    HWND hwnd = nullptr; std::wstring title, exe, exe_path; DWORD pid = 0;
    int rect[4] = {0, 0, 0, 0}; bool minimised = false; bool fullscreen = false; int mon = 0; int z_index = 99999;
};
struct Pos {
    int from_x = 0, from_y = 0, from_w = 0, from_h = 0, to_x = 0, to_y = 0, w = 0, h = 0;
    bool has_mon = false; int mon[4] = {0, 0, 0, 0};
};

inline std::wstring win_text(HWND h) {
    int n = GetWindowTextLengthW(h); if (n <= 0) return L"";
    std::wstring s(n + 1, 0); int g = GetWindowTextW(h, s.data(), n + 1); s.resize(g); return s;
}
inline bool is_cloaked(HWND h) {
    int v = 0; DwmGetWindowAttribute(h, 14 /*DWMWA_CLOAKED*/, &v, 4); return v != 0;
}
inline bool is_fullscreen(HWND h) {
    RECT r; if (!GetWindowRect(h, &r)) return false;
    HMONITOR hm = MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{}; mi.cbSize = sizeof mi; if (!GetMonitorInfoW(hm, &mi)) return false;
    RECT m = mi.rcMonitor; return r.left <= m.left && r.top <= m.top && r.right >= m.right && r.bottom >= m.bottom;
}
inline RECT frame_rect(HWND h) {
    RECT r{};
    if (DwmGetWindowAttribute(h, 9 /*EXTENDED_FRAME_BOUNDS*/, &r, sizeof r) == 0 &&
        r.right - r.left > 10 && r.bottom - r.top > 10) return r;
    GetWindowRect(h, &r); return r;
}
inline bool is_toolwindow(HWND h) { return (GetWindowLongW(h, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) != 0; }
// Fullscreen windows are listed like any other window, but a screen-sized window is also what
// click-through overlays (GPU/Discord/Steam overlays, Rainmeter...) and wallpaper hosts look like.
// Those are not apps the user can switch to, so they are filtered out (only used for fullscreen candidates).
inline bool is_passive_overlay(HWND h) {
    LONG ex = GetWindowLongW(h, GWL_EXSTYLE);
    if (ex & (WS_EX_TRANSPARENT | WS_EX_NOACTIVATE)) return true;
    wchar_t cls[64] = {0};
    if (GetClassNameW(h, cls, 64) && (wcscmp(cls, L"Progman") == 0 || wcscmp(cls, L"WorkerW") == 0)) return true;
    return false;
}

inline std::vector<WinInfo> get_open_windows(const std::vector<Monitor>& mons, bool diag = false) {
    Rect4 v = virtual_rect(mons); int vx = v.x, vy = v.y, vw = v.w, vh = v.h;
    std::map<HWND, int> z; int rank = 0;
    for (HWND hw = GetTopWindow(nullptr); hw; hw = GetWindow(hw, GW_HWNDNEXT)) z[hw] = rank++;
    std::vector<WinInfo> results; std::map<DWORD, std::pair<std::wstring, std::wstring>> pidc;
    std::function<void(HWND)> cb = [&](HWND hwnd) {
        if (!IsWindowVisible(hwnd)) return;
        std::wstring title = win_text(hwnd);
        // diagnostics (debug.log): say why a screen-sized window is NOT listed
        const bool big = diag && is_fullscreen(hwnd);
        auto rej = [&](const char* why) { if (big) dlog(std::string("fullscreen window rejected (") + why + "): " + w2u(title.substr(0, 60))); };
        if (SKIP_TITLES.count(title)) { rej("skipped title"); return; }
        if (is_toolwindow(hwnd)) { rej("toolwindow"); return; }
        DWORD pid = 0; GetWindowThreadProcessId(hwnd, &pid);
        std::wstring exe, path; bool ok = false;
        auto it = pidc.find(pid);
        if (it != pidc.end()) { exe = it->second.first; path = it->second.second; ok = !exe.empty(); }
        else {
            HANDLE ph = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
            if (ph) { wchar_t b[2048]; DWORD n = 2048;
                if (QueryFullProcessImageNameW(ph, 0, b, &n)) { path = b; exe = fs::path(path).filename().wstring(); ok = true; }
                CloseHandle(ph); }
            pidc[pid] = {exe, path};
        }
        if (!ok) { pid = 0; exe = L"unknown.exe"; path = L""; }
        bool mini = IsIconic(hwnd) != 0;
        if (!mini && is_cloaked(hwnd)) { rej("cloaked"); return; }
        int r[4];
        if (mini) {
            WINDOWPLACEMENT wp{}; wp.length = sizeof wp; if (!GetWindowPlacement(hwnd, &wp)) return;
            RECT rr = wp.rcNormalPosition; int rw = rr.right - rr.left, rh = rr.bottom - rr.top;
            if (rw < 10 || rh < 10) { rw = 1280; rh = 720; }
            int rx = std::max(vx + floor_div(-rw, 2), std::min((int)rr.left, vx + vw - rw / 2));
            int ry = std::max(vy + floor_div(-rh, 2), std::min((int)rr.top, vy + vh - rh / 2));
            r[0] = rx; r[1] = ry; r[2] = rx + rw; r[3] = ry + rh;
        } else { RECT fr = frame_rect(hwnd); r[0] = fr.left; r[1] = fr.top; r[2] = fr.right; r[3] = fr.bottom; }
        if (r[2] - r[0] < 10 || r[3] - r[1] < 10) return;
        const bool fs = !mini && is_fullscreen(hwnd);
        if (fs && is_passive_overlay(hwnd)) { rej("passive overlay (transparent/noactivate/desktop class)"); return; }
        if (fs && diag) dlog("fullscreen window listed: " + w2u(exe) + " | " + w2u(title.substr(0, 60)));
        WinInfo w; w.hwnd = hwnd; w.fullscreen = fs; w.title = title; w.exe = exe; w.pid = pid; w.exe_path = path;
        memcpy(w.rect, r, sizeof r); w.minimised = mini;
        w.mon = mon_index(mons, (r[0] + r[2]) / 2.0, (r[1] + r[3]) / 2.0);
        auto zi = z.find(hwnd); w.z_index = zi == z.end() ? 99999 : zi->second;
        results.push_back(w);
    };
    EnumWindows([](HWND h, LPARAM lp) -> BOOL { (*(std::function<void(HWND)>*)lp)(h); return TRUE; }, (LPARAM)&cb);
    std::stable_sort(results.begin(), results.end(), [](const WinInfo& a, const WinInfo& b) {
        if (a.rect[1] != b.rect[1]) return a.rect[1] < b.rect[1];
        return a.rect[0] < b.rect[0]; });
    return results;
}

// ── capture (PrintWindow + optional screen grab). Output is stored vertically flipped, ──
// ── exactly like the Python (the card shader un-flips it). ───────────────────
inline bool grab_dc_to_image(HDC src, int sx, int sy, int w, int h, Image& out, bool printHwnd, HWND hwnd) {
    if (w <= 0 || h <= 0) return false;
    HDC sdc = GetDC(nullptr); HDC mdc = CreateCompatibleDC(sdc);
    HBITMAP bmp = CreateCompatibleBitmap(sdc, w, h); HGDIOBJ old = SelectObject(mdc, bmp);
    bool ok;
    if (printHwnd) ok = PrintWindow(hwnd, mdc, 2) != 0;   // PW_RENDERFULLCONTENT
    else ok = BitBlt(mdc, 0, 0, w, h, sdc, sx, sy, SRCCOPY | CAPTUREBLT) != 0;
    SelectObject(mdc, old);
    BITMAPINFO bi{}; bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = w; bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    out.alloc(w, h);
    int got = GetDIBits(mdc, bmp, 0, h, out.px.data(), &bi, DIB_RGB_COLORS);
    for (size_t i = 3; i < out.px.size(); i += 4) out.px[i] = 255;
    DeleteObject(bmp); DeleteDC(mdc); ReleaseDC(nullptr, sdc);
    (void)src; return ok && got > 0;
}

inline ImagePtr capture_thumb(HWND hwnd, bool minimised = false, bool allow_screen = false) {
    try {
        RECT r; int rw, rh;
        if (minimised) {
            WINDOWPLACEMENT wp{}; wp.length = sizeof wp; GetWindowPlacement(hwnd, &wp);
            RECT pr = wp.rcNormalPosition; rw = pr.right - pr.left; rh = pr.bottom - pr.top;
            if (rw < 10 || rh < 10) return nullptr;
            r = {0, 0, rw, rh};
        } else { GetWindowRect(hwnd, &r); rw = r.right - r.left; rh = r.bottom - r.top; }
        if (rw <= 0 || rh <= 0) return nullptr;
        auto img = std::make_shared<Image>();
        grab_dc_to_image(nullptr, 0, 0, rw, rh, *img, true, hwnd);
        flipV(*img);
        RECT fr = minimised ? r : frame_rect(hwnd);
        int cl = std::max<LONG>(0, fr.left - r.left), ct = std::max<LONG>(0, fr.top - r.top);
        int cr = std::min<LONG>(rw, fr.right - r.left), cb = std::min<LONG>(rh, fr.bottom - r.top);
        if (!minimised && cr - cl > 10 && cb - ct > 10 && (cl || ct || cr < rw || cb < rh))
            *img = cropImg(*img, cl, ct, cr, cb);
        if (isBlank(*img)) {
            img = nullptr;
            if (allow_screen && !minimised) {
                auto g = std::make_shared<Image>();
                if (grab_dc_to_image(nullptr, fr.left, fr.top, fr.right - fr.left, fr.bottom - fr.top, *g, false, nullptr)
                    && !isBlank(*g, false)) { flipV(*g); img = g; }   // stored flipped like the PrintWindow path (the card shader un-flips)
            }
            if (!img) return nullptr;
        }
        if (!minimised) { auto copy = std::make_shared<Image>(*img);
            std::thread([hwnd, copy] { save_thumb_disk(hwnd, *copy); }).detach(); }
        return img;
    } catch (...) { return nullptr; }
}

inline Image fit_aspect(const Image& img, const WinInfo& win) {
    int tw = win.rect[2] - win.rect[0], th = win.rect[3] - win.rect[1];
    if (tw <= 0 || th <= 0) return img;
    double ta = (double)tw / th, ia = (double)img.w / img.h;
    if (std::abs(ia / ta - 1) < 0.03) return img;
    if (ia > ta) { int nw = std::max(1, (int)(img.h * ta)); int x = (img.w - nw) / 2; return cropImg(img, x, 0, x + nw, img.h); }
    int nh = std::max(1, (int)(img.w / ta)); return cropImg(img, 0, 0, img.w, nh);
}

// ── placeholder card ─────────────────────────────────────────────────────────
inline ImagePtr exe_icon_image(const std::wstring& path, int size = 48) {
    if (path.empty()) return nullptr;
    HICON icLarge = nullptr, icSmall = nullptr;
    if (ExtractIconExW(path.c_str(), 0, &icLarge, &icSmall, 1) == 0) return nullptr;
    HICON ic = icLarge ? icLarge : icSmall; if (!ic) return nullptr;
    HDC sdc = GetDC(nullptr); HDC mdc = CreateCompatibleDC(sdc);
    BITMAPINFO bi{}; bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = size; bi.bmiHeader.biHeight = -size;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr; HBITMAP bmp = CreateDIBSection(sdc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ old = SelectObject(mdc, bmp);
    auto* p = (uint32_t*)bits; for (int i = 0; i < size * size; i++) p[i] = 0x00FF00FF;   // magenta key
    DrawIconEx(mdc, 0, 0, ic, size, size, 0, nullptr, DI_NORMAL);
    GdiFlush();
    auto im = std::make_shared<Image>(); im->alloc(size, size);
    for (int i = 0; i < size * size; i++) {
        uint8_t* s = (uint8_t*)&p[i]; uint8_t* d = &im->px[(size_t)i * 4];
        bool key = s[0] == 255 && s[1] == 0 && s[2] == 255;
        d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; d[3] = key ? 0 : 255;
    }
    SelectObject(mdc, old); DeleteObject(bmp); DeleteDC(mdc); ReleaseDC(nullptr, sdc);
    if (icLarge) DestroyIcon(icLarge); if (icSmall) DestroyIcon(icSmall);
    return im;
}
inline ImagePtr make_placeholder(const WinInfo& win) {
    int ww = std::max(win.rect[2] - win.rect[0], 200), wh = std::max(win.rect[3] - win.rect[1], 150);
    int W = 640, H = std::max(160, std::min(960, (int)((double)W * wh / ww)));
    auto img = std::make_shared<Image>(); img->alloc(W, H);
    for (int y = 0; y < H; y++) { int v = (int)(30 + 14.0 * y / H); for (int x = 0; x < W; x++) img->set(x, y, v, v, v + 6, 255); }
    ImagePtr icon = exe_icon_image(win.exe_path, 48);
    if (icon) { Image big = resizeBicubic(*icon, 128, 128); alphaOver(*img, big, (W - 128) / 2, (H - 128) / 2); }
    else {
        std::wstring t = win.title.empty() ? win.exe : win.title;
        size_t s = t.find_first_not_of(L" \t\r\n"); std::wstring ch = L"?";
        if (s != std::wstring::npos) ch = std::wstring(1, (wchar_t)towupper(t[s]));
        auto f = makeFont(L"Segoe UI", 140);
        drawTextCentered(*img, ch, *f, W / 2.0f, H / 2.0f, Gdiplus::Color(255, 120, 120, 130));
    }
    return img;   // (not flipped — same as the Python placeholder)
}

// ── wallpaper ────────────────────────────────────────────────────────────────
inline std::wstring get_wallpaper_path() {
    HKEY k; if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Control Panel\\Desktop", 0, KEY_READ, &k) != ERROR_SUCCESS) return L"";
    wchar_t b[2048]; DWORD n = sizeof b, type = 0; std::wstring p;
    if (RegQueryValueExW(k, L"Wallpaper", nullptr, &type, (LPBYTE)b, &n) == ERROR_SUCCESS && type == REG_SZ) p = b;
    RegCloseKey(k);
    std::error_code ec; return (!p.empty() && fs::exists(p, ec)) ? p : L"";
}
inline ImagePtr load_wallpaper_composite(const std::vector<Monitor>& mons, int vx, int vy, int vw, int vh) {
    std::wstring path = get_wallpaper_path(); if (path.empty()) return nullptr;
    try {
        Image src; if (!loadImageFile(path, src)) return nullptr;
        auto canvas = std::make_shared<Image>(); canvas->alloc(vw, vh); canvas->fill(13, 13, 20, 255);
        std::map<std::pair<int, int>, Image> fills;
        for (auto& m : mons) {
            int mw = m.r - m.l, mh = m.b - m.t;
            auto key = std::make_pair(mw, mh);
            if (!fills.count(key)) {
                double sc = std::max((double)mw / src.w, (double)mh / src.h);
                int nw = std::max(mw, (int)std::ceil(src.w * sc)), nh = std::max(mh, (int)std::ceil(src.h * sc));
                Image big = resizeBicubic(src, nw, nh); int ox = (nw - mw) / 2, oy = (nh - mh) / 2;
                fills[key] = cropImg(big, ox, oy, ox + mw, oy + mh);
            }
            const Image& f = fills[key];
            for (int y = 0; y < f.h; y++) { int dy = y + m.t - vy; if (dy < 0 || dy >= vh) continue;
                for (int x = 0; x < f.w; x++) { int dx = x + m.l - vx; if (dx < 0 || dx >= vw) continue;
                    memcpy(canvas->at(dx, dy), f.at(x, y), 4); } }
        }
        int big_side = std::max(vw, vh);
        if (big_side > 8192) { double f = 8192.0 / big_side;
            *canvas = resizeBicubic(*canvas, std::max(1, (int)(vw * f)), std::max(1, (int)(vh * f))); }
        return canvas;
    } catch (...) { return nullptr; }
}

// ── window actions ───────────────────────────────────────────────────────────
// Turn off the DWM open/restore/minimise transition for one window for a short while. Mission Control
// activates the picked window while its own overlay still covers the desktop; the zoom-in animation of the
// overlay is the only animation the user should see, never Windows' default restore animation.
inline void suppress_dwm_transitions(HWND h, double secs = 0.8) {
    BOOL on = TRUE; DwmSetWindowAttribute(h, 3 /*DWMWA_TRANSITIONS_FORCEDISABLED*/, &on, sizeof on);
    std::thread([h, secs] { sleep_s(secs); BOOL off = FALSE; if (IsWindow(h)) DwmSetWindowAttribute(h, 3, &off, sizeof off); }).detach();
}
inline void focus_win(HWND hwnd) {
    if (IsIconic(hwnd)) { suppress_dwm_transitions(hwnd); ShowWindow(hwnd, SW_RESTORE); }
    HWND fgw = GetForegroundWindow(); DWORD ft = GetWindowThreadProcessId(fgw, nullptr), ct = GetCurrentThreadId();
    if (ft != ct) AttachThreadInput(ft, ct, TRUE);
    SetForegroundWindow(hwnd); BringWindowToTop(hwnd);
    if (ft != ct) AttachThreadInput(ft, ct, FALSE);
}
// Where a window will be (visible frame, screen coordinates) once focus_win() has run - without touching it.
// Minimised windows come back at their stored "normal" rectangle (or maximised), so the card can fly there.
inline bool predict_activate_rect(HWND hwnd, RECT& out) {
    if (!IsWindow(hwnd)) return false;
    if (!IsIconic(hwnd)) { out = frame_rect(hwnd); return true; }
    WINDOWPLACEMENT wp{}; wp.length = sizeof wp; if (!GetWindowPlacement(hwnd, &wp)) return false;
    RECT n = wp.rcNormalPosition;
    if (wp.flags & WPF_RESTORETOMAXIMIZED) {
        MONITORINFO mi{}; mi.cbSize = sizeof mi; HMONITOR hm = MonitorFromRect(&n, MONITOR_DEFAULTTONEAREST);
        if (GetMonitorInfoW(hm, &mi)) { out = mi.rcWork; return true; }
    }
    int b = GetSystemMetrics(SM_CXSIZEFRAME) + GetSystemMetrics(SM_CXPADDEDBORDER);   // invisible resize border (Win10/11)
    out = {n.left + b, n.top, n.right - b, n.bottom - b};
    if (out.right - out.left < 10 || out.bottom - out.top < 10) out = n;
    return true;
}
// Final visible-frame position for a window dropped at a card rectangle (shared by the prediction and the real move).
inline void place_math(double card_x, double card_y, double card_w, double card_h, const Monitor& mon,
                       double frame_w, double frame_h, double& fx, double& fy) {
    double left_gap = std::max(0.0, card_x - mon.l), right_gap = std::max(0.0, mon.r - (card_x + card_w));
    double top_gap = std::max(0.0, card_y - mon.t), bottom_gap = std::max(0.0, mon.b - (card_y + card_h));
    double edge_x = left_gap <= right_gap ? mon.l + left_gap : mon.r - right_gap - frame_w;
    double edge_y = top_gap <= bottom_gap ? mon.t + top_gap : mon.b - bottom_gap - frame_h;
    auto edge_weight = [](double gap, double span) {
        double thr = span * 0.30; double t = std::min(std::max(gap / thr, 0.0), 1.0); return 1.0 - t * t * (3.0 - 2.0 * t); };
    double sw = mon.r - mon.l, sh = mon.b - mon.t;
    double xw = edge_weight(std::min(left_gap, right_gap), sw), yw = edge_weight(std::min(top_gap, bottom_gap), sh);
    double center_x = card_x + card_w / 2 - frame_w / 2, center_y = card_y + card_h / 2 - frame_h / 2;
    fx = center_x * (1.0 - xw) + edge_x * xw; fy = center_y * (1.0 - yw) + edge_y * yw;
}
inline bool predict_place_rect(HWND hwnd, double card_x, double card_y, double card_w, double card_h, const Monitor& mon, RECT& out) {
    if (!IsWindow(hwnd)) return false;
    if (IsIconic(hwnd)) {
        RECT r; if (!predict_activate_rect(hwnd, r)) return false;
        WINDOWPLACEMENT wp{}; wp.length = sizeof wp; GetWindowPlacement(hwnd, &wp);
        if (wp.flags & WPF_RESTORETOMAXIMIZED) { out = r; return true; }
        double fw = r.right - r.left, fh = r.bottom - r.top, fx, fy; place_math(card_x, card_y, card_w, card_h, mon, fw, fh, fx, fy);
        out = {py_round(fx), py_round(fy), py_round(fx + fw), py_round(fy + fh)}; return true;
    }
    RECT f = frame_rect(hwnd);
    if (is_fullscreen(hwnd) || IsZoomed(hwnd)) { out = f; return true; }
    double fw = f.right - f.left, fh = f.bottom - f.top, fx, fy; place_math(card_x, card_y, card_w, card_h, mon, fw, fh, fx, fy);
    out = {py_round(fx), py_round(fy), py_round(fx + fw), py_round(fy + fh)}; return true;
}
// Moves/restores/focuses the window. `final_frame` (optional) receives where it really ended up.
inline void place_and_focus_win(HWND hwnd, double card_x, double card_y, double card_w, double card_h, const Monitor& mon, RECT* final_frame = nullptr) {
    try {
        if (!IsWindow(hwnd)) return;
        if (!IsIconic(hwnd) && is_fullscreen(hwnd)) { focus_win(hwnd); if (final_frame) *final_frame = frame_rect(hwnd); return; }
        int width, height; RECT outer;
        if (IsIconic(hwnd)) {
            WINDOWPLACEMENT wp{}; wp.length = sizeof wp; GetWindowPlacement(hwnd, &wp);
            RECT n = wp.rcNormalPosition; width = std::max<LONG>(1, n.right - n.left); height = std::max<LONG>(1, n.bottom - n.top);
            suppress_dwm_transitions(hwnd); ShowWindow(hwnd, SW_RESTORE); sleep_s(0.05);
        } else { GetWindowRect(hwnd, &outer); width = std::max<LONG>(1, outer.right - outer.left); height = std::max<LONG>(1, outer.bottom - outer.top); }
        if (IsZoomed(hwnd) && IsIconic(hwnd) == FALSE) {
            // restored straight to maximised: nothing to move
            focus_win(hwnd); if (final_frame) *final_frame = frame_rect(hwnd); return; }
        RECT frame = frame_rect(hwnd); GetWindowRect(hwnd, &outer);
        double frame_dx = frame.left - outer.left, frame_dy = frame.top - outer.top;
        double frame_w = frame.right - frame.left, frame_h = frame.bottom - frame.top, fx, fy;
        place_math(card_x, card_y, card_w, card_h, mon, frame_w, frame_h, fx, fy);
        suppress_dwm_transitions(hwnd, 0.5);
        SetWindowPos(hwnd, nullptr, py_round(fx - frame_dx), py_round(fy - frame_dy), width, height, SWP_NOZORDER | SWP_NOACTIVATE);
        focus_win(hwnd);
        if (final_frame) *final_frame = frame_rect(hwnd);
    } catch (...) { focus_win(hwnd); }
}

// ── layout engine ────────────────────────────────────────────────────────────
// Built from measurements of a real macOS Mission Control frame (4 windows, before/after):
//   * every window gets the SAME scale (measured 0.553 on all four), never above 1.0
//   * spacing between windows is a fixed ~0.68% of the screen width (measured 17-18 px @2559),
//     left/right margins ~0.94% of the width, the window area spans from ~7.2% of the height
//     (below the Spaces bar) to ~94% (above the Dock)
//   * the arrangement is a set of left-of / right-of / above / below RELATIONS between windows;
//     the real result is the relation set that allows the LARGEST common scale (the measured
//     stacks were tight: App Store 733 + 17 gap + System Preferences 499 = the full 1249 px height)
//   * windows stay near where they were: along each axis a window sits at its original centre
//     unless a neighbour forces it away (measured vertical positions matched to ~10 px)
// Algorithm: choose a relation (H or V) for every pair of windows that overlapped on the
// desktop, maximising the common scale s (exact longest-chain computation, exhaustive search for
// up to 10 overlapping pairs, hill-climb + annealing beyond that); then place each axis
// independently: start at the original centre clamped to the range the chains allow, then push
// along the relation chains; x uses the forward (rightward) solution, y a 50/50 blend of forward
// and symmetric (both blends are feasible). These two weights were fitted to the measured frame.
// Known gap: in the measured frame the Finder window sat ~255 px further right than this model
// puts it (nothing forced it there); the cause is unknown. Fitted on ONE sample, so treat the
// placement weights as provisional.
// Used for up to RELATION_MODEL_MAX_WINDOWS (4) windows; larger counts use the original solver
// (see originalLayout below), which is the only user of pos_cache.
inline void compute_layout(const std::vector<WinInfo>& wins, int sw, int sh, PosCache& pos_cache, std::vector<Pos>& positions) {
    (void)pos_cache; positions.clear(); const int n = (int)wins.size(); if (n == 0) return;
    const double fx = 0.0094 * sw, fy = 0.0723 * sh, fw = sw - 2 * fx, fh = 0.940 * sh - fy, PAD = 0.0068 * sw;
    struct W { double w, h, cx, cy; };
    std::vector<W> v(n);
    for (int i = 0; i < n; i++) {
        const WinInfo& wd = wins[i]; double x1 = wd.rect[0], y1 = wd.rect[1], x2 = wd.rect[2], y2 = wd.rect[3];
        v[i] = {std::max(x2 - x1, 120.0), std::max(y2 - y1, 80.0), (x1 + x2) / 2.0, (y1 + y2) / 2.0};
    }
    double smax = 1.0; for (auto& w : v) smax = std::min(smax, std::min(fw / w.w, fh / w.h));
    std::vector<double> X(n), Y(n), scl(n, -1.0); double scale = smax;

    // Above this many windows the measured model below looks irregular (it was only measured with
    // 4 windows), so the ORIGINAL layout (the 1:1 port of the Python solver) is used instead:
    // windows start at their real centres (or their cached layout position if they have barely
    // moved), overlapping pairs are pushed apart along the axis of least overlap with a fixed
    // GAP, then the whole arrangement is scaled uniformly (never above 1.0) to fit the area
    // inside MARGIN / LABEL_H and centred. It also records the result in pos_cache.
    const int RELATION_MODEL_MAX_WINDOWS = 4;
    std::vector<Pos> direct; bool useDirect = false;
    auto originalLayout = [&]() {
        const size_t N = wins.size(); const double dpi = 1.0, sw_l = sw / dpi, sh_l = sh / dpi;
        const double area_x = MARGIN, area_y = MARGIN, area_w = sw - MARGIN * 2, area_h = sh - MARGIN * 2 - LABEL_H;
        const double MOVE_THRESH = 0.10;
        std::vector<std::array<double, 4>> rects;
        for (auto& win : wins) {
            double x1 = win.rect[0] / dpi, y1 = win.rect[1] / dpi, x2 = win.rect[2] / dpi, y2 = win.rect[3] / dpi;
            double rw = std::max(x2 - x1, 120.0), rh = std::max(y2 - y1, 80.0);
            std::string key = std::to_string((unsigned long long)(uintptr_t)win.hwnd);
            double acx = x1 + rw / 2.0, acy = y1 + rh / 2.0; bool use = false;
            auto it = pos_cache.find(key);
            if (it != pos_cache.end()) {
                double dx = std::abs(acx - it->second[2] * sw_l) / sw_l, dy = std::abs(acy - it->second[3] * sh_l) / sh_l;
                if (dx < MOVE_THRESH && dy < MOVE_THRESH) use = true;
            }
            double cx = use ? it->second[0] * sw_l : acx, cy = use ? it->second[1] * sh_l : acy;
            rects.push_back({cx, cy, rw, rh});
        }
        for (int iter = 0; iter < 1000; iter++) {
            bool any = false;
            for (size_t a = 0; a < N; a++) for (size_t b = a + 1; b < N; b++) {
                auto& ra = rects[a]; auto& rb = rects[b];
                double nx = (ra[2] + rb[2]) / 2 + GAP, ny = (ra[3] + rb[3]) / 2 + GAP;
                double dx = std::abs(ra[0] - rb[0]), dy = std::abs(ra[1] - rb[1]);
                if (dx < nx && dy < ny) {
                    any = true;
                    if ((nx - dx) / nx < (ny - dy) / ny) {
                        double push = (nx - dx) + 1;
                        if (ra[0] <= rb[0]) { ra[0] -= push / 2; rb[0] += push / 2; } else { ra[0] += push / 2; rb[0] -= push / 2; }
                    } else {
                        double push = (ny - dy) + 1;
                        if (ra[1] <= rb[1]) { ra[1] -= push / 2; rb[1] += push / 2; } else { ra[1] += push / 2; rb[1] -= push / 2; }
                    }
                }
            }
            if (!any) break;
        }
        double bx1 = 1e18, by1 = 1e18, bx2 = -1e18, by2 = -1e18;
        for (auto& r : rects) { bx1 = std::min(bx1, r[0] - r[2] / 2); by1 = std::min(by1, r[1] - r[3] / 2);
                                bx2 = std::max(bx2, r[0] + r[2] / 2); by2 = std::max(by2, r[1] + r[3] / 2); }
        double bw = std::max(bx2 - bx1, 1.0), bh = std::max(by2 - by1, 1.0);
        double sc = std::min({area_w / bw, area_h / bh, 1.0});
        double bcx = bx1 + bw / 2, bcy = by1 + bh / 2, acx = area_x + area_w / 2, acy = area_y + area_h / 2;
        for (size_t i = 0; i < N; i++) {
            auto& wd = wins[i]; auto& r = rects[i];
            double x1 = wd.rect[0] / dpi, y1 = wd.rect[1] / dpi, x2 = wd.rect[2] / dpi, y2 = wd.rect[3] / dpi;
            double rw = std::max(x2 - x1, 120.0), rh = std::max(y2 - y1, 80.0);
            pos_cache[std::to_string((unsigned long long)(uintptr_t)wd.hwnd)] =
                {r[0] / sw_l, r[1] / sh_l, (x1 + rw / 2.0) / sw_l, (y1 + rh / 2.0) / sh_l};
        }
        direct.assign(N, Pos());
        for (size_t i = 0; i < N; i++) {
            auto& r = rects[i]; Pos p;
            double nx = (r[0] - bcx) * sc, ny = (r[1] - bcy) * sc;
            p.w = std::max(py_round(r[2] * sc), 80); p.h = std::max(py_round(r[3] * sc), 50);
            p.to_x = py_round(acx + nx - r[2] * sc / 2); p.to_y = py_round(acy + ny - r[3] * sc / 2);
            direct[i] = p;
        }
        scale = sc; useDirect = true;
    };

    if (n == 1) { X[0] = fx + fw / 2; Y[0] = fy + fh / 2; }
    else if (n > RELATION_MODEL_MAX_WINDOWS) { originalLayout(); }
    else {
        std::vector<int> orderX(n), orderY(n), rankX(n), rankY(n);
        for (int i = 0; i < n; i++) orderX[i] = orderY[i] = i;
        std::stable_sort(orderX.begin(), orderX.end(), [&](int a, int b) { return v[a].cx < v[b].cx; });
        std::stable_sort(orderY.begin(), orderY.end(), [&](int a, int b) { return v[a].cy < v[b].cy; });
        for (int i = 0; i < n; i++) { rankX[orderX[i]] = i; rankY[orderY[i]] = i; }
        std::vector<char> rel((size_t)n * n, 0);                 // rel[i*n+j], i<j : 0 = H, 1 = V
        std::vector<std::pair<int, int>> flip;                   // pairs that overlapped on the desktop
        std::vector<char> init;
        for (int i = 0; i < n; i++) for (int j = i + 1; j < n; j++) {
            double dx = std::abs(v[i].cx - v[j].cx), dy = std::abs(v[i].cy - v[j].cy);
            double gx = dx - (v[i].w + v[j].w) / 2, gy = dy - (v[i].h + v[j].h) / 2;
            rel[(size_t)i * n + j] = (gx / fw >= gy / fh) ? 0 : 1;
            if (gx < 0 && gy < 0) flip.push_back({i, j});
        }
        init = rel;
        // predecessor lists per axis from the relations (edge direction follows the anchor order)
        auto buildPreds = [&](std::vector<std::vector<int>>& ph, std::vector<std::vector<int>>& pv) {
            ph.assign(n, {}); pv.assign(n, {});
            for (int i = 0; i < n; i++) for (int j = i + 1; j < n; j++) {
                if (rel[(size_t)i * n + j] == 0) { if (rankX[i] < rankX[j]) ph[j].push_back(i); else ph[i].push_back(j); }
                else                              { if (rankY[i] < rankY[j]) pv[j].push_back(i); else pv[i].push_back(j); }
            }
        };
        auto axisFits = [&](const std::vector<std::vector<int>>& pred, const std::vector<int>& order, bool horiz, double s) {
            const double limit = horiz ? fw : fh; static thread_local std::vector<double> best; best.assign(n, 0.0);
            for (int b : order) { double e = (horiz ? v[b].w : v[b].h) * s, m = e;
                for (int a : pred[b]) m = std::max(m, best[a] + PAD + e);
                best[b] = m; if (m > limit) return false; }
            return true; };
        auto axisScale = [&](const std::vector<std::vector<int>>& pred, const std::vector<int>& order, bool horiz) {
            auto fits = [&](double s) { return axisFits(pred, order, horiz, s); };
            if (fits(smax)) return smax;
            double lo = 0.02, hi = smax; if (!fits(lo)) return lo;
            for (int k = 0; k < 26; k++) { double mid = (lo + hi) / 2; if (fits(mid)) lo = mid; else hi = mid; }
            return lo; };
        std::vector<std::vector<int>> PH, PV;
        auto evalScale = [&]() { buildPreds(PH, PV);
            return std::min(axisScale(PH, orderX, true), axisScale(PV, orderY, false)); };

        const size_t K = flip.size(); double bestS = evalScale(); std::vector<char> bestRel = rel;
        long evals = 0; const long maxEvals = std::max(80L, 2000000L / ((long)n * n));
        if (K > 0 && K <= 10) {                                   // exhaustive
            int bestDist = 0;
            for (unsigned mask = 0; mask < (1u << K); mask++) {
                int dist = 0;
                for (size_t k = 0; k < K; k++) {
                    char r = (mask >> k) & 1; rel[(size_t)flip[k].first * n + flip[k].second] = r;
                    if (r != init[(size_t)flip[k].first * n + flip[k].second]) dist++; }
                double s = evalScale();
                if (s > bestS + 1e-6 || (std::abs(s - bestS) <= 1e-6 && dist < bestDist)) { bestS = s; bestRel = rel; bestDist = dist; }
            }
        } else if (K > 10) {                                      // hill-climb from several starts + perturbation, eval-budgeted
            auto fitsAt = [&](double s) { return axisFits(PH, orderX, true, s) && axisFits(PV, orderY, false, s); };
            auto climb = [&]() { double cur = evalScale();
                for (int pass = 0; pass < 6 && evals < maxEvals; pass++) { bool imp = false;
                    for (auto& pr : flip) {
                        if (evals++ >= maxEvals) break;
                        char& r = rel[(size_t)pr.first * n + pr.second]; r ^= 1; buildPreds(PH, PV);
                        if (fitsAt(std::min(smax, cur * 1.002))) { cur = evalScale(); imp = true; } else r ^= 1; }
                    if (!imp) break; }
                return cur; };
            std::vector<std::vector<char>> starts; starts.push_back(init);
            { auto r = init; for (auto& pr : flip) r[(size_t)pr.first * n + pr.second] = 0; starts.push_back(r); }
            { auto r = init; for (auto& pr : flip) r[(size_t)pr.first * n + pr.second] = 1; starts.push_back(r); }
            unsigned long long seed = 88172645463325252ULL; auto rnd = [&]() { seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17; return seed; };
            for (auto& st : starts) { rel = st; double cur = climb(); if (cur > bestS + 1e-6) { bestS = cur; bestRel = rel; } }
            while (evals < maxEvals) {                            // perturb the best and climb again
                rel = bestRel; for (int k = 0; k < 3; k++) { auto& pr = flip[rnd() % K]; rel[(size_t)pr.first * n + pr.second] ^= 1; }
                double cur = climb(); if (cur > bestS + 1e-6) { bestS = cur; bestRel = rel; }
                evals += 3;
            }
        }
        rel = bestRel; scale = bestS * 0.998;                     // small slack so the placement passes converge
        buildPreds(PH, PV);
        auto placeAxis = [&](const std::vector<std::vector<int>>& pred, const std::vector<int>& order, bool horiz, double lam, std::vector<double>& out) {
            const double wlo = horiz ? fx : fy, whi = horiz ? fx + fw : fy + fh;
            auto ext = [&](int i) { return (horiz ? v[i].w : v[i].h) * scale; };
            std::vector<std::vector<int>> succ(n); for (int b = 0; b < n; b++) for (int p : pred[b]) succ[p].push_back(b);
            std::vector<double> lo(n), hi(n), a(n), f(n), g(n);
            for (int i = 0; i < n; i++) { lo[i] = wlo + ext(i) / 2; hi[i] = whi - ext(i) / 2; }
            for (int b : order) for (int p : pred[b]) lo[b] = std::max(lo[b], lo[p] + (ext(p) + ext(b)) / 2 + PAD);
            for (int k = n - 1; k >= 0; k--) { int p = order[k]; for (int q : succ[p]) hi[p] = std::min(hi[p], hi[q] - (ext(p) + ext(q)) / 2 - PAD); }
            for (int i = 0; i < n; i++) { double c = horiz ? v[i].cx : v[i].cy; a[i] = std::min(std::max(c, lo[i]), std::max(lo[i], hi[i])); }
            f = a; g = a;
            for (int b : order) for (int p : pred[b]) f[b] = std::max(f[b], f[p] + (ext(p) + ext(b)) / 2 + PAD);
            for (int k = n - 1; k >= 0; k--) { int p = order[k]; for (int q : succ[p]) g[p] = std::min(g[p], g[q] - (ext(p) + ext(q)) / 2 - PAD); }
            for (int i = 0; i < n; i++) out[i] = std::min(std::max((1 - lam) * (f[i] + g[i]) / 2 + lam * f[i], wlo + ext(i) / 2), whi - ext(i) / 2);
        };
        placeAxis(PH, orderX, true, 1.0, X); placeAxis(PV, orderY, false, 0.5, Y);   // lambda per axis fitted to the measured frame
    }
    dlog("layout n=" + std::to_string(n) + (n > RELATION_MODEL_MAX_WINDOWS ? " mode=original-solver" : " mode=measured-model") + " scale=" + std::to_string(scale));

    std::vector<Pos> out(n);
    for (int i = 0; i < n; i++) {
        if (useDirect) { out[i] = direct[i]; continue; }
        const double si = scl[i] > 0 ? scl[i] : scale;
        int tw = std::max(py_round(v[i].w * si), 56), th = std::max(py_round(v[i].h * si), 36);
        Pos p; p.to_x = py_round(X[i] - tw / 2.0); p.to_y = py_round(Y[i] - th / 2.0); p.w = tw; p.h = th; out[i] = p;
    }
    for (int i = 0; i < n; i++) {
        const WinInfo& wd = wins[i]; Pos& p = out[i]; const int tw = p.w, th = p.h, to_x = p.to_x, to_y = p.to_y;
        if (wd.minimised) {
            double ccx = to_x + tw / 2.0, ccy = to_y + th / 2.0;
            double dl = ccx, dr = sw - ccx, dt = ccy, db = sh - ccy, nearest = std::min({dl, dr, dt, db});
            if (nearest == dl) { p.from_x = -tw - 20; p.from_y = to_y; }
            else if (nearest == dr) { p.from_x = sw + 20; p.from_y = to_y; }
            else if (nearest == dt) { p.from_x = to_x; p.from_y = -th - 20; }
            else { p.from_x = to_x; p.from_y = sh + 20; }
            p.from_w = tw; p.from_h = th;
        } else {
            double x1 = wd.rect[0], y1 = wd.rect[1], x2 = wd.rect[2], y2 = wd.rect[3];
            double raw_w = std::max(x2 - x1, 80.0), raw_h = std::max(y2 - y1, 50.0);
            p.from_x = py_round(std::max(-raw_w * .5, std::min(x1, sw - raw_w * .5)));
            p.from_y = py_round(std::max(-raw_h * .5, std::min(y1, sh - raw_h * .5)));
            p.from_w = py_round(raw_w); p.from_h = py_round(raw_h);
        }
        positions.push_back(p);
    }
}

// ── easing / springs ─────────────────────────────────────────────────────────
// Overview open/close motion: a critically damped spring (damping ratio 1, mass 1) with a
// 0.25 s response, i.e. omega = 2*pi/0.25, stiffness = omega^2 (64*pi^2), damping = 2*omega
// (16*pi), settling after 0.4 s. These values come from OmniWM's reverse-engineering of macOS
// Mission Control (Sources/OmniWM/Core/Overview/OverviewNativeTransition.swift and
// Tests/OmniWMTests/OverviewNativeAnimationTests.swift) - a third-party claim, not verified
// against Apple. Step response of that spring from rest: u(t) = 1 - (1 + w*t) * exp(-w*t).
static const double SPRING_RESPONSE = 0.25;
static const double SPRING_SETTLE   = 0.40;
inline double spring_critical(double t) {
    const double w = 2.0 * 3.14159265358979323846 / SPRING_RESPONSE;
    if (t <= 0) return 0.0; if (t >= SPRING_SETTLE) return 1.0;
    return 1.0 - (1.0 + w * t) * std::exp(-w * t);
}
inline double ease_out_cubic(double t) { return 1 - std::pow(1 - t, 3); }
inline double ease_in_expo(double t)   { return t > 0 ? std::pow(2.0, 10 * (t - 1)) : 0.0; }
inline double ease_out_expo(double t)  { return t < 1 ? 1 - std::pow(2.0, -10 * t) : 1.0; }

// run f(i) for i in [0,n) on up to `workers` threads
template <class F> inline void parallel_for(size_t n, size_t workers, F f) {
    std::atomic<size_t> idx{0}; std::vector<std::thread> ts;
    for (size_t w = 0; w < std::min(n, workers); w++)
        ts.emplace_back([&] { for (;;) { size_t i = idx++; if (i >= n) break; f(i); } });
    for (auto& t : ts) t.join();
}
