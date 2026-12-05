// RendererPull.cpp -- drawing for the pull-down gesture (Pull.h): the tray dislodging from the top edge on a liquid neck,
// its morph into a circle, the tile selector you scroll while holding, and the popup the circle becomes. Members of
// Renderer in their own file so Renderer.cpp stays untouched apart from the hand-off in render().
//
// The neck / bulb (fillNeck, fillStub) are the phone-mirroring window's blister (MirrorWindow.cpp), so both pulls look
// and move like one family. Differences: the body at the bottom of the neck can sit off-centre (it leans toward the
// cursor), and the neck sinks deep enough into a ROUND body (the circle) that no sliver of background shows between them.
#include "Renderer.h"
#include "PullIcon.h"
#include <algorithm>
#include <cmath>
#include <cwchar>

namespace {
inline float lerpf(float a, float b, float t) { return a + (b - a) * t; }
inline float clamp01(float v) { return std::clamp(v, 0.0f, 1.0f); }
inline float sstep(float t) { t = clamp01(t); return t * t * (3.0f - 2.0f * t); }
constexpr float kNeckFlare = 12.0f;     // meniscus where the neck meets the screen edge (same as the mirror's kFlare)
}

void Renderer::fillNeck(const D2D1_COLOR_F& ink, float cxT, float cxB, float ty, float bt, float nW, float w1, float sinkMax, float q) {
    // A waist of half-width nW hangs from the screen edge (y = ty, centred at cxT) with meniscus flares, and widens in a
    // bell to the body's top (y = bt, centred at cxB, half-width w1).
    // q (0..1) is how far the edge has reached: it is NEVER faded, the shape itself grows. At q = 0 there is nothing; as q
    // grows a drop swells out of the edge, ends in a rounded tip and slides toward the body; at q = 1 the tip has become
    // the body's top and this is the full bridge.
    const float Lfull = bt - ty;
    if (Lfull < 0.6f || q < 0.002f) return;
    const float k = 0.5523f;
    const float e = sstep(q);
    const float sink = sinkMax * e;                                // sinks into the body only once joined
    const float w1v = lerpf(std::min(nW, w1), w1, e * e);          // width of the bell's mouth
    nW = std::min(nW, w1v);
    const float cxM = lerpf(cxT, cxB, e * e * e);                  // the drop hangs straight down and slides toward the body as it lands
    const float bottom = ty + Lfull * e + sink;                    // lowest point of the shape
    float capH = std::min((1.0f - e) * w1v * 0.9f, 0.5f * (bottom - ty));   // rounded tip while not joined
    float bv = bottom - sink - capH;                               // where the bell meets the (virtual) top
    if (bv - ty < 0.6f) { bv = ty + 0.6f; capH = std::max(0.0f, bottom - sink - bv); }
    const float L = bv - ty;
    const float fl = kNeckFlare * sstep(L / (kNeckFlare * 1.5f));
    const float fv = std::min(fl, L * 0.5f);
    const float yb = std::max(ty + fv, bv - L * 0.5f);

    ComPtr<ID2D1PathGeometry> g;
    if (FAILED(d2dFactory_->CreatePathGeometry(g.GetAddressOf()))) return;
    ComPtr<ID2D1GeometrySink> sk;
    if (FAILED(g->Open(sk.GetAddressOf()))) return;
    auto bez = [&](float x1, float y1, float x2, float y2, float x3, float y3) {
        sk->AddBezier(D2D1::BezierSegment(D2D1::Point2F(x1, y1), D2D1::Point2F(x2, y2), D2D1::Point2F(x3, y3)));
    };
    sk->BeginFigure(D2D1::Point2F(cxT - nW - fl, ty), D2D1_FIGURE_BEGIN_FILLED);
    bez(cxT - nW - fl + fl * k, ty,   cxT - nW, ty + fv * (1 - k),   cxT - nW, ty + fv);              // left meniscus
    sk->AddLine(D2D1::Point2F(cxT - nW, yb));
    bez(cxT - nW, yb + k * (bv - yb),   cxM - w1v + k * (w1v - nW), bv,   cxM - w1v, bv);              // left bell
    sk->AddLine(D2D1::Point2F(cxM - w1v, bv + sink));
    bez(cxM - w1v, bv + sink + capH * k,   cxM - w1v * k, bottom,   cxM, bottom);                      // rounded tip, left half
    bez(cxM + w1v * k, bottom,   cxM + w1v, bv + sink + capH * k,   cxM + w1v, bv + sink);             // ... right half
    sk->AddLine(D2D1::Point2F(cxM + w1v, bv));
    bez(cxM + w1v - k * (w1v - nW), bv,   cxT + nW, yb + k * (bv - yb),   cxT + nW, yb);               // right bell
    sk->AddLine(D2D1::Point2F(cxT + nW, ty + fv));
    bez(cxT + nW, ty + fv * (1 - k),   cxT + nW + fl - fl * k, ty,   cxT + nW + fl, ty);               // right meniscus
    sk->EndFigure(D2D1_FIGURE_END_CLOSED);
    if (FAILED(sk->Close())) return;
    brush_->SetColor(ink);
    rt_->FillGeometry(g.Get(), brush_.Get());
}

void Renderer::fillStub(const D2D1_COLOR_F& ink, float cx, float ty, float h) {
    if (h < 0.4f) return;
    const float hw = 15.0f, fl = 9.0f;
    ComPtr<ID2D1PathGeometry> g;
    if (FAILED(d2dFactory_->CreatePathGeometry(g.GetAddressOf()))) return;
    ComPtr<ID2D1GeometrySink> sk;
    if (FAILED(g->Open(sk.GetAddressOf()))) return;
    sk->BeginFigure(D2D1::Point2F(cx - hw - fl, ty), D2D1_FIGURE_BEGIN_FILLED);
    sk->AddBezier(D2D1::BezierSegment(D2D1::Point2F(cx - hw, ty), D2D1::Point2F(cx - hw * 0.75f, ty + h), D2D1::Point2F(cx, ty + h)));
    sk->AddBezier(D2D1::BezierSegment(D2D1::Point2F(cx + hw * 0.75f, ty + h), D2D1::Point2F(cx + hw, ty), D2D1::Point2F(cx + hw + fl, ty)));
    sk->EndFigure(D2D1_FIGURE_END_CLOSED);
    if (FAILED(sk->Close())) return;
    brush_->SetColor(ink);
    rt_->FillGeometry(g.Get(), brush_.Get());
}

void Renderer::drawPullGlyph(int tile, float cx, float cy, float u, float a) {
    if (a < 0.01f || u < 1.0f) return;
    brush_->SetColor(D2D1::ColorF(1, 1, 1, a));
    const float sw = std::max(1.5f, u * 0.17f);
    ID2D1StrokeStyle* ss = roundJoinStyle_.Get();
    auto P = [&](float x, float y) { return D2D1::Point2F(cx + x * u, cy + y * u); };
    auto line = [&](float x0, float y0, float x1, float y1) { rt_->DrawLine(P(x0, y0), P(x1, y1), brush_.Get(), sw, ss); };
    auto rrect = [&](float l, float t, float r, float b, float rad) {
        rt_->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx + l * u, cy + t * u, cx + r * u, cy + b * u), rad * u, rad * u),
                                  brush_.Get(), sw, ss);
    };
    switch (tile) {
        case 0: {   // settings: ring, hub, eight teeth
            rt_->DrawEllipse(D2D1::Ellipse(P(0, 0), 0.46f * u, 0.46f * u), brush_.Get(), sw, ss);
            rt_->DrawEllipse(D2D1::Ellipse(P(0, 0), 0.16f * u, 0.16f * u), brush_.Get(), sw, ss);
            for (int i = 0; i < 8; ++i) {
                const float ang = i * 3.14159265f / 4.0f, c = std::cos(ang), s = std::sin(ang);
                line(c * 0.64f, s * 0.64f, c * 0.86f, s * 0.86f);
            }
            break;
        }
        case 1:     // terminal: window with a prompt
            rrect(-0.85f, -0.62f, 0.85f, 0.62f, 0.2f);
            line(-0.5f, -0.22f, -0.2f, 0.0f); line(-0.2f, 0.0f, -0.5f, 0.22f);
            line(0.0f, 0.24f, 0.45f, 0.24f);
            break;
        case 2:     // apps: a 2 x 2 grid of little rounded squares
            rrect(-0.78f, -0.78f, -0.06f, -0.06f, 0.2f);
            rrect( 0.06f, -0.78f,  0.78f, -0.06f, 0.2f);
            rrect(-0.78f,  0.06f, -0.06f,  0.78f, 0.2f);
            rrect( 0.06f,  0.06f,  0.78f,  0.78f, 0.2f);
            break;
        default:    // spaces: two stacked windows
            rrect(-0.35f, -0.78f, 0.85f, 0.2f, 0.18f);
            rrect(-0.85f, -0.2f, 0.35f, 0.78f, 0.18f);
            break;
    }
}

ComPtr<ID2D1LinearGradientBrush> Renderer::linGrad(D2D1_POINT_2F p0, D2D1_POINT_2F p1, std::initializer_list<D2D1_GRADIENT_STOP> stops, float opacity) {
    ComPtr<ID2D1GradientStopCollection> sc;
    ComPtr<ID2D1LinearGradientBrush> lb;
    if (FAILED(rt_->CreateGradientStopCollection(stops.begin(), (UINT32)stops.size(), sc.GetAddressOf()))) return nullptr;
    if (FAILED(rt_->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(p0, p1), sc.Get(), lb.GetAddressOf()))) return nullptr;
    lb->SetOpacity(opacity);
    return lb;
}

namespace { inline D2D1_COLOR_F rgb8(int r, int g, int b, float a = 1.0f) { return D2D1::ColorF(r / 255.0f, g / 255.0f, b / 255.0f, a); } }

// The tile pictures live in PullIconTex.h / PullIcon.h (shared with the Apps and Spaces windows).
void Renderer::drawPullIcon(int tile, float cx, float cy, float R, float a, float lit) {
    pullicon::drawTileIcon(rt_.Get(), icons_, tile, cx, cy, R, a, lit);
}

ID2D1Layer* Renderer::balloonLayer() {
    if (!balloonLayer_) rt_->CreateLayer(nullptr, balloonLayer_.GetAddressOf());
    return balloonLayer_.Get();
}

// The little coloured badges in the Settings sidebar (System Settings style): a rounded square with a white picture.
void Renderer::drawSettingsBadge(int page, float cx, float cy, float s, float a) {
    if (a < 0.01f) return;
    ID2D1StrokeStyle* ss = roundJoinStyle_.Get();
    const float h = s / 2.0f, rad = s * 0.26f;
    const D2D1_ROUNDED_RECT body = D2D1::RoundedRect(D2D1::RectF(cx - h, cy - h, cx + h, cy + h), rad, rad);
    auto white = [&](float k) { brush_->SetColor(D2D1::ColorF(1, 1, 1, k * a)); return brush_.Get(); };
    const bool tray = (page == (int)pull::SettingsPage::Tray), general = (page == (int)pull::SettingsPage::General), handoffPg = (page == (int)pull::SettingsPage::Handoff);
    const bool devPg = (page == (int)pull::SettingsPage::Developer), notchPg = (page == (int)pull::SettingsPage::Notch);
    auto bg = notchPg ? linGrad(D2D1::Point2F(0, cy - h), D2D1::Point2F(0, cy + h), { { 0.0f, rgb8(72, 72, 78) }, { 1.0f, rgb8(20, 20, 24) } }, a)
            : devPg ? linGrad(D2D1::Point2F(0, cy - h), D2D1::Point2F(0, cy + h), { { 0.0f, rgb8(191, 90, 242) }, { 1.0f, rgb8(110, 50, 200) } }, a)
            : handoffPg ? linGrad(D2D1::Point2F(0, cy - h), D2D1::Point2F(0, cy + h), { { 0.0f, rgb8(100, 220, 120) }, { 1.0f, rgb8(40, 170, 75) } }, a)
            : tray    ? linGrad(D2D1::Point2F(0, cy - h), D2D1::Point2F(0, cy + h), { { 0.0f, rgb8(90, 200, 250) }, { 1.0f, rgb8(10, 120, 245) } }, a)
            : general ? linGrad(D2D1::Point2F(0, cy - h), D2D1::Point2F(0, cy + h), { { 0.0f, rgb8(174, 174, 178) }, { 1.0f, rgb8(99, 99, 102) } }, a)
                      : linGrad(D2D1::Point2F(0, cy - h), D2D1::Point2F(0, cy + h), { { 0.0f, rgb8(255, 159, 10) }, { 1.0f, rgb8(255, 90, 0) } }, a);
    if (bg) rt_->FillRoundedRectangle(body, bg.Get());
    if (general) {         // three slider tracks, a knob on each (System Settings' grey "General" badge)
        const float sw = std::max(1.5f, s * 0.085f), kr = s * 0.095f;
        const float knob[3] = { -0.12f, 0.13f, -0.03f };
        for (int q = 0; q < 3; ++q) {
            const float ly = cy + (float)(q - 1) * s * 0.24f;
            rt_->DrawLine(D2D1::Point2F(cx - s * 0.30f, ly), D2D1::Point2F(cx + s * 0.30f, ly), white(0.55f), sw, ss);
            rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx + knob[q] * s, ly), kr, kr), white(1.0f));
        }
    } else if (notchPg) {         // a screen with the notch hanging from its top edge
        const float sw = std::max(1.5f, s * 0.085f);
        rt_->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - s * 0.30f, cy - s * 0.24f, cx + s * 0.30f, cy + s * 0.24f), s * 0.07f, s * 0.07f), white(0.75f), sw * 0.8f, ss);
        rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - s * 0.13f, cy - s * 0.24f, cx + s * 0.13f, cy - s * 0.10f), s * 0.05f, s * 0.05f), white(1.0f));
    } else if (devPg) {           // "</>": two angle brackets and a slash
        const float sw = std::max(1.5f, s * 0.085f), k = s * 0.17f;
        rt_->DrawLine(D2D1::Point2F(cx - s * 0.12f, cy - k), D2D1::Point2F(cx - s * 0.30f, cy), white(1.0f), sw, ss);
        rt_->DrawLine(D2D1::Point2F(cx - s * 0.30f, cy), D2D1::Point2F(cx - s * 0.12f, cy + k), white(1.0f), sw, ss);
        rt_->DrawLine(D2D1::Point2F(cx + s * 0.12f, cy - k), D2D1::Point2F(cx + s * 0.30f, cy), white(1.0f), sw, ss);
        rt_->DrawLine(D2D1::Point2F(cx + s * 0.30f, cy), D2D1::Point2F(cx + s * 0.12f, cy + k), white(1.0f), sw, ss);
        rt_->DrawLine(D2D1::Point2F(cx + s * 0.06f, cy - k * 1.15f), D2D1::Point2F(cx - s * 0.06f, cy + k * 1.15f), white(0.7f), sw, ss);
    } else if (handoffPg) {       // a phone with a signal ring: music handed over
        const float sw = std::max(1.5f, s * 0.085f);
        rt_->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - s * 0.13f, cy - s * 0.27f, cx + s * 0.13f, cy + s * 0.27f), s * 0.05f, s * 0.05f), white(1.0f), sw * 0.8f, ss);
        rt_->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), s * 0.31f, s * 0.31f), white(0.55f), sw * 0.7f, ss);
    } else if (tray) {            // an arrow dropping into a tray
        const float sw = std::max(1.5f, s * 0.085f);
        rt_->DrawLine(D2D1::Point2F(cx, cy - s * 0.30f), D2D1::Point2F(cx, cy + s * 0.06f), white(1.0f), sw, ss);
        rt_->DrawLine(D2D1::Point2F(cx - s * 0.17f, cy - s * 0.09f), D2D1::Point2F(cx, cy + s * 0.08f), white(1.0f), sw, ss);
        rt_->DrawLine(D2D1::Point2F(cx + s * 0.17f, cy - s * 0.09f), D2D1::Point2F(cx, cy + s * 0.08f), white(1.0f), sw, ss);
        rt_->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - s * 0.30f, cy + s * 0.15f, cx + s * 0.30f, cy + s * 0.32f), s * 0.07f, s * 0.07f), white(1.0f), sw, ss);
    } else {               // Mission Control's own mark: four little rounded squares
        const float q = s * 0.23f, gap = s * 0.08f, o = -(q + gap / 2);
        for (int i = 0; i < 4; ++i) {
            const float qx = cx + o + (i % 2) * (q + gap), qy = cy + o + (i / 2) * (q + gap);
            rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(qx, qy, qx + q, qy + q), q * 0.28f, q * 0.28f), white(i == 0 ? 1.0f : 0.88f));
        }
    }
    brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.22f * a));                                                              // lit hairline
    rt_->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - h + 0.5f, cy - h + 0.5f, cx + h - 0.5f, cy + h - 0.5f), rad, rad), brush_.Get(), 1.0f);
}

void Renderer::drawPull(const FrameParams& p) {
    const PullFrame& f = *p.pull;
    const float cxs = WINDOW_W / 2.0f;                                   // the notch's centre: where the edge hangs the neck
    const D2D1_COLOR_F ink = D2D1::ColorF(p.color.r / 255.0f, p.color.g / 255.0f, p.color.b / 255.0f, 1.0f);

    // centred one-line text (the shared formats are left-aligned, so flip and restore)
    auto centred = [&](const std::wstring& s, IDWriteTextFormat* fmt, float x, float y, float w, float h, float a) {
        if (!fmt || a < 0.01f) return;
        brush_->SetColor(D2D1::ColorF(1, 1, 1, a));
        fmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        rt_->DrawText(s.c_str(), (UINT32)s.size(), fmt, D2D1::RectF(x - w / 2, y, x + w / 2, y + h), brush_.Get());
        fmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    };

    // near-invisible hit area: a layered window only receives (OLE) drags where alpha > 0
    if (f.probe) {
        brush_->SetColor(D2D1::ColorF(0, 0, 0, 2.0f / 255.0f));
        rt_->FillRectangle(D2D1::RectF((float)f.probe->left, (float)f.probe->top, (float)f.probe->right, (float)f.probe->bottom), brush_.Get());
    }

    // ---- the tray shrinking on the edge -> drawn out of it as a circle -> selector ---------------------------------------
    // Render() skipped the ordinary pill while this runs, so the whole shape is drawn here, back to front:
    //   the bulb the edge keeps  ->  the neck  ->  corner flares (only while still touching the edge)  ->  shadow  ->
    //   the body (tray shrinking around its centre into a circle)  ->  the files, clipped to it and fading  ->  the tiles.
    if (f.pill && f.v.leaving) {
        const pull::View& v = f.v;
        float isTop = 0.0f, isBot = p.h;
        if (g_notchIsland) islandSpan(p.h, isTop, isBot);
        pull::Body b = pull::bodyOf(v, p.w, isBot - isTop, p.r);
        // Island: the SAME morph (pill -> circle -> follows the cursor), but nothing hangs from the edge -- the island itself is the body.
        if (g_notchIsland) b.cy += isTop * (1.0f - v.lam);
        if (b.w >= 2.0f && b.h >= 2.0f) {
            const float bcx = cxs + v.islandLean;
            const float bt = b.cy - b.h / 2.0f, bb = b.cy + b.h / 2.0f;
            const float bl = bcx - b.w / 2.0f, br = bcx + b.w / 2.0f;
            const float L = pull::L_PINCH;
            const float da = g_notchIsland ? std::max(sstep(v.lam * 3.0f), sstep(pull::shrinkEase(v.shrink) / 0.3f))
                                           : (v.pinched ? sstep((bt - L * 0.8f) / 40.0f) : 0.0f);   // 0 = on the neck .. 1 = well clear of the edge
            const float rad = std::max(0.0f, std::min({ b.r, b.w / 2.0f, b.h / 2.0f }));

            if (!g_notchIsland) fillStub(ink, cxs, 0.0f, v.stub);

            // Where the corner flares live. They belong to the SCREEN EDGE and to whatever hangs from it: the neck's wall while
            // a neck exists (so they are welded to it and stretch with it), the body's own corners only while it is flush.
            float edgeCx = bcx, edgeHalf = b.w / 2.0f, edgeY = bt;
            bool necked = false;

            if (!g_notchIsland && !v.pinched && bt > 0.6f) {
                const float halfW = b.w / 2.0f;
                const float thin = std::pow(1.0f - pull::neckStretch(bt), 1.6f);   // 1 = as wide as the body .. 0 = a thread
                float nW = pull::THREAD_W + (halfW * 0.92f - pull::THREAD_W) * thin;   // the waist thins as the neck lengthens ...
                nW = lerpf(halfW, nW, sstep(bt / 20.0f));                  // ... but right at the edge it is as wide as the body
                const float flat = std::max(0.0f, halfW - rad);            // half-length of the body's flat top
                const float w1 = std::max(nW, flat);
                const float dx = std::max(0.0f, w1 - flat);
                const float depth = rad - std::sqrt(std::max(0.0f, rad * rad - dx * dx));   // how far below its top the body's edge is under the bell
                fillNeck(ink, cxs, bcx, 0.0f, bt, nW, w1, 3.0f + depth, 1.0f);
                necked = true; edgeCx = cxs; edgeHalf = nW; edgeY = 0.0f;
            }

            const float touch = g_notchIsland ? 0.0f : 1.0f - sstep(bt / 16.0f);                   // 1 = flush with the edge
            // At the edge, on the neck's wall: the larger of this and the neck's own meniscus wins (the wedges nest), so the
            // hand-over between the two is seamless and the flare can never float next to the body.
            if (touch > 0.01f) drawFlaredCorners(edgeCx - edgeHalf, edgeCx + edgeHalf, edgeY, FLARE_R * touch, ink);

            if (da > 0.01f) {                                               // soft shadow: once it is free, it floats
                for (int k = 3; k >= 1; --k) {
                    brush_->SetColor(D2D1::ColorF(0, 0, 0, 0.07f * da));
                    const float g = k * 5.0f;
                    rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(bl - g, bt - g + 5.0f, br + g, bb + g + 5.0f), rad + g, rad + g), brush_.Get());
                }
            }

            // the body: a rounded rectangle whose top corners are cut flat while it still touches the edge
            // With a neck the body's top corners stay round: the neck sinks into them and supplies the squared look itself, so
            // the corners are part of the one shape instead of a second, independent outline.
            const float cut = necked ? 0.0f : touch * (rad * 1.7f + 2.0f);
            brush_->SetColor(ink);
            rt_->PushAxisAlignedClip(D2D1::RectF(bl - 3.0f, bt, br + 3.0f, bb + 3.0f), D2D1_ANTIALIAS_MODE_ALIASED);
            {
                const float rr = std::min(rad, (bb - (bt - cut)) / 2.0f);
                rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(bl, bt - cut, br, bb), rr, rr), brush_.Get());
            }
            rt_->PopAxisAlignedClip();

            const float selA = v.pinched ? sstep((bt - L) / 30.0f) : 0.0f;   // the tiles appear as the circle clears the edge
            if (da > 0.01f) {                                               // hairline rim once it floats (the centre tile has its own)
                brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.10f * da * (1.0f - selA)));
                rt_->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(bl + 0.5f, bt + 0.5f, br - 0.5f, bb - 0.5f), std::max(0.0f, rad - 0.5f), std::max(0.0f, rad - 0.5f)), brush_.Get(), 1.0f);
            }

            // the files: the tray's own layout, clipped to the shrinking body and gone well before it is a circle
            const float fa = 1.0f - sstep(pull::shrinkEase(v.shrink) / 0.32f);
            if (fa > 0.01f && p.content && *p.content == L"tray") {
                ComPtr<ID2D1RoundedRectangleGeometry> mask;
                ComPtr<ID2D1Layer> layer;
                if (SUCCEEDED(d2dFactory_->CreateRoundedRectangleGeometry(
                        D2D1::RoundedRect(D2D1::RectF(bl, bt, br, bb), rad, rad), mask.GetAddressOf())) &&
                    SUCCEEDED(rt_->CreateLayer(nullptr, layer.GetAddressOf()))) {
                    D2D1_LAYER_PARAMETERS lp = D2D1::LayerParameters(D2D1::InfiniteRect(), mask.Get(),
                        D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::IdentityMatrix(), fa);
                    rt_->PushLayer(&lp, layer.Get());
                    drawTray(p, bl, bt, br, bb);
                    rt_->PopLayer();
                }
            }

            // the selector: the circle IS the centre tile; its neighbours shrink and fade to the sides
            if (selA > 0.01f) {
                const float R = std::min(b.w, b.h) / 2.0f;
                const float icx = bcx, icy = b.cy;
                const float STEP = pull::ISLAND_R * 1.85f;
                for (int pass = 0; pass < 2; ++pass) {                      // neighbours first, the selected tile on top
                    for (int i = 0; i < pull::TILE_COUNT; ++i) {
                        const float off = (float)i - v.selF, a = std::fabs(off);
                        if ((pass == 0) == (a < 0.5f)) continue;
                        const float m = clamp01(a);
                        const float rr = R * lerpf(1.0f, 0.5f, m);
                        const float tx = icx + off * STEP;
                        const float al = selA * lerpf(1.0f, 0.55f, m) * clamp01(2.6f - a);
                        const float g = lerpf(0.0f, 0.13f, m);              // centre = notch black, sides = lifted charcoal
                        brush_->SetColor(D2D1::ColorF(g, g, g, al));
                        rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(tx, icy), rr, rr), brush_.Get());
                        // The tile is a lens of glass inside a thin black skin (the same skin the popup keeps as its outline). At rest it is
                        // quiet: a charcoal disc, a dim glyph, a faint rim. The selected one lifts: it lights up from within, the glyph goes
                        // fully white (the gear turns into place) and the specular rim comes up.
                        const float lit = 1.0f - m, rl = std::max(2.0f, rr - 2.0f);
                        pullicon::drawGlassGlow(rt_.Get(), tx, icy, rl, al * lit);
                        drawPullIcon(i, tx, icy, rl * 1.08f, al * lerpf(1.0f, 0.6f, m), lit);
                        pullicon::drawGlassRim(rt_.Get(), tx - rl + 0.65f, icy - rl + 0.65f, tx + rl - 0.65f, icy + rl - 0.65f, nullptr,
                                               al * lerpf(0.35f, 1.0f, lit), 1.3f);
                    }
                }
                centred(pull::tileName(v.sel), fontSegoeSemibold_.Get(), icx, icy + R + 14.0f, 220.0f, 24.0f, selA * 0.92f);
            }
        }
    }

    // ---- the popup the circle turned into: a BALLOON -------------------------------------------------------------------------
    // The black circle you let go of is the balloon's skin. The popup's content is born as a circle at its centre and inflates;
    // the skin is pushed outwards with it and gets thinner, until it is only the popup's 2px black outline (see pull::balloonOf).
    // Contents are laid out for the FINAL popup (bx, by = its centre) and revealed through the growing inner shape, so what you see
    // is the content itself pushing the black out of the way, not a window fading in over it.
    if (f.bubble && f.bubbleT > 0.005f) {
        const float t = f.bubbleT, tc = clamp01(t);
        const float bx = f.bCx, by = f.bCy;
        const float w = pull::BUBBLE_W, h = pull::BUBBLE_H;
        const float l = bx - w / 2, tp = by - h / 2, r = bx + w / 2, b = by + h / 2;      // the final popup
        const pull::Balloon bal = pull::balloonOf(t, f.bFromX, f.bFromY, f.bFromW, f.bFromH, bx, by, w, h, 30.0f);
        const pull::BalloonRect& o = bal.outer;
        for (int k = 3; k >= 1; --k) {                          // soft drop shadow (follows the outer shape)
            brush_->SetColor(D2D1::ColorF(0, 0, 0, 0.07f * tc));
            fillSquircle(o.l - k * 4.0f, o.t - k * 2.0f + 6.0f, o.r + k * 4.0f, o.b + k * 4.0f + 6.0f, o.rad + k * 4.0f, brush_.Get());
        }
        brush_->SetColor(D2D1::ColorF(0, 0, 0, 1.0f));          // the black outline: ONE thickness (BALLOON_WALL) from first frame to last
        fillSquircle(o.l, o.t, o.r, o.b, o.rad, brush_.Get());

        if (bal.hasFace) {                                      // inside it: the tile's black glass, its glyph and its rim ...
            const pull::BalloonRect& fc = bal.face;
            const pullicon::GlassColors gc = pullicon::glassColors(f.bubbleTile);
            ComPtr<ID2D1PathGeometry> faceGeo = makeSquircle(fc.l, fc.t, fc.r, fc.b, fc.rad);
            if (faceGeo) {
                if (auto glass = linGrad(D2D1::Point2F(0, fc.t), D2D1::Point2F(0, fc.b),
                        { { 0.0f, D2D1::ColorF(gc.tr, gc.tg, gc.tb, 1) }, { 1.0f, D2D1::ColorF(gc.br, gc.bg, gc.bb, 1) } }, 1.0f))
                    rt_->FillGeometry(faceGeo.Get(), glass.Get());
            }
            const float pic = 1.0f - sstep((t - 0.12f) / 0.30f);                // ... until the content has pushed the glyph out
            const float cxf = (fc.l + fc.r) / 2, cyf = (fc.t + fc.b) / 2, rf = bal.circle / 2.0f;
            pullicon::drawGlassGlow(rt_.Get(), cxf, cyf, rf, pic);
            drawPullIcon(f.bubbleTile, cxf, cyf, rf * 1.08f, pic);
            // The rim is the selected tile's rim, carried along: the same strength at first, then it eases away as the popup settles
            // (the open popup is plain black glass with its black outline).
            pullicon::drawGlassRim(rt_.Get(), fc.l, fc.t, fc.r, fc.b, faceGeo.Get(), 1.0f - sstep((t - 0.50f) / 0.50f), 1.3f);
        }

        bool balloonClipped = false;
        if (bal.hasCore) {                                      // ... and the popup's own content, inflating from the centre
            const pull::BalloonRect& in = bal.core;
            brush_->SetColor(D2D1::ColorF(0.055f, 0.055f, 0.063f, 1.0f));
            fillSquircle(in.l, in.t, in.r, in.b, in.rad, brush_.Get());
            if (t < 0.995f) {                                   // everything below is drawn through the core's shape (and swells a little with it)
                ComPtr<ID2D1PathGeometry> mask = makeSquircle(in.l, in.t, in.r, in.b, in.rad);
                if (mask && balloonLayer()) {
                    D2D1_LAYER_PARAMETERS lp = D2D1::LayerParameters(D2D1::InfiniteRect(), mask.Get(),
                        D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::IdentityMatrix(), 1.0f);
                    rt_->PushLayer(&lp, balloonLayer());
                    balloonClipped = true;
                    rt_->SetTransform(D2D1::Matrix3x2F::Scale(bal.contentScale, bal.contentScale, D2D1::Point2F(bx, by)));
                }
            }
        }

        const float ca = clamp01(t / 0.30f);                    // the content is simply there; this only softens its very first pixels
        if (f.bubbleTile == (int)pull::Tile::Settings) {
            // ---- Settings: title strip, sidebar of sections on the left, the open section's page on the right ----------
            drawPullIcon(f.bubbleTile, bx - 52.0f, tp + 34.0f, 16.0f, ca);
            centred(pull::tileName(f.bubbleTile), fontSegoeSemibold_.Get(), bx + 8.0f, tp + 22.0f, 140.0f, 26.0f, ca);
            {   // close button: a red dot like a Mac window's; its x only appears when the cursor is on it
                const pull::Box cb = pull::closeButtonBox(bx, by);
                const float ccx = (cb.l + cb.r) / 2, ccy = (cb.t + cb.b) / 2;
                brush_->SetColor(D2D1::ColorF(0.78f, 0.22f, 0.20f, ca));                       // darker rim
                rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(ccx, ccy), pull::CLOSE_DOT_R + 0.7f, pull::CLOSE_DOT_R + 0.7f), brush_.Get());
                brush_->SetColor(D2D1::ColorF(1.0f, 0.373f, 0.341f, ca));                      // #FF5F57
                rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(ccx, ccy), pull::CLOSE_DOT_R, pull::CLOSE_DOT_R), brush_.Get());
                if (f.closeHot) {
                    brush_->SetColor(D2D1::ColorF(0.30f, 0.02f, 0.02f, 0.75f * ca));
                    rt_->DrawLine(D2D1::Point2F(ccx - 2.5f, ccy - 2.5f), D2D1::Point2F(ccx + 2.5f, ccy + 2.5f), brush_.Get(), 1.5f, roundJoinStyle_.Get());
                    rt_->DrawLine(D2D1::Point2F(ccx - 2.5f, ccy + 2.5f), D2D1::Point2F(ccx + 2.5f, ccy - 2.5f), brush_.Get(), 1.5f, roundJoinStyle_.Get());
                }
            }
            brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.08f * ca));                       // hairline under the title strip
            rt_->FillRectangle(D2D1::RectF(l + pull::SETTINGS_PAD, tp + pull::SETTINGS_HEADER_H, r - pull::SETTINGS_PAD, tp + pull::SETTINGS_HEADER_H + 1.0f), brush_.Get());

            // left-aligned text (the shared formats are left-aligned by default)
            auto leftText = [&](const wchar_t* s, IDWriteTextFormat* fmt, float x0, float y0, float x1, float y1, float a) {
                if (!fmt || a < 0.01f) return;
                brush_->SetColor(D2D1::ColorF(1, 1, 1, a));
                rt_->DrawText(s, (UINT32)wcslen(s), fmt, D2D1::RectF(x0, y0, x1, y1), brush_.Get());
            };

            // sidebar: one item per section; the open one is lifted and gets a little accent bar on its left edge
            for (int i = 0; i < pull::settingsPageCount(f.devMode); ++i) {
                const pull::Box it = pull::sidebarItemBox(bx, by, i);
                const bool open = (i == f.settingsPage);
                if (open) {
                    brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.10f * ca));
                    rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(it.l, it.t, it.r, it.b), 10.0f, 10.0f), brush_.Get());
                    brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.95f * ca));
                    rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(it.l + 1.0f, (it.t + it.b) / 2 - 9.0f, it.l + 4.0f, (it.t + it.b) / 2 + 9.0f), 1.5f, 1.5f), brush_.Get());
                }
                drawSettingsBadge(i, it.l + 25.0f, (it.t + it.b) / 2, 22.0f, ca * (open ? 1.0f : 0.85f));
                leftText(pull::settingsPageName(i), fontSegoe_.Get(), it.l + 44.0f, it.t + 8.0f, it.r - 6.0f, it.b, ca * (open ? 0.95f : 0.7f));
            }

            // the page
            const pull::Box pg = pull::pageBox(bx, by);
            leftText(pull::settingsPageName(f.settingsPage), fontSegoeSemibold_.Get(), pg.l + 2.0f, tp + pull::PAGE_TITLE_TOP, pg.r, tp + pull::PAGE_TITLE_TOP + 28.0f, ca * 0.95f);

            if (f.settingsPage == (int)pull::SettingsPage::General) {
                // ---- General: "Mac-style windows" and its two parts, as three switch rows ----------------------------------------
                const pull::Box gc = pull::genCardBox(bx, by);
                brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.055f * ca));
                rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(gc.l, gc.t, gc.r, gc.b), 14.0f, 14.0f), brush_.Get());
                for (int i = 1; i < pull::GEN_ROWS; ++i) {
                    const pull::Box sep = pull::genRowBox(bx, by, i);
                    brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.08f * ca));
                    rt_->FillRectangle(D2D1::RectF(sep.l + 16.0f, sep.t, sep.r - 16.0f, sep.t + 1.0f), brush_.Get());
                }
                struct GenText { const wchar_t* label; const wchar_t* hint; };
                static const GenText gen[pull::GEN_ROWS] = {
                    { L"Mac-style windows",      L"Traffic lights and squircle corners everywhere" },
                    { L"Traffic-light buttons",  L"Replace minimise, maximise and close" },
                    { L"Squircle corners",       L"Continuous rounded corners on every window" },
                    { L"Developer mode",         L"Adds a Developer page to Settings" },
                };
                const bool masterOn = f.genSwitch[0] > 0.5f;
                for (int i = 0; i < pull::GEN_ROWS; ++i) {
                    const pull::Box row = pull::genRowBox(bx, by, i), sw = pull::genSwitchBox(bx, by, i);
                    const float rowA = ca * ((i == 0 || i == (int)pull::GenRow::DevMode || masterOn) ? 1.0f : 0.5f);      // the two parts are dimmed while the master is off
                    leftText(gen[i].label, fontSegoeSemibold_.Get(), row.l + 16.0f, row.t + 7.0f,  sw.l - 10.0f, row.t + 29.0f, rowA * 0.95f);
                    leftText(gen[i].hint,  fontSegoe_.Get(),         row.l + 16.0f, row.t + 29.0f, sw.l - 10.0f, row.t + 51.0f, rowA * 0.45f);
                    const float on = f.genSwitch[i];
                    const float m = clamp01(on);
                    const float th = sw.b - sw.t;
                    brush_->SetColor(D2D1::ColorF(lerpf(0.30f, 0.20f, m), lerpf(0.30f, 0.78f, m), lerpf(0.33f, 0.35f, m), rowA));
                    rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(sw.l, sw.t, sw.r, sw.b), th / 2, th / 2), brush_.Get());
                    const float kr = th / 2 - 2.5f;
                    const float kx = lerpf(sw.l + th / 2, sw.r - th / 2, on);
                    const float ky = (sw.t + sw.b) / 2;
                    brush_->SetColor(D2D1::ColorF(0, 0, 0, 0.25f * rowA));
                    rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(kx, ky + 1.2f), kr, kr), brush_.Get());
                    brush_->SetColor(D2D1::ColorF(1, 1, 1, rowA));
                    rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(kx, ky), kr, kr), brush_.Get());
                }
            } else if (f.settingsPage == (int)pull::SettingsPage::Notch) {
                // ---- Notch: shape (Notch | Island) and width (- / +) ---------------------------------------------------------------
                const pull::Box nc = pull::mcCardBox(bx, by);
                brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.055f * ca));
                rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(nc.l, nc.t, nc.l + (nc.r - nc.l), nc.t + (float)pull::NOTCH_ROWS * pull::MC_ROW_H), 14.0f, 14.0f), brush_.Get());
                {
                    const pull::Box sep = pull::notchRowBox(bx, by, 1);
                    brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.08f * ca));
                    rt_->FillRectangle(D2D1::RectF(sep.l + 16.0f, sep.t, sep.r - 16.0f, sep.t + 1.0f), brush_.Get());
                }
                auto seg = [&](int rowIdx, const wchar_t* label, const std::wstring& hint, const wchar_t* l0, const wchar_t* l1, int selected) {
                    const pull::Box row = pull::notchRowBox(bx, by, rowIdx);
                    const pull::Box s0 = pull::segmentBox(bx, by, rowIdx, 0), s1 = pull::segmentBox(bx, by, rowIdx, 1);
                    leftText(label, fontSegoeSemibold_.Get(), row.l + 16.0f, row.t + 7.0f,  s0.l - 10.0f, row.t + 29.0f, ca * 0.95f);
                    leftText(hint.c_str(), fontSegoe_.Get(),  row.l + 16.0f, row.t + 29.0f, s0.l - 10.0f, row.t + 51.0f, ca * 0.45f);
                    brush_->SetColor(D2D1::ColorF(0, 0, 0, 0.35f * ca));
                    rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(s0.l, s0.t, s1.r, s1.b), 8.0f, 8.0f), brush_.Get());
                    if (selected >= 0) {
                        const pull::Box sel = selected == 0 ? s0 : s1;
                        brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.20f * ca));
                        rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(sel.l + 2.0f, sel.t + 2.0f, sel.r - 2.0f, sel.b - 2.0f), 6.5f, 6.5f), brush_.Get());
                    }
                    const float a0 = selected < 0 ? 0.9f : (selected == 0 ? 0.95f : 0.55f), a1 = selected < 0 ? 0.9f : (selected == 1 ? 0.95f : 0.55f);
                    centred(l0, fontSegoe_.Get(), (s0.l + s0.r) / 2, s0.t + 2.5f, s0.r - s0.l, s0.b - s0.t - 3.0f, ca * a0);
                    centred(l1, fontSegoe_.Get(), (s1.l + s1.r) / 2, s1.t + 2.5f, s1.r - s1.l, s1.b - s1.t - 3.0f, ca * a1);
                };
                seg(0, L"Shape", f.notchIsland ? L"Floating Dynamic Island pill" : L"Fused to the top edge", L"Notch", L"Island", f.notchIsland ? 1 : 0);
                seg(1, L"Width", L"Currently " + std::to_wstring(f.notchWidthPct) + L"%  (100 - 130)", L"\u2212", L"+", -1);
            } else if (f.settingsPage == (int)pull::SettingsPage::MissionControl) {
            const pull::Box card = pull::mcCardBox(bx, by);
            brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.055f * ca));                      // the grouped card behind both rows
            rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(card.l, card.t, card.r, card.b), 14.0f, 14.0f), brush_.Get());
            for (int i = 1; i < pull::MC_ROWS; ++i) {                                    // hairlines between the rows
                const pull::Box sep = pull::mcRowBox(bx, by, i);
                brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.08f * ca));
                rt_->FillRectangle(D2D1::RectF(sep.l + 16.0f, sep.t, sep.r - 16.0f, sep.t + 1.0f), brush_.Get());
            }

            // row 1: the master switch
            {
                const pull::Box row = pull::mcRowBox(bx, by, (int)pull::McRow::Enable);
                const pull::Box sw  = pull::settingsSwitchBox(bx, by);
                leftText(L"Enable Mission Control", fontSegoeSemibold_.Get(), row.l + 16.0f, row.t + 7.0f,  sw.l - 10.0f, row.t + 29.0f, ca * 0.95f);
                leftText(L"Tray icon, shortcut, gestures", fontSegoe_.Get(),  row.l + 16.0f, row.t + 29.0f, sw.l - 10.0f, row.t + 51.0f, ca * 0.45f);

                // the switch: track warms from grey to green, the knob slides (it may overshoot a hair with the spring)
                const float on = f.mcSwitch;
                const float m = clamp01(on);
                const float th = sw.b - sw.t;
                brush_->SetColor(D2D1::ColorF(lerpf(0.30f, 0.20f, m), lerpf(0.30f, 0.78f, m), lerpf(0.33f, 0.35f, m), ca));
                rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(sw.l, sw.t, sw.r, sw.b), th / 2, th / 2), brush_.Get());
                const float kr = th / 2 - 2.5f;
                const float kx = lerpf(sw.l + th / 2, sw.r - th / 2, on);
                const float ky = (sw.t + sw.b) / 2;
                brush_->SetColor(D2D1::ColorF(0, 0, 0, 0.25f * ca));                   // knob shadow
                rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(kx, ky + 1.2f), kr, kr), brush_.Get());
                brush_->SetColor(D2D1::ColorF(1, 1, 1, ca));
                rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(kx, ky), kr, kr), brush_.Get());
            }

            // row 2: the shortcut -- label, a key-cap with the current combination, and a Change / Cancel button
            {
                const pull::Box row = pull::mcRowBox(bx, by, (int)pull::McRow::Hotkey);
                const pull::Box pill = pull::hotkeyPillBox(bx, by), btn = pull::hotkeyButtonBox(bx, by);
                const bool enabledNow = f.mcSwitch > 0.5f;
                const float rowA = ca * (enabledNow ? 1.0f : 0.5f);                    // dimmed while Mission Control is off
                leftText(L"Keyboard shortcut", fontSegoeSemibold_.Get(), row.l + 16.0f, row.t + 7.0f, pill.l - 10.0f, row.t + 29.0f, rowA * 0.95f);
                const wchar_t* sub = f.hkCapturing ? L"Press a shortcut\u2026" : (!f.hkNote.empty() ? f.hkNote.c_str() : L"Show or hide");
                leftText(sub, fontSegoe_.Get(), row.l + 16.0f, row.t + 29.0f, pill.l - 10.0f, row.t + 51.0f, rowA * (f.hkNote.empty() || f.hkCapturing ? 0.45f : 0.8f));

                // key-cap
                brush_->SetColor(D2D1::ColorF(0, 0, 0, 0.35f * rowA));
                rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(pill.l, pill.t, pill.r, pill.b), 8.0f, 8.0f), brush_.Get());
                brush_->SetColor(D2D1::ColorF(1, 1, 1, (f.hkCapturing ? 0.55f : 0.14f) * rowA));
                rt_->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(pill.l + 0.5f, pill.t + 0.5f, pill.r - 0.5f, pill.b - 0.5f), 8.0f, 8.0f), brush_.Get(), 1.0f);
                const std::wstring keyText = f.hkCapturing ? std::wstring(L"Press keys\u2026") : f.hkText;
                centred(keyText, fontSegoe_.Get(), (pill.l + pill.r) / 2, pill.t + 2.5f, pill.r - pill.l - 8.0f, pill.b - pill.t - 3.0f, rowA * (f.hkCapturing ? 0.6f : 0.95f));

                // button
                brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.10f * rowA));
                rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(btn.l, btn.t, btn.r, btn.b), 8.0f, 8.0f), brush_.Get());
                centred(f.hkCapturing ? L"Cancel" : L"Change", fontSegoe_.Get(), (btn.l + btn.r) / 2, btn.t + 2.5f, btn.r - btn.l, btn.b - btn.t - 3.0f, rowA * 0.95f);
            }
            // rows 3 and 4: Mission Control's own two options, as two-way segmented controls (they used to live in a gear panel in
            // Mission Control itself). Dimmed, like the shortcut, while Mission Control is off.
            {
                const float rowA = ca * (f.mcSwitch > 0.5f ? 1.0f : 0.5f);
                auto segRow = [&](int rowIdx, const wchar_t* label, const wchar_t* hint, const wchar_t* l0, const wchar_t* l1, int selected) {
                    const pull::Box row = pull::mcRowBox(bx, by, rowIdx);
                    const pull::Box s0 = pull::segmentBox(bx, by, rowIdx, 0), s1 = pull::segmentBox(bx, by, rowIdx, 1);
                    leftText(label, fontSegoeSemibold_.Get(), row.l + 16.0f, row.t + 7.0f,  s0.l - 10.0f, row.t + 29.0f, rowA * 0.95f);
                    leftText(hint,  fontSegoe_.Get(),         row.l + 16.0f, row.t + 29.0f, s0.l - 10.0f, row.t + 51.0f, rowA * 0.45f);
                    brush_->SetColor(D2D1::ColorF(0, 0, 0, 0.35f * rowA));                  // the trough
                    rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(s0.l, s0.t, s1.r, s1.b), 8.0f, 8.0f), brush_.Get());
                    const pull::Box sel = selected == 0 ? s0 : s1;                          // the chosen half, lifted
                    brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.20f * rowA));
                    rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(sel.l + 2.0f, sel.t + 2.0f, sel.r - 2.0f, sel.b - 2.0f), 6.5f, 6.5f), brush_.Get());
                    centred(l0, fontSegoe_.Get(), (s0.l + s0.r) / 2, s0.t + 2.5f, s0.r - s0.l, s0.b - s0.t - 3.0f, rowA * (selected == 0 ? 0.95f : 0.55f));
                    centred(l1, fontSegoe_.Get(), (s1.l + s1.r) / 2, s1.t + 2.5f, s1.r - s1.l, s1.b - s1.t - 3.0f, rowA * (selected == 1 ? 0.95f : 0.55f));
                };
                segRow((int)pull::McRow::Windows, L"Which windows",
                       f.mcWinVisible ? L"Minimised windows left out" : L"Minimised windows included",
                       L"Visible", L"All", f.mcWinVisible ? 0 : 1);
                segRow((int)pull::McRow::Screens, L"Which screens",
                       f.monitors <= 1 ? L"Only one monitor detected" : L"Quick restart when changed",
                       L"All", L"Main only", f.mcScreenMain ? 1 : 0);
            }
            } else if (f.settingsPage == (int)pull::SettingsPage::Handoff) {
                // ---- the Handoff page: pinch switch + preview, and the optional NFC-tag guide --------------------------------------
                auto fillCard = [&](const pull::Box& c2) {
                    brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.055f * ca));
                    rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(c2.l, c2.t, c2.r, c2.b), 14.0f, 14.0f), brush_.Get());
                };
                auto button = [&](const pull::Box& b2, const wchar_t* text, bool primary) {
                    if (primary) brush_->SetColor(D2D1::ColorF(0.04f, 0.52f, 1.0f, 0.95f * ca));
                    else         brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.10f * ca));
                    rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(b2.l, b2.t, b2.r, b2.b), 8.0f, 8.0f), brush_.Get());
                    centred(text, fontSegoe_.Get(), (b2.l + b2.r) / 2, b2.t + 2.5f, b2.r - b2.l, b2.b - b2.t - 3.0f, ca * 0.95f);
                };
                if (f.hoStep == 0) {
                    const pull::Box card = pull::hoCardBox(bx, by);
                    fillCard(card);
                    { const pull::Box sep = pull::hoRowBox(bx, by, 1);
                      brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.08f * ca));
                      rt_->FillRectangle(D2D1::RectF(sep.l + 16.0f, sep.t, sep.r - 16.0f, sep.t + 1.0f), brush_.Get()); }
                    {   // row 1: the switch
                        const pull::Box row = pull::hoRowBox(bx, by, 0), sw = pull::hoSwitchBox(bx, by);
                        leftText(L"Screen pinch", fontSegoeSemibold_.Get(), row.l + 16.0f, row.t + 5.0f,  sw.l - 10.0f, row.t + 27.0f, ca * 0.95f);
                        leftText(L"The whole screen pinches in, then springs back", fontSegoe_.Get(), row.l + 16.0f, row.t + 27.0f, sw.l - 10.0f, row.t + 50.0f, ca * 0.45f);
                        const float on = f.hoPinch, m = clamp01(on), th = sw.b - sw.t;
                        brush_->SetColor(D2D1::ColorF(lerpf(0.30f, 0.20f, m), lerpf(0.30f, 0.78f, m), lerpf(0.33f, 0.35f, m), ca));
                        rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(sw.l, sw.t, sw.r, sw.b), th / 2, th / 2), brush_.Get());
                        const float kr = th / 2 - 2.5f, kx = lerpf(sw.l + th / 2, sw.r - th / 2, on), ky = (sw.t + sw.b) / 2;
                        brush_->SetColor(D2D1::ColorF(0, 0, 0, 0.25f * ca));
                        rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(kx, ky + 1.2f), kr, kr), brush_.Get());
                        brush_->SetColor(D2D1::ColorF(1, 1, 1, ca));
                        rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(kx, ky), kr, kr), brush_.Get());
                    }
                    {   // row 2: preview
                        const pull::Box row = pull::hoRowBox(bx, by, 1), pv = pull::hoPreviewBox(bx, by);
                        leftText(L"Preview", fontSegoeSemibold_.Get(), row.l + 16.0f, row.t + 5.0f,  pv.l - 10.0f, row.t + 27.0f, ca * 0.95f);
                        leftText(L"Play it as if an iPhone had just connected", fontSegoe_.Get(), row.l + 16.0f, row.t + 27.0f, pv.l - 10.0f, row.t + 50.0f, ca * 0.45f);
                        button(pv, L"Play", false);
                    }
                    {   // the NFC card
                        const pull::Box pr = pull::hoPromoBox(bx, by), st = pull::hoStartBox(bx, by);
                        fillCard(pr);
                        leftText(L"Hand off with an NFC tag", fontSegoeSemibold_.Get(), pr.l + 16.0f, pr.t + 10.0f, pr.r - 16.0f, pr.t + 32.0f, ca * 0.95f);
                        leftText(L"Tap your iPhone on a tag instead of opening AirPlay. Notch walks you through it, step by step.",
                                 fontSegoe_.Get(), pr.l + 16.0f, pr.t + 34.0f, pr.r - 16.0f, st.t - 4.0f, ca * 0.55f);
                        button(st, L"Set up\u2026", true);
                    }
                } else {
                    const pull::Box wz = pull::hoWizBox(bx, by), qb = pull::hoArtBox(bx, by);
                    fillCard(wz);
                    static const wchar_t* titles[pull::HO_STEPS] = { L"Start the automation", L"Add the AirPlay action", L"Tap the tag" };
                    const int st = std::clamp(f.hoStep, 1, pull::HO_STEPS);
                    const std::wstring nm = f.hoName.empty() ? std::wstring(L"Notch") : f.hoName;
                    leftText((std::to_wstring(st) + L" of " + std::to_wstring(pull::HO_STEPS)).c_str(), fontSegoe_.Get(), wz.l + 16.0f, wz.t + 10.0f, wz.l + 120.0f, wz.t + 32.0f, ca * 0.4f);
                    leftText(titles[st - 1], fontSegoeSemibold_.Get(), wz.l + 56.0f, wz.t + 10.0f, wz.r - 16.0f, wz.t + 32.0f, ca * 0.95f);
                    std::wstring body;
                    if (st == 1)      body = L"On your iPhone open Shortcuts > Automation > + > NFC. Tap Scan, hold the phone on your tag and name it. Then tap Next > Create New Shortcut.";
                    else if (st == 2) body = L"This is the part that does the handoff. Add Action > Set Playback Destination, tap its blue Device and pick \u201C" + nm + L"\u201D. Then add Play/Pause and set it to Play. Next > turn on Run Immediately.";
                    else              body = L"Start music on the iPhone, then hold it on the tag. Notch must be running on this PC, on the same Wi-Fi as the phone.";
                    const float bodyBottom = (st == 3) ? wz.b - 78.0f : wz.b - 52.0f;
                    leftText(body.c_str(), fontSegoe_.Get(), wz.l + 16.0f, wz.t + 44.0f, qb.l - 14.0f, bodyBottom, ca * 0.62f);
                    if (st == 3) {   // live status: it turns green when an iPhone connects over AirPlay
                        const float sy = wz.b - 66.0f;
                        brush_->SetColor(f.hoConnected ? D2D1::ColorF(0.20f, 0.78f, 0.35f, ca) : D2D1::ColorF(1.0f, 0.72f, 0.20f, 0.9f * ca));
                        rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(wz.l + 24.0f, sy + 10.0f), 5.0f, 5.0f), brush_.Get());
                        leftText(f.hoConnected ? L"iPhone connected" : L"Waiting for your iPhone\u2026", fontSegoeSemibold_.Get(), wz.l + 38.0f, sy, qb.l - 10.0f, sy + 22.0f, ca * (f.hoConnected ? 0.95f : 0.6f));
                    }
                    brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.05f * ca));                                   // the picture panel
                    rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(qb.l, qb.t, qb.r, qb.b), 10.0f, 10.0f), brush_.Get());
                    if (st == 2) {   // the two actions as the Shortcuts app shows them
                        auto block = [&](float top, const wchar_t* what, const wchar_t* value) {
                            const D2D1_RECT_F r2 = D2D1::RectF(qb.l + 10.0f, top, qb.r - 10.0f, top + 66.0f);
                            brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.10f * ca));
                            rt_->FillRoundedRectangle(D2D1::RoundedRect(r2, 10.0f, 10.0f), brush_.Get());
                            leftText(what, fontSegoe_.Get(), r2.left + 10.0f, r2.top + 6.0f, r2.right - 6.0f, r2.top + 40.0f, ca * 0.85f);
                            const D2D1_RECT_F pill = D2D1::RectF(r2.left + 10.0f, r2.bottom - 26.0f, r2.left + 10.0f + 92.0f, r2.bottom - 8.0f);
                            brush_->SetColor(D2D1::ColorF(0.04f, 0.52f, 1.0f, 0.9f * ca));
                            rt_->FillRoundedRectangle(D2D1::RoundedRect(pill, 9.0f, 9.0f), brush_.Get());
                            centred(value, fontSegoe_.Get(), (pill.left + pill.right) / 2, pill.top - 1.5f, 92.0f, 20.0f, ca);
                        };
                        block(qb.t + 10.0f, L"Set Playback Destination", nm.c_str());
                        block(qb.t + 10.0f + 66.0f + 8.0f, L"Play/Pause", L"Play");
                    } else {         // three rings, like the NFC mark
                        const float ccx = (qb.l + qb.r) / 2, ccy = (qb.t + qb.b) / 2;
                        for (int k = 0; k < 3; ++k) {
                            brush_->SetColor(D2D1::ColorF(0.30f, 0.85f, 0.45f, (0.9f - 0.25f * k) * ca));
                            rt_->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(ccx, ccy), 18.0f + 20.0f * k, 18.0f + 20.0f * k), brush_.Get(), 3.0f, roundJoinStyle_.Get());
                        }
                        brush_->SetColor(D2D1::ColorF(0.30f, 0.85f, 0.45f, ca));
                        rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(ccx, ccy), 6.0f, 6.0f), brush_.Get());
                    }
                    button(pull::hoBackBox(bx, by), st == 1 ? L"Cancel" : L"Back", false);
                    button(pull::hoNextBox(bx, by), st == pull::HO_STEPS ? L"Done" : L"Next", true);
                }
            } else if (f.settingsPage == (int)pull::SettingsPage::Developer) {
                // ---- Developer: Claude as the assistant's backend (a hidden browser signed in to claude.ai) --------------------------
                const pull::Box card = pull::devCardBox(bx, by);
                brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.055f * ca));
                rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(card.l, card.t, card.r, card.b), 14.0f, 14.0f), brush_.Get());
                for (int i = 1; i < pull::DEV_ROWS; ++i) {
                    const pull::Box sep = pull::devRowBox(bx, by, i);
                    brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.08f * ca));
                    rt_->FillRectangle(D2D1::RectF(sep.l + 16.0f, sep.t, sep.r - 16.0f, sep.t + 1.0f), brush_.Get());
                }
                auto title = [&](const pull::Box& row, float rightLimit, const wchar_t* t, const std::wstring& sub, float subA, float rowA) {
                    leftText(t, fontSegoeSemibold_.Get(), row.l + 16.0f, row.t + 8.0f,  rightLimit, row.t + 30.0f, rowA * 0.95f);
                    leftText(sub.c_str(), fontSegoe_.Get(), row.l + 16.0f, row.t + 30.0f, rightLimit, row.t + 52.0f, rowA * subA);
                };
                auto drawSwitch = [&](const pull::Box& sw, float on, float rowA) {      // the same switch as on the General page
                    const float m = clamp01(on), th = sw.b - sw.t;
                    brush_->SetColor(D2D1::ColorF(lerpf(0.30f, 0.20f, m), lerpf(0.30f, 0.78f, m), lerpf(0.33f, 0.35f, m), rowA));
                    rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(sw.l, sw.t, sw.r, sw.b), th / 2, th / 2), brush_.Get());
                    const float kr = th / 2 - 2.5f, kx = lerpf(sw.l + th / 2, sw.r - th / 2, on), ky = (sw.t + sw.b) / 2;
                    brush_->SetColor(D2D1::ColorF(0, 0, 0, 0.25f * rowA));
                    rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(kx, ky + 1.2f), kr, kr), brush_.Get());
                    brush_->SetColor(D2D1::ColorF(1, 1, 1, rowA));
                    rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(kx, ky), kr, kr), brush_.Get());
                };
                const float usable = f.claudeUsable ? 1.0f : 0.5f;                   // everything dims when the backend cannot run at all
                {   // row 0: use Claude for what the local assistant does not understand
                    const pull::Box row = pull::devRowBox(bx, by, (int)pull::DevRow::Backend), sw = pull::devSwitchBox(bx, by, (int)pull::DevRow::Backend);
                    title(row, sw.l - 10.0f, L"Claude backend", L"Fallback for what Notch can't do", 0.45f, ca * usable);
                    drawSwitch(sw, f.devSwitch[0], ca * usable);
                }
                {   // row 1: the account, and the button that links / unlinks it
                    const pull::Box row = pull::devRowBox(bx, by, (int)pull::DevRow::Account), btn = pull::devButtonBox(bx, by);
                    title(row, btn.l - 10.0f, L"Claude account", f.claudeInfo, 0.45f, ca);
                    if (!f.claudeButton.empty()) {
                        brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.10f * ca * usable));
                        rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(btn.l, btn.t, btn.r, btn.b), 8.0f, 8.0f), brush_.Get());
                        centred(f.claudeButton, fontSegoe_.Get(), (btn.l + btn.r) / 2, btn.t + 2.5f, btn.r - btn.l, btn.b - btn.t - 3.0f, ca * usable * 0.95f);
                    }
                }
                {   // row 2: one conversation, or a fresh one per request
                    const pull::Box row = pull::devRowBox(bx, by, (int)pull::DevRow::Remember), sw = pull::devSwitchBox(bx, by, (int)pull::DevRow::Remember);
                    title(row, sw.l - 10.0f, L"Remember conversation", L"Keep one chat going", 0.45f, ca * usable);
                    drawSwitch(sw, f.devSwitch[1], ca * usable);
                }
                const pull::Box nb = pull::devNoteBox(bx, by);
                leftText(f.claudeNote.c_str(), fontSegoe_.Get(), nb.l, nb.t, nb.r, nb.b, ca * 0.38f);
            } else {
                // ---- the Tray page ----------------------------------------------------------------------------------------
                const pull::Box card = pull::trayCardBox(bx, by);
                brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.055f * ca));
                rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(card.l, card.t, card.r, card.b), 14.0f, 14.0f), brush_.Get());
                for (int i = 1; i < pull::TRAY_ROWS; ++i) {
                    const pull::Box sep = pull::trayRowBox(bx, by, i);
                    brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.08f * ca));
                    rt_->FillRectangle(D2D1::RectF(sep.l + 16.0f, sep.t, sep.r - 16.0f, sep.t + 1.0f), brush_.Get());
                }
                auto elide = [](const std::wstring& t, size_t maxc) -> std::wstring {   // keeps the start and the end of a long path
                    if (t.size() <= maxc || maxc < 8) return t;
                    const size_t tail = maxc - 5;
                    return t.substr(0, 3) + L"\u2026" + t.substr(t.size() - tail);
                };
                auto label = [&](const pull::Box& row, float rightLimit, const wchar_t* title, const std::wstring& sub, float subA, float rowA) {
                    leftText(title, fontSegoeSemibold_.Get(), row.l + 16.0f, row.t + 5.0f,  rightLimit, row.t + 26.0f, rowA * 0.95f);
                    leftText(sub.c_str(), fontSegoe_.Get(),   row.l + 16.0f, row.t + 26.0f, rightLimit, row.t + 48.0f, rowA * subA);
                };
                auto button = [&](const pull::Box& b2, const wchar_t* text, float rowA) {
                    brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.10f * rowA));
                    rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(b2.l, b2.t, b2.r, b2.b), 8.0f, 8.0f), brush_.Get());
                    centred(text, fontSegoe_.Get(), (b2.l + b2.r) / 2, b2.t + 2.5f, b2.r - b2.l, b2.b - b2.t - 3.0f, rowA * 0.95f);
                };
                auto field = [&](const pull::Box& b2, const std::wstring& text, const wchar_t* hint, bool focused, float rowA) {
                    brush_->SetColor(D2D1::ColorF(0, 0, 0, 0.35f * rowA));
                    rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(b2.l, b2.t, b2.r, b2.b), 8.0f, 8.0f), brush_.Get());
                    brush_->SetColor(D2D1::ColorF(1, 1, 1, (focused ? 0.55f : 0.14f) * rowA));
                    rt_->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(b2.l + 0.5f, b2.t + 0.5f, b2.r - 0.5f, b2.b - 0.5f), 8.0f, 8.0f), brush_.Get(), 1.0f);
                    if (text.empty() && !focused) leftText(hint, fontSegoe_.Get(), b2.l + 10.0f, b2.t + 2.5f, b2.r - 6.0f, b2.b, rowA * 0.28f);
                    else leftText((text + (focused ? L"|" : L"")).c_str(), fontSegoe_.Get(), b2.l + 10.0f, b2.t + 2.5f, b2.r - 6.0f, b2.b, rowA * 0.95f);
                };

                // row 1: where the tray's files live
                {
                    const pull::Box row = pull::trayRowBox(bx, by, (int)pull::TrayRow::Folder);
                    const pull::Box op = pull::trayOpenBox(bx, by), ch = pull::trayChangeBox(bx, by);
                    const bool note = !f.trayNote.empty();
                    label(row, op.l - 10.0f, L"Tray folder", note ? f.trayNote : elide(f.trayDir, 36), note ? 0.8f : 0.45f, 1.0f);
                    button(op, L"Open", 1.0f);
                    button(ch, L"Change", 1.0f);
                }
                // row 2: shortcut that opens / closes the tray
                {
                    const pull::Box row = pull::trayRowBox(bx, by, (int)pull::TrayRow::Hotkey);
                    const pull::Box pill = pull::trayHotkeyPillBox(bx, by), btn = pull::trayHotkeyButtonBox(bx, by);
                    const std::wstring sub = f.trayHkCapturing ? std::wstring(L"Press a shortcut\u2026") : (!f.hkNote.empty() ? f.hkNote : std::wstring(L"Open or close the tray"));
                    label(row, pill.l - 10.0f, L"Tray shortcut", sub, (f.trayHkCapturing || f.hkNote.empty()) ? 0.45f : 0.8f, 1.0f);
                    brush_->SetColor(D2D1::ColorF(0, 0, 0, 0.35f * ca));
                    rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(pill.l, pill.t, pill.r, pill.b), 8.0f, 8.0f), brush_.Get());
                    brush_->SetColor(D2D1::ColorF(1, 1, 1, (f.trayHkCapturing ? 0.55f : 0.14f) * ca));
                    rt_->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(pill.l + 0.5f, pill.t + 0.5f, pill.r - 0.5f, pill.b - 0.5f), 8.0f, 8.0f), brush_.Get(), 1.0f);
                    centred(f.trayHkCapturing ? std::wstring(L"Press keys\u2026") : f.trayHkText, fontSegoe_.Get(), (pill.l + pill.r) / 2, pill.t + 2.5f, pill.r - pill.l - 8.0f, pill.b - pill.t - 3.0f, ca * (f.trayHkCapturing ? 0.6f : 0.95f));
                    button(btn, f.trayHkCapturing ? L"Cancel" : L"Change", 1.0f);
                }
                // row 3: share this tray with other PCs
                {
                    const pull::Box row = pull::trayRowBox(bx, by, (int)pull::TrayRow::Share);
                    const pull::Box sw = pull::trayShareSwitchBox(bx, by);
                    const float rowA = f.connected ? 0.5f : 1.0f;                           // can't share while using someone else's tray
                    label(row, sw.l - 10.0f, L"Share this tray", f.shareInfo.empty() ? std::wstring(L"Let other PCs on your network use it") : f.shareInfo,
                          f.shareInfo.empty() ? 0.45f : 0.8f, rowA);
                    const float on = f.shareSwitch, m = clamp01(on), th = sw.b - sw.t;
                    brush_->SetColor(D2D1::ColorF(lerpf(0.30f, 0.20f, m), lerpf(0.30f, 0.78f, m), lerpf(0.33f, 0.35f, m), ca * rowA));
                    rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(sw.l, sw.t, sw.r, sw.b), th / 2, th / 2), brush_.Get());
                    const float kr = th / 2 - 2.5f, kx = lerpf(sw.l + th / 2, sw.r - th / 2, on), ky = (sw.t + sw.b) / 2;
                    brush_->SetColor(D2D1::ColorF(0, 0, 0, 0.25f * ca * rowA));
                    rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(kx, ky + 1.2f), kr, kr), brush_.Get());
                    brush_->SetColor(D2D1::ColorF(1, 1, 1, ca * rowA));
                    rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(kx, ky), kr, kr), brush_.Get());
                }
                // row 4: the other PC's address
                {
                    const pull::Box row = pull::trayRowBox(bx, by, (int)pull::TrayRow::Address);
                    const pull::Box fld = pull::trayAddressFieldBox(bx, by);
                    const bool bad = !f.connStatus.empty() && !f.connected;
                    label(row, fld.l - 10.0f, L"Connect to another tray", f.connStatus.empty() ? std::wstring(L"Address shown on the other PC") : f.connStatus,
                          f.connStatus.empty() ? 0.45f : (bad ? 0.8f : 0.6f), 1.0f);
                    field(fld, f.ipText, L"192.168.1.20", f.fieldFocus == 1, ca);
                }
                // row 5: its code + the connect button
                {
                    const pull::Box row = pull::trayRowBox(bx, by, (int)pull::TrayRow::Code);
                    const pull::Box fld = pull::trayCodeFieldBox(bx, by), btn = pull::trayConnectBox(bx, by);
                    label(row, fld.l - 10.0f, L"Code", L"6 digits, next to it", 0.45f, 1.0f);
                    field(fld, f.codeText, L"000000", f.fieldFocus == 2, ca);
                    button(btn, f.connected ? L"Disconnect" : L"Connect", 1.0f);
                }
            }
            if (f.hkCapturing || f.trayHkCapturing)
                centred(L"Press the new shortcut \u00b7 Esc to cancel", fontSegoe_.Get(), bx, b - 34.0f, w - 40.0f, 24.0f, ca * 0.6f);
            else if (f.fieldFocus != 0)
                centred(L"Type it \u00b7 Enter to connect \u00b7 Esc to stop", fontSegoe_.Get(), bx, b - 34.0f, w - 40.0f, 24.0f, ca * 0.6f);
            else
                centred(L"Drag anywhere to move it", fontSegoe_.Get(), bx, b - 34.0f, w - 40.0f, 24.0f, ca * 0.3f);
        } else {
            drawPullIcon(f.bubbleTile, bx, tp + 84.0f, 46.0f, ca);
            centred(pull::tileName(f.bubbleTile), fontSegoeSemibold_.Get(), bx, tp + 132.0f, w - 40.0f, 26.0f, ca);
            centred(L"Placeholder \u2014 this is where it will live", fontSegoe_.Get(), bx, tp + 160.0f, w - 40.0f, 24.0f, ca * 0.5f);
        }
        if (f.bubbleTile != (int)pull::Tile::Settings)
            centred(L"Esc or click outside to close", fontSegoe_.Get(), bx, b - 34.0f, w - 40.0f, 24.0f, ca * 0.3f);

        if (balloonClipped) { rt_->SetTransform(D2D1::Matrix3x2F::Identity()); rt_->PopLayer(); }
    }
}
