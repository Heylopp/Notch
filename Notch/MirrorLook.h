#pragma once
// MirrorLook.h -- what the phone's screen should LOOK like for the phone that is mirroring: how round its screen
// corners are, and whether it has a (static) notch to draw. Shared by the docked notch (Renderer) and the floating
// window (MirrorWindow) so both look the same.
//
// Everything is a FRACTION of the picture's short side (the phone's width when held upright), never fixed pixels, so
// the corners and the notch stay exactly the same shape at every size.
//
//   corner : the screen's corner radius / the screen's width   (Apple's logical-point figures, e.g. iPhone 11: 41.5 / 414)
//   notchW : the notch's width / the screen's width            (0 = no notch to draw: Dynamic Island phones show their
//   notchH : the notch's depth / the screen's width             own island in the stream, home-button phones have none)
//
// These numbers are approximations from Apple's published hardware figures; they are all in the table below if one
// ever needs a nudge.
//
// The model comes from the AirPlay session ("iPhone12,1" = iPhone 11). Until the phone has told us, MIRROR_DEFAULT_MODEL
// (Constants.h) is used.
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <d2d1.h>
#include <wrl/client.h>
#include "Constants.h"

namespace mirrorlook {

struct Profile {
    const char* name = "generic";
    float corner = 0.10f;
    float notchW = 0.0f;
    float notchH = 0.0f;
    bool hasNotch() const { return notchW > 0.0f && notchH > 0.0f; }
};

namespace detail {
struct Row { const char* id; Profile p; };

// id, { name, corner, notchW, notchH }
inline const Row* table(size_t& n) {
    static const Row rows[] = {
        { "iPhone10,3", { "iPhone X",            0.104f, 0.557f, 0.080f } },
        { "iPhone10,6", { "iPhone X",            0.104f, 0.557f, 0.080f } },
        { "iPhone11,2", { "iPhone XS",           0.104f, 0.557f, 0.080f } },
        { "iPhone11,4", { "iPhone XS Max",       0.094f, 0.505f, 0.073f } },
        { "iPhone11,6", { "iPhone XS Max",       0.094f, 0.505f, 0.073f } },
        { "iPhone11,8", { "iPhone XR",           0.100f, 0.550f, 0.075f } },
        { "iPhone12,1", { "iPhone 11",           0.100f, 0.550f, 0.075f } },
        { "iPhone12,3", { "iPhone 11 Pro",       0.104f, 0.557f, 0.080f } },
        { "iPhone12,5", { "iPhone 11 Pro Max",   0.094f, 0.505f, 0.073f } },
        { "iPhone12,8", { "iPhone SE (2nd)",     0.035f, 0.0f,   0.0f   } },
        { "iPhone13,1", { "iPhone 12 mini",      0.117f, 0.550f, 0.085f } },
        { "iPhone13,2", { "iPhone 12",           0.121f, 0.536f, 0.085f } },
        { "iPhone13,3", { "iPhone 12 Pro",       0.121f, 0.536f, 0.085f } },
        { "iPhone13,4", { "iPhone 12 Pro Max",   0.125f, 0.489f, 0.085f } },
        { "iPhone14,4", { "iPhone 13 mini",      0.117f, 0.430f, 0.090f } },
        { "iPhone14,5", { "iPhone 13",           0.121f, 0.415f, 0.087f } },
        { "iPhone14,2", { "iPhone 13 Pro",       0.121f, 0.415f, 0.087f } },
        { "iPhone14,3", { "iPhone 13 Pro Max",   0.125f, 0.380f, 0.087f } },
        { "iPhone14,6", { "iPhone SE (3rd)",     0.035f, 0.0f,   0.0f   } },
        { "iPhone14,7", { "iPhone 14",           0.121f, 0.415f, 0.087f } },
        { "iPhone14,8", { "iPhone 14 Plus",      0.125f, 0.380f, 0.087f } },
        { "iPhone15,2", { "iPhone 14 Pro",       0.140f, 0.0f,   0.0f   } },   // Dynamic Island: nothing to add
        { "iPhone15,3", { "iPhone 14 Pro Max",   0.128f, 0.0f,   0.0f   } },
        { "iPhone15,4", { "iPhone 15",           0.140f, 0.0f,   0.0f   } },
        { "iPhone15,5", { "iPhone 15 Plus",      0.128f, 0.0f,   0.0f   } },
        { "iPhone16,1", { "iPhone 15 Pro",       0.140f, 0.0f,   0.0f   } },
        { "iPhone16,2", { "iPhone 15 Pro Max",   0.128f, 0.0f,   0.0f   } },
        { "iPhone17,1", { "iPhone 16 Pro",       0.154f, 0.0f,   0.0f   } },
        { "iPhone17,2", { "iPhone 16 Pro Max",   0.141f, 0.0f,   0.0f   } },
        { "iPhone17,3", { "iPhone 16",           0.140f, 0.0f,   0.0f   } },
        { "iPhone17,4", { "iPhone 16 Plus",      0.128f, 0.0f,   0.0f   } },
        { "iPhone17,5", { "iPhone 16e",          0.121f, 0.415f, 0.087f } },   // the one new phone that still has a notch
    };
    n = sizeof(rows) / sizeof(rows[0]);
    return rows;
}
} // namespace detail

// Exact model id ("iPhone12,1") -> profile. Unknown ids are guessed from the generation number; an empty or non-iPhone
// id returns false.
inline bool fromModel(const std::string& model, Profile& out) {
    if (model.empty()) return false;
    size_t n = 0; const detail::Row* t = detail::table(n);
    for (size_t i = 0; i < n; ++i) if (model == t[i].id) { out = t[i].p; return true; }
    int major = 0, minor = 0;
    if (std::sscanf(model.c_str(), "iPhone%d,%d", &major, &minor) == 2) {      // a phone newer/older than the table
        Profile g; g.name = "iPhone";
        if (major <= 9)       { g.corner = 0.035f; }                                     // home-button phones
        else if (major <= 14) { g.corner = 0.121f; g.notchW = 0.415f; g.notchH = 0.087f; }   // the notch years
        else                  { g.corner = 0.145f; }                                     // Dynamic Island years
        out = g; return true;
    }
    if (model.rfind("iPad", 0) == 0) { Profile g; g.name = "iPad"; g.corner = 0.05f; out = g; return true; }
    return false;
}

// What to draw for a picture of pw x ph: the phone's own model if known, else MIRROR_DEFAULT_MODEL, except when the
// picture's shape says it cannot be that phone (a 16:9 home-button phone, or an iPad).
inline Profile profileFor(const std::string& model, int pw, int ph) {
    Profile p;
    if (fromModel(model, p)) return p;
    const double aspect = (pw > 0 && ph > 0) ? (double)std::min(pw, ph) / (double)std::max(pw, ph) : 0.46;
    if (aspect > 0.60) { p.name = "tablet"; p.corner = 0.05f; return p; }
    if (aspect > 0.52) { p.name = "home-button phone"; p.corner = 0.035f; return p; }
    if (fromModel(MIRROR_DEFAULT_MODEL, p)) return p;
    return Profile{};
}

// The notch as a closed shape: flat top edge (it starts a little above `top` so no seam shows), little outward "ears"
// where it meets the top edge, rounded bottom corners. cx = horizontal centre, w x h = size in px.
inline Microsoft::WRL::ComPtr<ID2D1PathGeometry> notchPath(ID2D1Factory* f, float cx, float top, float w, float h) {
    Microsoft::WRL::ComPtr<ID2D1PathGeometry> geo;
    if (!f || w < 2.0f || h < 2.0f || FAILED(f->CreatePathGeometry(geo.GetAddressOf()))) return nullptr;
    Microsoft::WRL::ComPtr<ID2D1GeometrySink> s;
    if (FAILED(geo->Open(s.GetAddressOf()))) return nullptr;
    const float x0 = cx - w / 2.0f, x1 = cx + w / 2.0f, y0 = top, y1 = top + h;
    const float rb = std::min(0.60f * h, w / 2.0f);     // bottom corner radius
    const float rt = 0.28f * h;                         // ear radius
    auto arc = [&](float x, float y, float r, D2D1_SWEEP_DIRECTION d) {
        s->AddArc(D2D1::ArcSegment(D2D1::Point2F(x, y), D2D1::SizeF(r, r), 0.0f, d, D2D1_ARC_SIZE_SMALL));
    };
    s->BeginFigure(D2D1::Point2F(x0 - rt, y0 - 3.0f), D2D1_FIGURE_BEGIN_FILLED);
    s->AddLine(D2D1::Point2F(x0 - rt, y0));
    arc(x0, y0 + rt, rt, D2D1_SWEEP_DIRECTION_CLOCKWISE);                       // left ear
    s->AddLine(D2D1::Point2F(x0, y1 - rb));
    arc(x0 + rb, y1, rb, D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE);               // bottom-left
    s->AddLine(D2D1::Point2F(x1 - rb, y1));
    arc(x1, y1 - rb, rb, D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE);               // bottom-right
    s->AddLine(D2D1::Point2F(x1, y0 + rt));
    arc(x1 + rt, y0, rt, D2D1_SWEEP_DIRECTION_CLOCKWISE);                       // right ear
    s->AddLine(D2D1::Point2F(x1 + rt, y0 - 3.0f));
    s->EndFigure(D2D1_FIGURE_END_CLOSED);
    s->Close();
    return geo;
}

} // namespace mirrorlook
