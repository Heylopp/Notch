// MirrorWindow.cpp -- see MirrorWindow.h. Written for this app, GPL-3.0 like the rest of the build.
#include "MirrorWindow.h"
#include "MirrorGeom.h"
#include "MirrorLook.h"
#include "AnimVal.h"        // now_seconds()
#include "Blister.h"        // blister::Spring (pure maths) + smoothstep

#include <d2d1.h>
#include <d2d1helper.h>
#include <wrl/client.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "Squircle.h"      // the same continuous-corner shape the notch uses

using Microsoft::WRL::ComPtr;
namespace mg = mirrorgeom;

namespace {
const wchar_t* kClass = L"NotchMirrorWindow";

// ---- feel of the pull (all px unless noted) ------------------------------------------------------------------------
constexpr float kFlare       = 12.0f;    // meniscus where the attached phone meets the screen edge
constexpr int   kMargin      = 14;       // transparent side margin of the window while the flares / neck exist
constexpr float kPullMax     = 64.0f;    // rubber band: the phone can be stretched at most this far below the edge
constexpr float kPullDetach  = 110.0f;   // raw finger travel at which the neck pinches off
constexpr float kReachR      = 96.0f;    // detached: this close to the top the edge starts reaching for the phone
constexpr float kLatchGap    = 22.0f;    // ... and this close it grabs it
constexpr float kReleaseGap  = 72.0f;    // let go closer than this (while the edge is reaching) and it is pulled up
constexpr float kPullGain    = 1.55f;    // pulling: the phone first moves ~1.55 px per px of mouse travel, then eases off (resistance builds)
constexpr float kPullResp    = 0.115f;   // pulling: how loosely the phone follows that target (s). Bigger = softer / less "yanked"
constexpr float kReachFull   = 0.55f;    // detached: the edge's drop has fully reached the phone once this fraction of kReachR is covered

inline float lerpf(float a, float b, float t) { return a + (b - a) * t; }

// Receives the squircle outline (same adapter the Renderer uses).
struct D2DSink {
    ID2D1GeometrySink* sink; bool open = false;
    void begin(float x, float y) { sink->BeginFigure(D2D1::Point2F(x, y), D2D1_FIGURE_BEGIN_FILLED); open = true; }
    void line(float x, float y) { sink->AddLine(D2D1::Point2F(x, y)); }
    void bezier(float x1, float y1, float x2, float y2, float x3, float y3) {
        sink->AddBezier(D2D1::BezierSegment(D2D1::Point2F(x1, y1), D2D1::Point2F(x2, y2), D2D1::Point2F(x3, y3)));
    }
    void arc(float x, float y, float r) {
        sink->AddArc(D2D1::ArcSegment(D2D1::Point2F(x, y), D2D1::SizeF(r, r), 0.0f,
                                       D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
    }
    void close() { sink->EndFigure(D2D1_FIGURE_END_CLOSED); }
};
}

struct MirrorWindow::Impl {
    Events ev;
    HWND hwnd = nullptr;
    HINSTANCE hi = nullptr;

    // ---- state (UI thread only) ----
    RECT rect{ 0, 0, 0, 0 };            // the phone's body (outer rect incl. bezel), screen px
    double scale = 1.0;
    int picW = 0, picH = 0;
    bool visible = false;
    bool attachedS = false;             // held by the top edge
    bool pulling = false;               // attached, finger down on the picture (slides sideways / stretches the neck)
    bool dragging = false;              // detached, being moved
    bool resizing = false, wasDown = false;
    int edge = mg::E_NONE;
    bool hover = false;
    POINT grab{ 0, 0 };                 // detached drag / resize: cursor offsets
    POINT pressPt{ 0, 0 };              // pulling: where the finger went down
    RECT pressRect{ 0, 0, 0, 0 };       // pulling: the phone's rect at that moment
    RECT startRect{ 0, 0, 0, 0 };       // resizing
    float cornerFrac = 0.10f, notchW = 0.0f, notchH = 0.0f;
    bool dirty = true;

    // screen edge it hangs from (the monitor under it / the cursor)
    int monTop = 0, monL = 0, monR = 0;

    // droplet physics
    blister::Spring gap;                // attached: distance between the screen edge and the phone's top (px)
    float gapTarget = 0.0f;
    blister::Spring catchX, catchY;     // after the pinch: how far the phone still lags behind the cursor (decays with a spring)
    blister::Spring stub;               // the bulb the edge keeps when the phone tears away; springs back into the edge
    bool stubActive = false;
    int stubX = 0;                      // screen x it hangs at
    bool reaching = false;              // detached, close to the top: the edge is reaching for it
    bool neckOn = false;
    float neckNW = 0.0f, neckQ = 1.0f;       // neck waist half-width (px) and how far the edge's drop has reached the phone (0..1)
    blister::Spring neckSm; bool neckSmInit = false;   // smooths the waist width so no mode change can make it jump
    bool wasAnimating = false;                // so the frame AFTER the last moving one is still drawn (the settled state)
    blister::Spring rev; bool revealing = false; int revFromW = 0, revFromH = 0;   // the phone opening out of the notch
    double lastT = 0.0, bouncyUntil = 0.0, topAssertAt = 0.0;

    // picture (shared with the decoder, never modified)
    std::shared_ptr<const std::vector<uint8_t>> pic;
    uint64_t picSeq = 0, uploadedSeq = 0;
    bool picNew = false;

    // drawing
    ComPtr<ID2D1Factory> factory;
    ComPtr<ID2D1DCRenderTarget> rt;
    ComPtr<ID2D1SolidColorBrush> brush;
    ComPtr<ID2D1Bitmap> bmp;
    int bmpW = 0, bmpH = 0;
    HDC memDC = nullptr;
    HBITMAP dib = nullptr, oldBmp = nullptr;
    int dibW = 0, dibH = 0;

    // ------------------------------------------------------------ helpers
    int width() const { return rect.right - rect.left; }
    int height() const { return rect.bottom - rect.top; }

    RECT workAreaAt(POINT p) const {
        MONITORINFO mi{}; mi.cbSize = sizeof(mi);
        HMONITOR m = MonitorFromPoint(p, MONITOR_DEFAULTTONEAREST);
        if (GetMonitorInfoW(m, &mi)) return mi.rcWork;
        return RECT{ 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN) };
    }
    POINT center() const { return POINT{ (rect.left + rect.right) / 2, (rect.top + rect.bottom) / 2 }; }

    // The screen whose top edge the phone hangs from.
    void useMonitorAt(POINT p) {
        MONITORINFO mi{}; mi.cbSize = sizeof(mi);
        if (GetMonitorInfoW(MonitorFromPoint(p, MONITOR_DEFAULTTONEAREST), &mi)) {
            monTop = mi.rcMonitor.top; monL = mi.rcMonitor.left; monR = mi.rcMonitor.right;
        } else { monTop = 0; monL = 0; monR = GetSystemMetrics(SM_CXSCREEN); }
    }
    int clampAttachedX(int l, int w) const { return std::clamp(l, (int)monL, std::max((int)monL, (int)monR - w)); }

    ComPtr<ID2D1PathGeometry> makeSquircle(float l, float t, float r, float b, float radius) {
        ComPtr<ID2D1PathGeometry> geo;
        if (!factory || FAILED(factory->CreatePathGeometry(geo.GetAddressOf()))) return nullptr;
        ComPtr<ID2D1GeometrySink> sink;
        if (FAILED(geo->Open(sink.GetAddressOf()))) return nullptr;
        D2DSink ds{ sink.Get() };
        squircle::trace(ds, l, t, r, b, radius, SQUIRCLE_SMOOTHING);
        sink->Close();
        return geo;
    }

    void clampToScreen() {      // detached only
        const int vx = GetSystemMetrics(SM_XVIRTUALSCREEN), vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
        const int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN), vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
        const int w = width(), h = height();
        int l = std::clamp((int)rect.left, vx - w + 120, vx + vw - 120);
        int t = std::clamp((int)rect.top, vy, vy + vh - 60);
        rect = { l, t, l + w, t + h };
    }

    void setZ(HWND after) {
        if (hwnd) SetWindowPos(hwnd, after, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }

    // Bring a detached phone in front of every ordinary window. HWND_TOP alone is not enough for a window that never takes
    // focus (WS_EX_NOACTIVATE): Windows quietly keeps another app's window above it. Going topmost and straight back to
    // normal always lands it at the top of the normal windows, without stealing focus.
    void raise() {
        if (!hwnd) return;
        SetWindowPos(hwnd, HWND_TOPMOST,   0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        SetWindowPos(hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }

    // Is the phone what the cursor is actually over (not another app's window lying on top of it)? The notch's own windows
    // never count as being in the way.
    bool pointIsOurs(POINT c) const {
        HWND w = WindowFromPoint(c);
        if (!w || w == hwnd) return true;
        DWORD pid = 0; GetWindowThreadProcessId(w, &pid);
        return pid == GetCurrentProcessId();
    }

    // ------------------------------------------------------------ attach / detach
    // Snap to the top edge. `stillDown`: the button is still held, so the phone carries on sliding sideways.
    void attach(bool stillDown, POINT c, double now) {
        attachedS = true; dragging = false; reaching = false; stubActive = false;
        gap.x = (float)std::max(0, (int)(rect.top - monTop)); gap.v = 0.0f;
        const int w = width(), h = height();
        const int l = clampAttachedX(rect.left, w);
        rect = { l, monTop + (int)std::lround(gap.x), l + w, monTop + (int)std::lround(gap.x) + h };
        bouncyUntil = now + 0.5;                                    // the snap gets its overshoot even while the finger is down
        gapTarget = 0.0f;
        pulling = false;
        if (stillDown) {
            pulling = true; pressPt = c; pressRect = rect; pressRect.top = monTop;
        }
        setZ(HWND_TOPMOST);
        topAssertAt = now + 0.25;
        dirty = true;
        if (ev.onAttached) ev.onAttached(true);
    }

    // The neck pinched off: the phone carries on to the cursor on a spring, the edge keeps a bulb that springs back.
    void detach(POINT c, double now) {
        stubX = (rect.left + rect.right) / 2;
        stub.x = std::max(10.0f, gap.x * 0.6f); stub.v = 0.0f; stubActive = true;
        attachedS = false; pulling = false; dragging = true; neckOn = false;
        grab = { pressPt.x - pressRect.left, pressPt.y - pressRect.top };            // where on the phone the finger is
        const int idealL = c.x - grab.x, idealT = c.y - grab.y;
        catchX.x = (float)(rect.left - idealL); catchX.v = 0.0f;                     // lagging behind -> the spring pulls it in
        catchY.x = (float)(rect.top - idealT);  catchY.v = 0.0f;
        raise();                                                       // free now: an ordinary window, in front of the others
        dirty = true;
        (void)now;
        if (ev.onAttached) ev.onAttached(false);
    }

    // ------------------------------------------------------------ drawing
    bool ensureDevice() {
        if (rt) return true;
        if (!factory && FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory.GetAddressOf()))) return false;
        D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
            0, 0, D2D1_RENDER_TARGET_USAGE_NONE, D2D1_FEATURE_LEVEL_DEFAULT);
        if (FAILED(factory->CreateDCRenderTarget(&props, rt.GetAddressOf()))) return false;
        rt->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0, 1), brush.GetAddressOf());
        bmp.Reset(); bmpW = bmpH = 0; uploadedSeq = 0;
        return true;
    }
    bool ensureDib(int w, int h) {          // only ever grows: the window changes size every frame while it is being pulled
        if (dib && dibW >= w && dibH >= h) return true;
        w = std::max(w, dibW); h = std::max(h, dibH);
        if (!memDC) { HDC s = GetDC(nullptr); memDC = CreateCompatibleDC(s); ReleaseDC(nullptr, s); }
        if (dib) { SelectObject(memDC, oldBmp); DeleteObject(dib); dib = nullptr; }
        BITMAPINFO bi{}; bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = w; bi.bmiHeader.biHeight = -h; bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        dib = CreateDIBSection(memDC, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!dib) return false;
        oldBmp = (HBITMAP)SelectObject(memDC, dib);
        dibW = w; dibH = h;
        return true;
    }

    ComPtr<ID2D1PathGeometry> openPath(ComPtr<ID2D1GeometrySink>& sink) {
        ComPtr<ID2D1PathGeometry> g;
        if (!factory || FAILED(factory->CreatePathGeometry(g.GetAddressOf()))) return nullptr;
        if (FAILED(g->Open(sink.GetAddressOf()))) return nullptr;
        return g;
    }
    static void bez(ID2D1GeometrySink* s, float x1, float y1, float x2, float y2, float x3, float y3) {
        s->AddBezier(D2D1::BezierSegment(D2D1::Point2F(x1, y1), D2D1::Point2F(x2, y2), D2D1::Point2F(x3, y3)));
    }

    // The liquid bridge between the screen edge (y = ty) and the phone's top (y = bt): meniscus flares at the edge,
    // a waist of half-width nW, and a bell that spreads out to the phone's flat top (half-width w1).
    // q (0..1) is how far the two have reached each other. It is TWO-SIDED, the reverse of the pinch: a drop swells out of
    // the edge AND a lip rises off the phone's top, they pull toward each other, touch somewhere in between, and flow
    // together into the full bridge. Nothing is faded, the shapes themselves grow. At q = 1 the edge's drop has become
    // the whole bridge and the lip has been absorbed (so the attached neck is exactly the plain bridge).
    // sinkMax: how deep the bridge sinks into the phone so the phone's round top corners are covered (3 + corner depth).
    void fillNeck(float cx, float ty, float bt, float nW, float w1, float q, float sinkMax) {
        const float Lfull = bt - ty;
        if (Lfull < 0.6f || q < 0.002f) return;
        const float k = 0.5523f;
        const float e = blister::smoothstep(q);
        const float sink = sinkMax * e;                                // sinks into the body only once joined
        const float w1v = lerpf(std::min(nW, w1), w1, e * e);          // width of the bell's mouth
        nW = std::min(nW, w1v);

        // --- the edge's drop: it travels only part of the way while the phone's lip comes up to meet it
        const float ttop = Lfull * e * (0.5f + 0.5f * e);              // how far down the drop's tip has come
        const float LA = ttop / std::max(e, 0.001f);                   // (the shape below grows its tip by LA * e)
        const float bottom = ty + LA * e + sink;                       // lowest point of the drop
        float capH = std::min((1.0f - e) * w1v * 0.9f, 0.5f * (bottom - ty));   // rounded tip while not joined
        float bv = bottom - sink - capH;                               // where the bell meets the (virtual) top
        if (bv - ty < 0.6f) { bv = ty + 0.6f; capH = std::max(0.0f, bottom - sink - bv); }
        const float L = bv - ty;
        const float fl = kFlare * blister::smoothstep(L / (kFlare * 1.5f));
        const float fv = std::min(fl, L * 0.5f);
        const float yb = std::max(ty + fv, bv - L * 0.5f);
        {
            ComPtr<ID2D1GeometrySink> s; auto g = openPath(s); if (!g) return;
            s->BeginFigure(D2D1::Point2F(cx - nW - fl, ty), D2D1_FIGURE_BEGIN_FILLED);
            bez(s.Get(), cx - nW - fl + fl * k, ty,   cx - nW, ty + fv * (1 - k),   cx - nW, ty + fv);        // left meniscus
            s->AddLine(D2D1::Point2F(cx - nW, yb));
            bez(s.Get(), cx - nW, yb + k * (bv - yb),   cx - w1v + k * (w1v - nW), bv,   cx - w1v, bv);       // left bell
            s->AddLine(D2D1::Point2F(cx - w1v, bv + sink));
            bez(s.Get(), cx - w1v, bv + sink + capH * k,   cx - w1v * k, bottom,   cx, bottom);                // rounded tip, left half
            bez(s.Get(), cx + w1v * k, bottom,   cx + w1v, bv + sink + capH * k,   cx + w1v, bv + sink);      // ... right half
            s->AddLine(D2D1::Point2F(cx + w1v, bv));
            bez(s.Get(), cx + w1v - k * (w1v - nW), bv,   cx + nW, yb + k * (bv - yb),   cx + nW, yb);        // right bell
            s->AddLine(D2D1::Point2F(cx + nW, ty + fv));
            bez(s.Get(), cx + nW, ty + fv * (1 - k),   cx + nW + fl - fl * k, ty,   cx + nW + fl, ty);        // right meniscus
            s->EndFigure(D2D1_FIGURE_END_CLOSED);
            s->Close();
            brush->SetColor(D2D1::ColorF(0, 0, 0, 1));
            rt->FillGeometry(g.Get(), brush.Get());
        }

        // --- the phone's lip: rises off the phone's top toward the drop, flattens and is absorbed as they join
        const float g01 = blister::smoothstep(e / 0.7f);               // 0 = just starting .. 1 = joined with the drop
        const float tipY = ty + ttop;                                  // where the drop's tip is
        const float lipTop = tipY + (Lfull - ttop) * (1.0f - g01) - g01 * (tipY - (bv + 0.5f));
        const float lipH = bt - lipTop;
        if (lipH < 0.5f) return;
        const float capB = std::min((1.0f - g01) * w1v * 0.9f, 0.5f * lipH);
        const float yc = lipTop + capB, yEnd = bt + sinkMax;
        ComPtr<ID2D1GeometrySink> s2; auto g2 = openPath(s2); if (!g2) return;
        s2->BeginFigure(D2D1::Point2F(cx - w1v, yEnd), D2D1_FIGURE_BEGIN_FILLED);
        s2->AddLine(D2D1::Point2F(cx - w1v, yc));
        bez(s2.Get(), cx - w1v, yc - capB * k,   cx - w1v * k, lipTop,   cx, lipTop);                         // lip tip, left half
        bez(s2.Get(), cx + w1v * k, lipTop,   cx + w1v, yc - capB * k,   cx + w1v, yc);                       // ... right half
        s2->AddLine(D2D1::Point2F(cx + w1v, yEnd));
        s2->EndFigure(D2D1_FIGURE_END_CLOSED);
        s2->Close();
        brush->SetColor(D2D1::ColorF(0, 0, 0, 1));
        rt->FillGeometry(g2.Get(), brush.Get());
    }

    // The little concave corner where an attached phone meets the screen edge (size 0 = none).
    void fillCornerFlares(float l, float r, float y0, float sz) {
        if (sz < 0.5f) return;
        const float k = 0.5523f;
        brush->SetColor(D2D1::ColorF(0, 0, 0, 1));
        {   ComPtr<ID2D1GeometrySink> s; auto g = openPath(s); if (!g) return;
            s->BeginFigure(D2D1::Point2F(l - sz, y0), D2D1_FIGURE_BEGIN_FILLED);
            bez(s.Get(), l - sz + k * sz, y0,   l, y0 + sz - k * sz,   l, y0 + sz);
            s->AddLine(D2D1::Point2F(l, y0));
            s->EndFigure(D2D1_FIGURE_END_CLOSED); s->Close();
            rt->FillGeometry(g.Get(), brush.Get()); }
        {   ComPtr<ID2D1GeometrySink> s; auto g = openPath(s); if (!g) return;
            s->BeginFigure(D2D1::Point2F(r + sz, y0), D2D1_FIGURE_BEGIN_FILLED);
            bez(s.Get(), r + sz - k * sz, y0,   r, y0 + sz - k * sz,   r, y0 + sz);
            s->AddLine(D2D1::Point2F(r, y0));
            s->EndFigure(D2D1_FIGURE_END_CLOSED); s->Close();
            rt->FillGeometry(g.Get(), brush.Get()); }
    }

    // The bulb the edge keeps when the phone tears away (height h), hanging at x = cx.
    void fillStub(float cx, float ty, float h) {
        if (h < 0.4f) return;
        const float hw = 15.0f, fl = 9.0f;
        ComPtr<ID2D1GeometrySink> s; auto g = openPath(s); if (!g) return;
        s->BeginFigure(D2D1::Point2F(cx - hw - fl, ty), D2D1_FIGURE_BEGIN_FILLED);
        bez(s.Get(), cx - hw, ty,   cx - hw * 0.75f, ty + h,   cx, ty + h);
        bez(s.Get(), cx + hw * 0.75f, ty + h,   cx + hw, ty,   cx + hw + fl, ty);
        s->EndFigure(D2D1_FIGURE_END_CLOSED); s->Close();
        brush->SetColor(D2D1::ColorF(0, 0, 0, 1));
        rt->FillGeometry(g.Get(), brush.Get());
    }

    void render() {
        const int PW = width(), PH = height();
        if (!visible || PW < 8 || PH < 8 || !hwnd) return;

        // ---- the window: the phone alone, or (while the edge is involved) the phone + the strip up to the screen edge
        const bool ext = attachedS || neckOn || (stubActive && stub.x > 0.4f);
        const int M = ext ? kMargin : 0;
        int wl = rect.left - M, wr = rect.right + M;
        const int wt = ext ? std::min(monTop, (int)rect.top) : rect.top, wb = rect.bottom;
        if (stubActive) { wl = std::min(wl, stubX - 40); wr = std::max(wr, stubX + 40); }
        const int W = wr - wl, H = wb - wt;
        if (W < 8 || H < 8 || !ensureDevice() || !ensureDib(W, H)) return;
        const float bx = (float)(rect.left - wl), by = (float)(rect.top - wt);
        const float ty = (float)(monTop - wt);                        // the screen edge, window coordinates

        RECT rc{ 0, 0, W, H };
        rt->BindDC(memDC, &rc);
        rt->BeginDraw();
        rt->SetTransform(D2D1::Matrix3x2F::Identity());
        rt->Clear(D2D1::ColorF(0, 0, 0, 0));

        const bool havePic = picW > 0 && picH > 0 && pic && pic->size() >= (size_t)picW * picH * 4;
        const mg::Fit f = havePic ? mg::fitIn(PW, PH, picW, picH, cornerFrac) : mg::Fit{};
        const float outerR = havePic ? f.outerR : std::min(PW, PH) * 0.12f;
        const float cx = bx + PW / 2.0f;

        // opening out of the notch: the visible part grows from the notch's size to the whole phone (a clip, never a fade)
        const bool opening = revealing && rev.x < 0.999f;
        const float re = opening ? std::clamp(rev.x, 0.0f, 1.0f) : 1.0f;
        const float cw = opening ? lerpf((float)std::min(revFromW, PW), (float)PW, re) : (float)PW;
        const float chh = opening ? lerpf((float)std::min(revFromH, PH), (float)PH, re) : (float)PH;
        const float clipL = bx + (PW - cw) / 2.0f;

        // edge-side shapes (window coordinates)
        if (ext) {
            const float gapPx = by - ty;                                  // phone top below the screen edge
            if (stubActive) fillStub((float)(stubX - wl), ty, std::max(0.0f, stub.x));
            if (neckOn) {
                const float flatW = std::max(0.0f, PW / 2.0f - outerR);
                const float w1c = std::max(neckNW, flatW);
                const float dxc = std::max(0.0f, w1c - flatW);
                const float depthC = outerR - std::sqrt(std::max(0.0f, outerR * outerR - dxc * dxc));   // how far below its top the phone's corner is under the bell
                fillNeck(cx, ty, by, neckNW, w1c, neckQ, 3.0f + depthC);
            }
            if (attachedS) {
                // The flares belong to the edge and the neck hanging from it: welded to the neck's wall while there is one,
                // at the phone's own corners only while it is flush. (They used to sit at the phone's top and float free.)
                const float fz = kFlare * (1.0f - blister::smoothstep(gapPx / 16.0f));
                if (neckOn) fillCornerFlares(cx - neckNW, cx + neckNW, ty, fz);
                else        fillCornerFlares(clipL, clipL + cw, by, fz);
            }
        }

        ComPtr<ID2D1Layer> revealLayer; ComPtr<ID2D1PathGeometry> revealGeo; bool layered = false;
        if (opening) {
            const float extra = outerR * 1.7f + 2.0f;                     // top corners hide above the screen edge
            const float rr = std::min(outerR, std::min(cw, chh) * 0.5f);
            revealGeo = makeSquircle(clipL, by - extra, clipL + cw, by + chh, rr);
            if (revealGeo && SUCCEEDED(rt->CreateLayer(nullptr, revealLayer.GetAddressOf()))) {
                D2D1_LAYER_PARAMETERS lp = D2D1::LayerParameters(D2D1::InfiniteRect(), revealGeo.Get());
                rt->PushLayer(&lp, revealLayer.Get());
                layered = true;
            }
        }

        // ---- the phone
        rt->SetTransform(D2D1::Matrix3x2F::Translation(bx, by));
        // attached: top corners are square (flush with the screen), so the rounded rect is drawn taller and clipped
        float cut = 0.0f;
        if (attachedS && !neckOn) {          // with a neck the corners stay round: the neck sinks into them and squares them itself
            const float gapPx = by - ty;
            cut = (1.0f - blister::smoothstep(gapPx / 14.0f)) * (outerR * 1.7f + 2.0f);
        }
        rt->PushAxisAlignedClip(D2D1::RectF(0, 0, (float)PW, (float)PH), D2D1_ANTIALIAS_MODE_ALIASED);
        brush->SetColor(D2D1::ColorF(0, 0, 0, 1));
        if (auto g = makeSquircle(0, -cut, (float)PW, (float)PH, outerR)) rt->FillGeometry(g.Get(), brush.Get());
        rt->PopAxisAlignedClip();

        if (havePic) {
            if (!bmp || bmpW != picW || bmpH != picH) {
                D2D1_BITMAP_PROPERTIES bp = D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
                bmp.Reset();
                if (SUCCEEDED(rt->CreateBitmap(D2D1::SizeU(picW, picH), pic->data(), (UINT32)picW * 4, &bp, bmp.GetAddressOf()))) {
                    bmpW = picW; bmpH = picH; uploadedSeq = picSeq;
                }
            } else if (uploadedSeq != picSeq) {
                D2D1_RECT_U all = D2D1::RectU(0, 0, picW, picH);
                if (SUCCEEDED(bmp->CopyFromMemory(&all, pic->data(), (UINT32)picW * 4))) uploadedSeq = picSeq;
            }
            if (bmp) {
                const float vx = (PW - f.vw) / 2.0f, vy = (PH - f.vh) / 2.0f;
                ComPtr<ID2D1BitmapBrush> bb;
                if (SUCCEEDED(rt->CreateBitmapBrush(bmp.Get(), bb.GetAddressOf()))) {
                    bb->SetTransform(D2D1::Matrix3x2F::Scale(f.k, f.k) * D2D1::Matrix3x2F::Translation(vx, vy));
                    bb->SetInterpolationMode(D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                    if (auto g = makeSquircle(vx, vy, vx + f.vw, vy + f.vh, f.videoR)) rt->FillGeometry(g.Get(), bb.Get());
                }
                // the static notch of phones that have one (portrait only: sideways we cannot tell which side it is on)
                if (notchW > 0.0f && notchH > 0.0f && picH > picW) {
                    if (auto g = mirrorlook::notchPath(factory.Get(), vx + f.vw / 2.0f, vy, notchW * f.vw, notchH * f.vw)) {
                        brush->SetColor(D2D1::ColorF(0, 0, 0, 1));
                        rt->FillGeometry(g.Get(), brush.Get());
                    }
                }
            }
        }
        rt->SetTransform(D2D1::Matrix3x2F::Identity());
        if (layered) rt->PopLayer();

        HRESULT hr = rt->EndDraw();
        if (hr == D2DERR_RECREATE_TARGET) { rt.Reset(); brush.Reset(); bmp.Reset(); dirty = true; return; }

        POINT dst{ wl, wt }, src{ 0, 0 };
        SIZE sz{ W, H };
        BLENDFUNCTION bf{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
        UpdateLayeredWindow(hwnd, nullptr, &dst, &sz, memDC, &src, 0, &bf, ULW_ALPHA);
        dirty = false;
    }

    // ------------------------------------------------------------ polling + physics
    void tick() {
        if (!visible || !hwnd) { wasDown = false; return; }
        const double now = now_seconds();
        const float dt = lastT > 0.0 ? (float)std::clamp(now - lastT, 0.0, 0.05) : 0.016f;
        lastT = now;
        const bool down = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
        POINT c; GetCursorPos(&c);

        if (!dragging && !resizing && !pulling) hover = PtInRect(&rect, c) != FALSE && (attachedS || pointIsOurs(c));

        // ---- a fresh press
        if (down && !wasDown && !dragging && !resizing && !pulling && hover) {
            if (!attachedS) raise();                                      // grabbing a detached phone (anywhere on it) brings it to the front
            const int e = mg::edgeAt(rect, c, /*allowTop=*/!attachedS);
            if (e != mg::E_NONE) {
                resizing = true; edge = e; startRect = rect;
                grab = { mg::hasL(e) ? c.x - rect.left : mg::hasR(e) ? c.x - rect.right : 0,
                         mg::hasT(e) ? c.y - rect.top  : mg::hasB(e) ? c.y - rect.bottom : 0 };
            } else if (attachedS) {
                pulling = true; pressPt = c; pressRect = rect; gapTarget = 0.0f;
            } else {
                dragging = true; grab = { c.x - rect.left, c.y - rect.top };
                catchX = blister::Spring(); catchY = blister::Spring();
                reaching = false;
            }
        }

        neckOn = false;

        // ---- attached, finger on the picture: slide sideways freely, pull down = stretch the neck, far enough = pinch
        if (pulling) {
            if (!down) { pulling = false; bouncyUntil = now + 0.6; gapTarget = 0.0f; }
            else {
                const int w = width(), h = height();
                const int l = clampAttachedX(pressRect.left + (c.x - pressPt.x), w);
                rect.left = l; rect.right = l + w; rect.bottom = rect.top + h;
                const float dy = (float)std::max(0, (int)(c.y - pressPt.y));
                // Rubber band with a strong start: the phone leaves the edge quickly (kPullGain px per px), then every
                // further px of mouse travel moves it less and less, like a growing resistance.
                gapTarget = kPullMax * (1.0f - std::exp(-dy * kPullGain / kPullMax));
                if (dy >= kPullDetach) detach(c, now);
            }
        }

        if (attachedS) {
            // The gap follows the finger tightly while pulling, and rings like a spring when it is let go / snaps on.
            const bool bouncy = !pulling || now < bouncyUntil;
            gap.step(gapTarget, dt, bouncy ? 0.30f : kPullResp, bouncy ? 0.50f : 1.0f);
            if (gap.x < 0.0f) { gap.x = 0.0f; if (gap.v < 0.0f) gap.v = 0.0f; }   // it hits the edge
            if (!pulling && gap.x < 0.3f && std::fabs(gap.v) < 4.0f) { gap.x = 0.0f; gap.v = 0.0f; }
            const int h = height();
            rect.top = monTop + (int)std::lround(gap.x); rect.bottom = rect.top + h;
            if (gap.x > 0.6f) {                                                    // the neck thins as the stretch grows
                const float g01 = std::min(gap.x / kPullMax, 0.995f);
                const float dyEq = -kPullMax * std::log(1.0f - g01) / kPullGain;   // the finger travel that makes this gap
                const float s = std::clamp(dyEq / kPullDetach, 0.0f, 1.0f);
                const float halfW = width() / 2.0f, waist = halfW * 0.92f;
                float nW = 3.0f + (waist - 3.0f) * std::pow(1.0f - s, 1.6f);
                nW = lerpf(halfW, nW, blister::smoothstep(gap.x / 20.0f));         // right at the edge it is as wide as the phone
                neckOn = true; neckNW = nW; neckQ = 1.0f;
            }
            if (now >= topAssertAt) { setZ(HWND_TOPMOST); topAssertAt = now + 0.25; }   // stay above the notch's own window
        }

        // ---- detached, being moved
        if (dragging) {
            const int dw = width(), dh = height();                                  // size never changes while moving
            catchX.step(0.0f, dt, 0.22f, 0.52f);                                    // the spring that carries it to the cursor after a pinch
            catchY.step(0.0f, dt, 0.22f, 0.52f);
            if (!down) {
                dragging = false;
                const float gI = (float)((c.y - grab.y) - monTop);
                if (reaching && gI <= kReleaseGap) attach(false, c, now);          // let go while the edge is reaching: pulled up
                reaching = false;
            } else {
                useMonitorAt(c);
                const int idealL = c.x - grab.x, idealT = c.y - grab.y;
                const float gI = (float)(idealT - monTop);                         // gap if it followed the cursor exactly
                reaching = gI < kReachR;
                int newL = idealL + (int)std::lround(catchX.x), newT;
                if (reaching) {
                    const float u = std::max(gI, 0.0f) / kReachR;
                    const float shown = kReachR * std::pow(u, 1.55f);              // drawn nearer to the edge than the cursor is: it is being pulled up
                    newT = monTop + (int)std::lround(shown);
                    const float b = blister::smoothstep(1.0f - gI / kReachR);
                    const float halfW = dw / 2.0f;
                    neckOn = true; neckNW = 3.0f + (halfW * 0.92f - 3.0f) * std::pow(b, 1.6f);
                    neckQ = std::clamp(b / kReachFull, 0.0f, 1.0f);                // the edge's drop grows out and reaches for the phone (no fading)
                } else {
                    newT = idealT + (int)std::lround(catchY.x);
                }
                rect = { newL, newT, newL + dw, newT + dh };
                if (gI <= kLatchGap) { attach(true, c, now); }
                else clampToScreen();
            }
        } else if (resizing) {
            if (!down) {
                resizing = false; edge = mg::E_NONE; dirty = true;
                if (ev.onScale) ev.onScale(scale);
            } else {
                // The side opposite the grabbed one stays put. For an edge, the other axis follows from the aspect
                // ratio (left/right edges keep the top fixed; top/bottom edges keep the left fixed), like a normal window.
                const bool L = mg::hasL(edge), R = mg::hasR(edge), T = mg::hasT(edge), B = mg::hasB(edge);
                const LONG ax = L ? startRect.right : startRect.left;          // fixed x
                const LONG ay = T ? startRect.bottom : startRect.top;          // fixed y
                const RECT wa = workAreaAt(POINT{ ax, ay });
                const double maxW = (wa.right - wa.left) * 0.98, maxH = (wa.bottom - wa.top) * 0.98;
                const double cx = (double)c.x - grab.x, cy = (double)c.y - grab.y;      // where the grabbed edge wants to be
                const double ow = (L || R) ? std::abs(cx - ax) : 0.0, oh = (T || B) ? std::abs(cy - ay) : 0.0;
                double s2 = mg::scaleForOuter(ow, oh, picW, picH, mg::axisOf(edge));
                s2 = mg::clampScale(s2, picW, picH, maxW, maxH);
                const SIZE o = mg::outer(s2, picW, picH);
                LONG l = L ? ax - o.cx : ax;
                const LONG t = T ? ay - o.cy : ay;
                if (attachedS) l = clampAttachedX((int)l, o.cx);
                rect = { l, t, l + o.cx, t + o.cy };
                scale = s2; dirty = true;
            }
        }

        // ---- the edge's bulb springs back after the pinch
        if (stubActive) {
            stub.step(0.0f, dt, 0.26f, 0.45f);
            if (stub.x < 0.3f && std::fabs(stub.v) < 6.0f) { stubActive = false; stub.x = stub.v = 0.0f; }
        }

        // the neck's width never jumps, whichever mode produced it (detached reach -> attached neck on latching)
        if (neckOn) {
            if (!neckSmInit) { neckSm.x = neckNW; neckSm.v = 0.0f; neckSmInit = true; }
            else { neckSm.step(neckNW, dt, 0.08f, 1.0f); neckNW = std::max(0.0f, neckSm.x); }
        } else neckSmInit = false;

        if (revealing) {                                                   // the phone opens out of the notch
            rev.step(1.0f, dt, 0.36f, 1.0f);
            if (rev.x > 0.998f) { revealing = false; rev.x = 1.0f; rev.v = 0.0f; }
            dirty = true;
        }

        const bool animating = pulling || dragging || resizing || stubActive || neckOn || revealing ||
                               (attachedS && (gap.x > 0.0f || std::fabs(gap.v) > 0.0f));
        // The tick that finishes a motion (the spring snapped to exactly 0, the neck went away...) still has to be drawn,
        // or the window keeps the previous frame: the phone hung a few px below the edge.
        if (animating || wasAnimating) dirty = true;
        wasAnimating = animating;
        wasDown = down;
        if (dirty || picNew) { picNew = false; render(); }
    }

    // ------------------------------------------------------------ window
    static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l) {
        Impl* self = reinterpret_cast<Impl*>(GetWindowLongPtrW(h, GWLP_USERDATA));
        if (m == WM_NCCREATE) {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(l);
            SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR)cs->lpCreateParams);
            return DefWindowProcW(h, m, w, l);
        }
        if (!self) return DefWindowProcW(h, m, w, l);
        switch (m) {
            case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
            case WM_ERASEBKGND: return 1;
            case WM_SETCURSOR: {
                const wchar_t* id = IDC_SIZEALL;                                   // the picture: drag to move / pull
                if (self->dragging || self->pulling) id = IDC_SIZEALL;
                else if (self->resizing) id = mg::cursorFor(self->edge);
                else { POINT c; GetCursorPos(&c); id = mg::cursorFor(mg::edgeAt(self->rect, c, !self->attachedS)); }
                SetCursor(LoadCursorW(nullptr, id));
                return TRUE;
            }
            case WM_LBUTTONDBLCLK: {
                POINT c; GetCursorPos(&c);
                if (!self->attachedS && mg::edgeAt(self->rect, c, true) == mg::E_NONE) {   // double-click on a detached picture: up to the top
                    self->dragging = false; self->reaching = false;
                    self->useMonitorAt(self->center());
                    self->attach(false, c, now_seconds());
                }
                return 0;
            }
            case WM_RBUTTONUP:
                if (self->ev.onClose) self->ev.onClose();
                return 0;
        }
        return DefWindowProcW(h, m, w, l);
    }
};

// ---------------------------------------------------------------------- facade
MirrorWindow::MirrorWindow() : p_(new Impl) {}
MirrorWindow::~MirrorWindow() { destroy(); }

bool MirrorWindow::create(HINSTANCE hi, Events ev) {
    if (p_->hwnd) return true;
    p_->ev = std::move(ev); p_->hi = hi;
    WNDCLASSEXW wc{}; wc.cbSize = sizeof(wc); wc.style = CS_DBLCLKS; wc.lpfnWndProc = Impl::proc; wc.hInstance = hi;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW); wc.lpszClassName = kClass;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    // Not topmost by default: only the ATTACHED phone is always on top (attach() sets that); a detached one is a normal window.
    p_->hwnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, kClass, L"Notch Video",
                               WS_POPUP, 0, 0, 16, 16, nullptr, nullptr, hi, p_.get());
    return p_->hwnd != nullptr;
}

void MirrorWindow::destroy() {
    if (!p_) return;
    if (p_->hwnd) { DestroyWindow(p_->hwnd); p_->hwnd = nullptr; }
    p_->bmp.Reset(); p_->rt.Reset(); p_->brush.Reset(); p_->factory.Reset();
    if (p_->dib) { SelectObject(p_->memDC, p_->oldBmp); DeleteObject(p_->dib); p_->dib = nullptr; }
    if (p_->memDC) { DeleteDC(p_->memDC); p_->memDC = nullptr; }
    p_->visible = false;
}

void MirrorWindow::setPicture(std::shared_ptr<const std::vector<uint8_t>> bgra, int w, int h, uint64_t seq) {
    Impl& s = *p_;
    if (!bgra || w <= 0 || h <= 0) return;
    const bool resized = (w != s.picW || h != s.picH);
    s.pic = std::move(bgra);
    s.picSeq = seq; s.picNew = true;
    if (resized) {
        const bool had = s.picW > 0;
        s.picW = w; s.picH = h;
        if (had && s.visible && !s.resizing) {                       // the phone rotated: same scale, new aspect
            const POINT c = s.center();
            const SIZE o = mg::outer(s.scale, w, h);
            const int t = s.attachedS ? (int)s.rect.top : c.y - o.cy / 2;      // attached: it keeps hanging from the edge
            int l = c.x - o.cx / 2;
            if (s.attachedS) l = s.clampAttachedX(l, o.cx);
            s.rect = { l, t, l + o.cx, t + o.cy };
            if (!s.attachedS) s.clampToScreen();
        }
        s.bmp.Reset(); s.bmpW = s.bmpH = 0;
        s.dirty = true;
    }
}

void MirrorWindow::showAttached(const RECT& outer, double scale, int fromW, int fromH) {
    Impl& s = *p_;
    if (!s.hwnd) return;
    s.scale = scale; s.visible = true; s.dirty = true;
    s.rev = blister::Spring(); s.revFromW = std::max(0, fromW); s.revFromH = std::max(0, fromH);
    s.revealing = fromW > 0 && fromH > 0;                              // grows out of the notch's size; 0 = appear whole
    s.wasAnimating = false; s.neckSmInit = false;
    s.dragging = s.pulling = s.resizing = false; s.reaching = false; s.stubActive = false; s.neckOn = false;
    s.hover = false; s.edge = mg::E_NONE;
    s.useMonitorAt(POINT{ (outer.left + outer.right) / 2, outer.top });
    const int w = outer.right - outer.left, h = outer.bottom - outer.top;
    const int l = s.clampAttachedX(outer.left, w);
    s.rect = { l, s.monTop, l + w, s.monTop + h };
    s.attachedS = true; s.gap = blister::Spring(); s.gapTarget = 0.0f;
    ShowWindow(s.hwnd, SW_SHOWNOACTIVATE);
    s.setZ(HWND_TOPMOST);
    s.topAssertAt = now_seconds() + 0.25;
    s.render();
    if (s.ev.onAttached) s.ev.onAttached(true);
}

void MirrorWindow::hide() {
    Impl& s = *p_;
    s.visible = false; s.dragging = s.pulling = s.resizing = false; s.reaching = false; s.stubActive = false; s.neckOn = false;
    s.attachedS = false; s.revealing = false; s.wasAnimating = false;
    if (s.hwnd) ShowWindow(s.hwnd, SW_HIDE);
}
bool MirrorWindow::visible() const { return p_->visible; }
bool MirrorWindow::attached() const { return p_->visible && p_->attachedS; }
bool MirrorWindow::busy() const { return p_->dragging || p_->resizing || p_->pulling; }
double MirrorWindow::scale() const { return p_->scale; }
RECT MirrorWindow::phoneRect() const { return p_->rect; }
void MirrorWindow::setLook(float cornerFrac, float notchW, float notchH) {
    Impl& s = *p_;
    if (s.cornerFrac == cornerFrac && s.notchW == notchW && s.notchH == notchH) return;
    s.cornerFrac = cornerFrac; s.notchW = notchW; s.notchH = notchH; s.dirty = true;
}
void MirrorWindow::tick() { p_->tick(); }
