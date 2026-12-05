// Mission Control (C++ port) - shared helpers: includes, JSON, paths, images, GDI+ text
#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <dwmapi.h>
#include <algorithm>
// (Gdiplus min/max shim lives in main.cpp at global scope, before this header)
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

namespace fs = std::filesystem;

// ── constants ────────────────────────────────────────────────────────────────
static const int    LABEL_H     = 26;
static const int    MARGIN      = 48;
static const int    GAP         = 24;
static const int    ANIM_MS     = 300;
static const int    ANIM_OUT_MS = 180;
static double       g_UI_SCALE  = 1.0;

// ── time ─────────────────────────────────────────────────────────────────────
inline double now_s() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
inline void sleep_s(double s) { std::this_thread::sleep_for(std::chrono::duration<double>(s)); }

// ── strings ──────────────────────────────────────────────────────────────────
inline std::string w2u(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}
inline std::wstring u2w(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}
inline std::wstring lower(std::wstring s) { for (auto& c : s) c = (wchar_t)towlower(c); return s; }
inline std::wstring replace_all(std::wstring s, const std::wstring& a, const std::wstring& b) {
    size_t p = 0;
    while ((p = s.find(a, p)) != std::wstring::npos) { s.replace(p, a.size(), b); p += b.size(); }
    return s;
}
inline int floor_div(int a, int b) { return (int)std::floor((double)a / b); }
inline int py_round(double v) { return (int)std::nearbyint(v); }   // banker's rounding like Python round()

// ── paths / files ────────────────────────────────────────────────────────────
inline fs::path app_dir() {
    wchar_t buf[2048]; DWORD n = GetEnvironmentVariableW(L"APPDATA", buf, 2048);
    fs::path base = (n > 0 && n < 2048) ? fs::path(buf) : fs::path(".");
    return base / L"MissionControl";
}
inline fs::path exe_path() { wchar_t b[MAX_PATH * 2]; GetModuleFileNameW(nullptr, b, MAX_PATH * 2); return fs::path(b); }
inline bool read_file(const fs::path& p, std::string& out) {
    std::ifstream f(p, std::ios::binary); if (!f) return false;
    std::stringstream ss; ss << f.rdbuf(); out = ss.str(); return true;
}
inline bool write_file(const fs::path& p, const std::string& s) {
    std::error_code ec; fs::create_directories(p.parent_path(), ec);
    std::ofstream f(p, std::ios::binary); if (!f) return false; f << s; return true;
}
inline void dlog(const std::string& msg) {
    try {
        fs::path p = app_dir() / L"debug.log";
        std::error_code ec; fs::create_directories(p.parent_path(), ec);
        if (fs::exists(p, ec) && fs::file_size(p, ec) > 200000) fs::remove(p, ec);
        SYSTEMTIME st; GetLocalTime(&st);
        char t[32]; snprintf(t, sizeof t, "%02d:%02d:%02d ", st.wHour, st.wMinute, st.wSecond);
        std::ofstream f(p, std::ios::app | std::ios::binary); f << t << msg << "\n";
    } catch (...) {}
}

// ── mini JSON ────────────────────────────────────────────────────────────────
struct JVal {
    enum T { Null, Bool, Num, Str, Arr, Obj } t = Null;
    bool b = false; double n = 0; std::string s;
    std::vector<JVal> a; std::vector<std::pair<std::string, JVal>> o;
    const JVal* get(const std::string& k) const {
        for (auto& kv : o) if (kv.first == k) return &kv.second;
        return nullptr;
    }
};
struct JParser {
    const std::string& s; size_t i = 0; bool ok = true;
    explicit JParser(const std::string& src) : s(src) {}
    void ws() { while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) i++; }
    static void put_utf8(std::string& o, unsigned cp) {
        if (cp < 0x80) o += (char)cp;
        else if (cp < 0x800) { o += (char)(0xC0 | (cp >> 6)); o += (char)(0x80 | (cp & 63)); }
        else if (cp < 0x10000) { o += (char)(0xE0 | (cp >> 12)); o += (char)(0x80 | ((cp >> 6) & 63)); o += (char)(0x80 | (cp & 63)); }
        else { o += (char)(0xF0 | (cp >> 18)); o += (char)(0x80 | ((cp >> 12) & 63)); o += (char)(0x80 | ((cp >> 6) & 63)); o += (char)(0x80 | (cp & 63)); }
    }
    std::string str() {
        std::string o; i++;   // opening quote
        while (i < s.size() && s[i] != '"') {
            char c = s[i++];
            if (c != '\\') { o += c; continue; }
            if (i >= s.size()) { ok = false; break; }
            char e = s[i++];
            switch (e) {
            case 'n': o += '\n'; break; case 't': o += '\t'; break; case 'r': o += '\r'; break;
            case 'b': o += '\b'; break; case 'f': o += '\f'; break;
            case 'u': {
                if (i + 4 > s.size()) { ok = false; return o; }
                unsigned cp = (unsigned)strtoul(s.substr(i, 4).c_str(), nullptr, 16); i += 4;
                if (cp >= 0xD800 && cp < 0xDC00 && i + 6 <= s.size() && s[i] == '\\' && s[i + 1] == 'u') {
                    unsigned lo = (unsigned)strtoul(s.substr(i + 2, 4).c_str(), nullptr, 16); i += 6;
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                }
                put_utf8(o, cp); break; }
            default: o += e;
            }
        }
        if (i >= s.size()) ok = false; else i++;
        return o;
    }
    JVal val() {
        JVal v; ws();
        if (i >= s.size()) { ok = false; return v; }
        char c = s[i];
        if (c == '{') {
            v.t = JVal::Obj; i++; ws();
            if (i < s.size() && s[i] == '}') { i++; return v; }
            while (ok) {
                ws(); if (i >= s.size() || s[i] != '"') { ok = false; break; }
                std::string k = str(); ws();
                if (i >= s.size() || s[i] != ':') { ok = false; break; }
                i++; v.o.emplace_back(k, val()); ws();
                if (i < s.size() && s[i] == ',') { i++; continue; }
                if (i < s.size() && s[i] == '}') { i++; break; }
                ok = false;
            }
        } else if (c == '[') {
            v.t = JVal::Arr; i++; ws();
            if (i < s.size() && s[i] == ']') { i++; return v; }
            while (ok) {
                v.a.push_back(val()); ws();
                if (i < s.size() && s[i] == ',') { i++; continue; }
                if (i < s.size() && s[i] == ']') { i++; break; }
                ok = false;
            }
        } else if (c == '"') { v.t = JVal::Str; v.s = str(); }
        else if (s.compare(i, 4, "true") == 0) { v.t = JVal::Bool; v.b = true; i += 4; }
        else if (s.compare(i, 5, "false") == 0) { v.t = JVal::Bool; v.b = false; i += 5; }
        else if (s.compare(i, 4, "null") == 0) { i += 4; }
        else {
            char* end = nullptr; double d = strtod(s.c_str() + i, &end);
            if (end == s.c_str() + i) { ok = false; return v; }
            v.t = JVal::Num; v.n = d; i = end - s.c_str();
        }
        return v;
    }
};
inline bool json_parse(const std::string& src, JVal& out) {
    JParser p(src); out = p.val(); p.ws();
    return p.ok && p.i == src.size();
}
inline std::string json_escape(const std::string& s) {
    std::string o = "\"";
    for (unsigned char c : s) {
        if (c == '"') o += "\\\""; else if (c == '\\') o += "\\\\";
        else if (c == '\n') o += "\\n"; else if (c == '\r') o += "\\r"; else if (c == '\t') o += "\\t";
        else if (c < 0x20) { char b[8]; snprintf(b, sizeof b, "\\u%04x", c); o += b; }
        else o += (char)c;
    }
    return o + "\"";
}

// ── Image (straight-alpha BGRA, top-down) ────────────────────────────────────
struct Image {
    int w = 0, h = 0; std::vector<uint8_t> px;
    void alloc(int W, int H) { w = W; h = H; px.assign((size_t)W * H * 4, 0); }
    uint8_t* at(int x, int y) { return &px[((size_t)y * w + x) * 4]; }
    const uint8_t* at(int x, int y) const { return &px[((size_t)y * w + x) * 4]; }
    void set(int x, int y, int r, int g, int b, int a) {
        uint8_t* p = at(x, y); p[0] = (uint8_t)b; p[1] = (uint8_t)g; p[2] = (uint8_t)r; p[3] = (uint8_t)a;
    }
    void fill(int r, int g, int b, int a) { for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) set(x, y, r, g, b, a); }
};
using ImagePtr = std::shared_ptr<Image>;

inline void flipV(Image& im) {
    size_t row = (size_t)im.w * 4;
    std::vector<uint8_t> tmp(row);
    for (int y = 0; y < im.h / 2; y++) {
        uint8_t* a = &im.px[y * row]; uint8_t* b = &im.px[(size_t)(im.h - 1 - y) * row];
        memcpy(tmp.data(), a, row); memcpy(a, b, row); memcpy(b, tmp.data(), row);
    }
}
inline Image cropImg(const Image& s, int x0, int y0, int x1, int y1) {
    x0 = std::max(0, x0); y0 = std::max(0, y0); x1 = std::min(s.w, x1); y1 = std::min(s.h, y1);
    Image d; if (x1 <= x0 || y1 <= y0) { d.alloc(1, 1); return d; }
    d.alloc(x1 - x0, y1 - y0);
    for (int y = y0; y < y1; y++) memcpy(d.at(0, y - y0), s.at(x0, y), (size_t)(x1 - x0) * 4);
    return d;
}
// Area-averaged resize in premultiplied space (good for the 2x/3x/4x supersample downscales)
inline Image resizeArea(const Image& s, int nw, int nh) {
    nw = std::max(1, nw); nh = std::max(1, nh);
    if (nw == s.w && nh == s.h) return s;
    std::vector<float> tmp((size_t)nw * s.h * 4);
    double sx = (double)s.w / nw;
    for (int y = 0; y < s.h; y++) for (int x = 0; x < nw; x++) {
        double a0 = x * sx, a1 = (x + 1) * sx; double acc[4] = {0, 0, 0, 0}, wsum = 0;
        for (int i = (int)std::floor(a0); i < std::min(s.w, (int)std::ceil(a1)); i++) {
            double wgt = std::min<double>(i + 1, a1) - std::max<double>(i, a0); if (wgt <= 0) continue;
            const uint8_t* p = s.at(i, y); double al = p[3] / 255.0;
            acc[0] += p[0] * al * wgt; acc[1] += p[1] * al * wgt; acc[2] += p[2] * al * wgt; acc[3] += al * wgt; wsum += wgt;
        }
        float* o = &tmp[((size_t)y * nw + x) * 4];
        for (int k = 0; k < 4; k++) o[k] = (float)(acc[k] / wsum);
    }
    Image d; d.alloc(nw, nh); double sy = (double)s.h / nh;
    for (int y = 0; y < nh; y++) for (int x = 0; x < nw; x++) {
        double a0 = y * sy, a1 = (y + 1) * sy; double acc[4] = {0, 0, 0, 0}, wsum = 0;
        for (int j = (int)std::floor(a0); j < std::min(s.h, (int)std::ceil(a1)); j++) {
            double wgt = std::min<double>(j + 1, a1) - std::max<double>(j, a0); if (wgt <= 0) continue;
            const float* p = &tmp[((size_t)j * nw + x) * 4];
            for (int k = 0; k < 4; k++) acc[k] += p[k] * wgt; wsum += wgt;
        }
        double A = acc[3] / wsum; uint8_t* o = d.at(x, y);
        if (A > 1e-6) for (int k = 0; k < 3; k++) o[k] = (uint8_t)std::clamp((int)std::lround(acc[k] / wsum / A), 0, 255);
        o[3] = (uint8_t)std::clamp((int)std::lround(A * 255.0), 0, 255);
    }
    return d;
}
// High-quality bicubic resize via GDI+ (up- and down-scaling photos)
inline Image resizeBicubic(const Image& s, int nw, int nh) {
    nw = std::max(1, nw); nh = std::max(1, nh);
    Image d; d.alloc(nw, nh);
    Gdiplus::Bitmap sb(s.w, s.h, s.w * 4, PixelFormat32bppARGB, (BYTE*)s.px.data());
    Gdiplus::Bitmap db(nw, nh, nw * 4, PixelFormat32bppARGB, d.px.data());
    Gdiplus::Graphics g(&db);
    g.SetCompositingMode(Gdiplus::CompositingModeSourceCopy);
    g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
    g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
    Gdiplus::ImageAttributes ia; ia.SetWrapMode(Gdiplus::WrapModeTileFlipXY);
    g.DrawImage(&sb, Gdiplus::Rect(0, 0, nw, nh), 0, 0, s.w, s.h, Gdiplus::UnitPixel, &ia);
    return d;
}
inline void alphaOver(Image& dst, const Image& src, int ox, int oy) {
    for (int y = 0; y < src.h; y++) {
        int dy = y + oy; if (dy < 0 || dy >= dst.h) continue;
        for (int x = 0; x < src.w; x++) {
            int dx = x + ox; if (dx < 0 || dx >= dst.w) continue;
            const uint8_t* s = src.at(x, y); uint8_t* d = dst.at(dx, dy);
            double sa = s[3] / 255.0, da = d[3] / 255.0, oa = sa + da * (1 - sa);
            if (oa <= 0) { d[0] = d[1] = d[2] = d[3] = 0; continue; }
            for (int k = 0; k < 3; k++) d[k] = (uint8_t)std::clamp((int)std::lround((s[k] * sa + d[k] * da * (1 - sa)) / oa), 0, 255);
            d[3] = (uint8_t)std::lround(oa * 255);
        }
    }
}
// Failed capture test (mirrors _is_blank)
inline bool isBlank(const Image& im, bool strict = true) {
    if (im.w <= 0 || im.h <= 0) return true;
    const int N = 64; std::vector<double> sum(N * N, 0.0); std::vector<int> cnt(N * N, 0);
    for (int y = 0; y < im.h; y++) {
        int cy = std::min(N - 1, y * N / im.h);
        for (int x = 0; x < im.w; x++) {
            int cx = std::min(N - 1, x * N / im.w); const uint8_t* p = im.at(x, y);
            sum[cy * N + cx] += (299 * p[2] + 587 * p[1] + 114 * p[0]) / 1000.0; cnt[cy * N + cx]++;
        }
    }
    double mn = 1e9, mx = -1e9; int dark = 0;
    for (int i = 0; i < N * N; i++) {
        double v = cnt[i] ? sum[i] / cnt[i] : 0; mn = std::min(mn, v); mx = std::max(mx, v); if (v < 8) dark++;
    }
    if (mx - mn < 4) return true;
    if (strict) return (double)dark / (N * N) > 0.90;
    return false;
}
inline bool getEncoderClsid(const wchar_t* mime, CLSID* clsid) {
    UINT num = 0, size = 0; Gdiplus::GetImageEncodersSize(&num, &size); if (!size) return false;
    std::vector<uint8_t> buf(size); auto* enc = (Gdiplus::ImageCodecInfo*)buf.data();
    Gdiplus::GetImageEncoders(num, size, enc);
    for (UINT i = 0; i < num; i++) if (wcscmp(enc[i].MimeType, mime) == 0) { *clsid = enc[i].Clsid; return true; }
    return false;
}
inline bool saveJpeg(const fs::path& p, const Image& im, int quality = 85) {
    std::error_code ec; fs::create_directories(p.parent_path(), ec);
    CLSID c; if (!getEncoderClsid(L"image/jpeg", &c)) return false;
    Gdiplus::Bitmap bm(im.w, im.h, im.w * 4, PixelFormat32bppARGB, (BYTE*)im.px.data());
    ULONG q = quality; Gdiplus::EncoderParameters ep; ep.Count = 1;
    ep.Parameter[0].Guid = Gdiplus::EncoderQuality; ep.Parameter[0].Type = Gdiplus::EncoderParameterValueTypeLong;
    ep.Parameter[0].NumberOfValues = 1; ep.Parameter[0].Value = &q;
    return bm.Save(p.c_str(), &c, &ep) == Gdiplus::Ok;
}
inline bool loadImageFile(const fs::path& p, Image& out) {
    Gdiplus::Bitmap bm(p.c_str()); if (bm.GetLastStatus() != Gdiplus::Ok) return false;
    int w = bm.GetWidth(), h = bm.GetHeight(); if (w <= 0 || h <= 0) return false;
    Gdiplus::BitmapData bd; Gdiplus::Rect r(0, 0, w, h);
    if (bm.LockBits(&r, Gdiplus::ImageLockModeRead, PixelFormat32bppARGB, &bd) != Gdiplus::Ok) return false;
    out.alloc(w, h);
    for (int y = 0; y < h; y++) memcpy(out.at(0, y), (uint8_t*)bd.Scan0 + (size_t)y * bd.Stride, (size_t)w * 4);
    bm.UnlockBits(&bd); return true;
}

// ── software shapes with "replace" semantics (like PIL ImageDraw / pygame.draw on RGBA) ──
inline bool inRR(double px, double py, double x0, double y0, double x1, double y1, double r) {
    if (px < x0 || px > x1 || py < y0 || py > y1) return false;
    double dx = std::max({x0 + r - px, px - (x1 - r), 0.0}), dy = std::max({y0 + r - py, py - (y1 - r), 0.0});
    return dx * dx + dy * dy <= r * r;
}
// inclusive pixel coords [x0..x1] x [y0..y1]
inline void fillRR(Image& im, int x0, int y0, int x1, int y1, int r, int R, int G, int B, int A) {
    for (int y = std::max(0, y0); y <= std::min(im.h - 1, y1); y++)
        for (int x = std::max(0, x0); x <= std::min(im.w - 1, x1); x++)
            if (inRR(x + .5, y + .5, x0, y0, x1 + 1, y1 + 1, r)) im.set(x, y, R, G, B, A);
}
inline void outlineRR(Image& im, int x0, int y0, int x1, int y1, int r, int w, int R, int G, int B, int A) {
    for (int y = std::max(0, y0); y <= std::min(im.h - 1, y1); y++)
        for (int x = std::max(0, x0); x <= std::min(im.w - 1, x1); x++) {
            double cx = x + .5, cy = y + .5;
            if (inRR(cx, cy, x0, y0, x1 + 1, y1 + 1, r) &&
                !inRR(cx, cy, x0 + w, y0 + w, x1 + 1 - w, y1 + 1 - w, std::max(0, r - w)))
                im.set(x, y, R, G, B, A);
        }
}

// circle: pixel indices, centre (cx,cy) is a pixel coordinate (pygame.draw.circle semantics)
inline void fillCircle(Image& im, int cx, int cy, int r, int R, int G, int B, int A, int ringWidth = 0) {
    for (int y = std::max(0, cy - r); y <= std::min(im.h - 1, cy + r); y++)
        for (int x = std::max(0, cx - r); x <= std::min(im.w - 1, cx + r); x++) {
            long d2 = (long)(x - cx) * (x - cx) + (long)(y - cy) * (y - cy);
            if (d2 > (long)r * r) continue;
            if (ringWidth > 0) { int ri = r - ringWidth; if (ri > 0 && d2 < (long)ri * ri) continue; }
            im.set(x, y, R, G, B, A);
        }
}
// ellipse by inclusive bbox (PIL ImageDraw.ellipse); ring>0 draws outline only
inline void ellipseBox(Image& im, double x0, double y0, double x1, double y1, int R, int G, int B, int A, int ring = 0) {
    double cx = (x0 + x1 + 1) / 2, cy = (y0 + y1 + 1) / 2, rx = (x1 - x0 + 1) / 2, ry = (y1 - y0 + 1) / 2;
    for (int y = std::max(0, (int)std::floor(y0)); y <= std::min(im.h - 1, (int)std::ceil(y1)); y++)
        for (int x = std::max(0, (int)std::floor(x0)); x <= std::min(im.w - 1, (int)std::ceil(x1)); x++) {
            double dx = (x + .5 - cx) / rx, dy = (y + .5 - cy) / ry;
            if (dx * dx + dy * dy > 1.0) continue;
            if (ring > 0) { double ix = (x + .5 - cx) / (rx - ring), iy = (y + .5 - cy) / (ry - ring);
                            if (rx - ring > 0 && ix * ix + iy * iy < 1.0) continue; }
            im.set(x, y, R, G, B, A);
        }
}

// ── GDI+ text ────────────────────────────────────────────────────────────────
inline std::unique_ptr<Gdiplus::Font> makeFont(const wchar_t* family, float px, bool bold = false) {
    Gdiplus::FontFamily ff(family);
    if (!ff.IsAvailable()) {
        const Gdiplus::FontFamily* g = Gdiplus::FontFamily::GenericSansSerif();
        return std::make_unique<Gdiplus::Font>(g, px, bold ? Gdiplus::FontStyleBold : Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
    }
    return std::make_unique<Gdiplus::Font>(&ff, px, bold ? Gdiplus::FontStyleBold : Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
}
inline std::unique_ptr<Gdiplus::StringFormat> typoFormat() {
    auto sf = std::make_unique<Gdiplus::StringFormat>(Gdiplus::StringFormat::GenericTypographic());
    sf->SetFormatFlags(sf->GetFormatFlags() | Gdiplus::StringFormatFlagsMeasureTrailingSpaces | Gdiplus::StringFormatFlagsNoWrap);
    return sf;
}
// Ink bounding box of text drawn at origin (0,0) — equivalent of PIL font.getbbox()
inline void inkBBox(const std::wstring& t, Gdiplus::Font& f, int& l, int& tp, int& r, int& b) {
    l = tp = r = b = 0; if (t.empty()) return;
    const int OFF = 32; float px = f.GetSize();
    int W = (int)(t.size() * px * 1.3f) + OFF * 2 + 16, H = (int)(px * 3) + OFF * 2;
    Image im; im.alloc(W, H);
    Gdiplus::Bitmap bm(W, H, W * 4, PixelFormat32bppARGB, im.px.data());
    Gdiplus::Graphics g(&bm); g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAlias);
    Gdiplus::SolidBrush br(Gdiplus::Color(255, 255, 255, 255)); auto sfp = typoFormat(); Gdiplus::StringFormat& sf = *sfp;
    g.DrawString(t.c_str(), -1, &f, Gdiplus::PointF((float)OFF, (float)OFF), &sf, &br);
    int mnx = W, mny = H, mxx = -1, mxy = -1;
    for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) if (im.at(x, y)[3] > 0) {
        mnx = std::min(mnx, x); mny = std::min(mny, y); mxx = std::max(mxx, x); mxy = std::max(mxy, y); }
    if (mxx < 0) return;
    l = mnx - OFF; tp = mny - OFF; r = mxx + 1 - OFF; b = mxy + 1 - OFF;
}
// Draw text with origin (x,y) into an Image (source-over, antialiased)
inline void drawTextOrigin(Image& im, const std::wstring& t, Gdiplus::Font& f, float x, float y, Gdiplus::Color c) {
    Gdiplus::Bitmap bm(im.w, im.h, im.w * 4, PixelFormat32bppARGB, im.px.data());
    Gdiplus::Graphics g(&bm); g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAlias);
    Gdiplus::SolidBrush br(c); auto sfp = typoFormat(); Gdiplus::StringFormat& sf = *sfp;
    g.DrawString(t.c_str(), -1, &f, Gdiplus::PointF(x, y), &sf, &br);
}
// Draw text centred on (cx,cy) (PIL anchor "mm")
inline void drawTextCentered(Image& im, const std::wstring& t, Gdiplus::Font& f, float cx, float cy, Gdiplus::Color c) {
    Gdiplus::Bitmap bm(im.w, im.h, im.w * 4, PixelFormat32bppARGB, im.px.data());
    Gdiplus::Graphics g(&bm); g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAlias);
    Gdiplus::SolidBrush br(c); auto sfp = typoFormat(); Gdiplus::StringFormat& sf = *sfp;
    sf.SetAlignment(Gdiplus::StringAlignmentCenter); sf.SetLineAlignment(Gdiplus::StringAlignmentCenter);
    g.DrawString(t.c_str(), -1, &f, Gdiplus::RectF(cx - 2000, cy - 500, 4000, 1000), &sf, &br);
}
