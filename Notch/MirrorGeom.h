#pragma once
// MirrorGeom.h -- how big the phone-screen view is and how it is laid out, shared by the docked notch (Overlay,
// Renderer) and the floating window (MirrorWindow) so both always agree.
//
// One number describes the size: `scale`, 1.0 = the default size, applied to the picture's long side
// (MIRROR_BASE_PORTRAIT / MIRROR_BASE_LANDSCAPE). The outer size adds the black bezel.
//
// The bezel is proportional to the picture (MIRROR_BEZEL_FRAC of its short side), like the real phone's, so every
// length here is `k * something`, where k = screen pixels per phone pixel. That makes the whole layout linear in k and
// lets us go from a wanted outer size back to a scale in closed form.
#include <algorithm>
#include <cmath>
#include <windows.h>
#include "Constants.h"

namespace mirrorgeom {

enum Edge { E_NONE = 0, E_L, E_R, E_T, E_B, E_TL, E_TR, E_BL, E_BR };
enum class Axis { Both, W, H };

inline double baseLong(int pw, int ph) { return pw >= ph ? (double)MIRROR_BASE_LANDSCAPE : (double)MIRROR_BASE_PORTRAIT; }

// Screen pixels per phone pixel at a scale.
inline double kOf(double scale, int pw, int ph) { return baseLong(pw, ph) * scale / (double)std::max(pw, ph); }

// Total bezel (both sides) in phone pixels.
inline double bezelUnits(int pw, int ph) { return 2.0 * MIRROR_BEZEL_FRAC * (double)std::min(pw, ph); }

// Outer size (picture + bezel) for a scale.
inline SIZE outer(double scale, int pw, int ph) {
    const double k = kOf(scale, pw, ph), d = bezelUnits(pw, ph);
    return { (LONG)std::lround(k * (pw + d)), (LONG)std::lround(k * (ph + d)) };
}

// The scale whose outer size matches a wanted outer size on the given axis (Both = whichever axis asks for more, so
// the corner you drag always "leads"). The aspect ratio always stays that of the picture.
inline double scaleForOuter(double ow, double oh, int pw, int ph, Axis ax = Axis::Both) {
    const double d = bezelUnits(pw, ph);
    const double kw = ow / (pw + d), kh = oh / (ph + d);
    const double k = ax == Axis::W ? kw : ax == Axis::H ? kh : std::max(kw, kh);
    return k * (double)std::max(pw, ph) / baseLong(pw, ph);
}

// Keep a scale inside [MIRROR_SCALE_MIN, the largest that still fits maxOW x maxOH].
inline double clampScale(double s, int pw, int ph, double maxOW, double maxOH) {
    const double d = bezelUnits(pw, ph);
    const double hiK = std::min(maxOW / (pw + d), maxOH / (ph + d));
    const double hi = hiK * (double)std::max(pw, ph) / baseLong(pw, ph);
    return std::min(std::max(s, MIRROR_SCALE_MIN), std::max(hi, MIRROR_SCALE_MIN));
}

// How the picture sits inside an outer rectangle of W x H (works at any size, also while the notch is still opening).
struct Fit {
    float k = 1.0f;        // screen px per phone px
    float pad = 0.0f;      // bezel thickness
    float vw = 0, vh = 0;  // the picture
    float videoR = 0;      // the phone screen's corner radius at this size
    float outerR = 0;      // the rim's corner radius (screen corner + bezel, so the bezel has even thickness)
};
inline Fit fitIn(double W, double H, int pw, int ph, float cornerFrac) {
    Fit f;
    if (pw <= 0 || ph <= 0 || W <= 0 || H <= 0) return f;
    const double d = bezelUnits(pw, ph);
    const double k = std::min(W / (pw + d), H / (ph + d));
    f.k = (float)k;
    f.pad = (float)(k * MIRROR_BEZEL_FRAC * std::min(pw, ph));
    f.vw = (float)(pw * k); f.vh = (float)(ph * k);
    f.videoR = std::min(cornerFrac * (float)(k * std::min(pw, ph)), std::min(f.vw, f.vh) / 2.0f);
    f.outerR = std::min(f.videoR + f.pad, (float)std::min(W, H) / 2.0f);
    return f;
}

// ---- resizing like a normal window ------------------------------------------------------------------------------
// Which edge or corner of `r` the point sits on (E_NONE = the picture itself). allowTop = false for the docked view,
// whose top edge is flush with the screen and cannot be moved.
inline int edgeAt(const RECT& r, POINT c, bool allowTop) {
    if (!PtInRect(&r, c)) return E_NONE;
    const int e = MIRROR_EDGE_HIT, z = MIRROR_CORNER_HIT;
    const int dl = c.x - r.left, dr = r.right - 1 - c.x, dt = c.y - r.top, db = r.bottom - 1 - c.y;
    const bool L = dl < e, R = dr < e, T = allowTop && dt < e, B = db < e;
    const bool nl = dl < z, nr = dr < z, nt = allowTop && dt < z, nb = db < z;
    if ((L || R) && (nt || nb)) return (nt ? (L ? E_TL : E_TR) : (L ? E_BL : E_BR));
    if ((T || B) && (nl || nr)) return (nl ? (T ? E_TL : E_BL) : (T ? E_TR : E_BR));
    if (L) return E_L;
    if (R) return E_R;
    if (T) return E_T;
    if (B) return E_B;
    return E_NONE;
}

inline bool hasL(int e) { return e == E_L || e == E_TL || e == E_BL; }
inline bool hasR(int e) { return e == E_R || e == E_TR || e == E_BR; }
inline bool hasT(int e) { return e == E_T || e == E_TL || e == E_TR; }
inline bool hasB(int e) { return e == E_B || e == E_BL || e == E_BR; }
inline Axis axisOf(int e) { return (e == E_L || e == E_R) ? Axis::W : (e == E_T || e == E_B) ? Axis::H : Axis::Both; }

inline const wchar_t* cursorFor(int e) {
    switch (e) {
        case E_L: case E_R: return IDC_SIZEWE;
        case E_T: case E_B: return IDC_SIZENS;
        case E_TL: case E_BR: return IDC_SIZENWSE;
        case E_TR: case E_BL: return IDC_SIZENESW;
        default: return IDC_SIZEALL;
    }
}

} // namespace mirrorgeom
