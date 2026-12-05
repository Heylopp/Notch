#pragma once
// AssistantOrb.h -- the assistant's mark, drawn with Direct2D. Used by the chat window (Terminal.cpp) and by the notch's own pill
// (Renderer.cpp), so it is the very same orb in both places.
//
// FLAT: an indigo -> violet disc, a few soft blobs of colour drifting round inside it (like Siri's swirl), a hairline at the edge.
// No highlight, no bevel, no shadow -- it must not read as a 3-D ball.
#include <d2d1.h>
#include <d2d1helper.h>
#include <wrl/client.h>
#include <cmath>

namespace assistant_orb {

// `layer` is created on first use and kept by the caller (one per render target).
inline void draw(ID2D1Factory* f, ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, Microsoft::WRL::ComPtr<ID2D1Layer>& layer,
                 float cx, float cy, float r, double time, float alpha) {
    using Microsoft::WRL::ComPtr;
    if (!f || !rt || !br || alpha < 0.01f || r < 1.0f) return;
    ComPtr<ID2D1EllipseGeometry> eg;
    if (FAILED(f->CreateEllipseGeometry(D2D1::Ellipse(D2D1::Point2F(cx, cy), r, r), eg.GetAddressOf()))) return;
    if (!layer && FAILED(rt->CreateLayer(nullptr, layer.GetAddressOf()))) return;
    rt->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), eg.Get(), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::IdentityMatrix(), alpha), layer.Get());
    {
        D2D1_GRADIENT_STOP gs[2] = { { 0.0f, D2D1::ColorF(0.357f, 0.235f, 0.941f, 1) }, { 1.0f, D2D1::ColorF(0.690f, 0.298f, 1.0f, 1) } };
        ComPtr<ID2D1GradientStopCollection> sc; ComPtr<ID2D1LinearGradientBrush> lb;
        rt->CreateGradientStopCollection(gs, 2, sc.GetAddressOf());
        if (sc) rt->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(D2D1::Point2F(cx - r, cy - r), D2D1::Point2F(cx + r, cy + r)), sc.Get(), lb.GetAddressOf());
        if (lb) rt->FillRectangle(D2D1::RectF(cx - r, cy - r, cx + r, cy + r), lb.Get());
    }
    struct Blob { float cr, cg, cb, sp, ph, orbit, size; };
    static const Blob blobs[4] = {
        { 1.000f, 0.373f, 0.784f, 0.90f, 0.0f, 0.55f, 0.78f },     // pink
        { 0.216f, 0.784f, 1.000f, 1.30f, 2.1f, 0.50f, 0.75f },     // cyan
        { 0.478f, 0.420f, 1.000f, 0.70f, 4.0f, 0.40f, 0.88f },     // periwinkle
        { 1.000f, 0.702f, 0.420f, 1.10f, 5.2f, 0.62f, 0.52f },     // warm amber, small
    };
    const int n = r < 10.0f ? 3 : 4;
    for (int i = 0; i < n; ++i) {
        const Blob& b = blobs[i];
        const float x = cx + std::cos((float)time * b.sp + b.ph) * r * b.orbit, y = cy + std::sin((float)time * b.sp * 0.9f + b.ph * 1.3f) * r * b.orbit;
        D2D1_GRADIENT_STOP gs[2] = { { 0.0f, D2D1::ColorF(b.cr, b.cg, b.cb, 0.90f) }, { 1.0f, D2D1::ColorF(b.cr, b.cg, b.cb, 0.0f) } };
        ComPtr<ID2D1GradientStopCollection> sc; ComPtr<ID2D1RadialGradientBrush> rb;
        rt->CreateGradientStopCollection(gs, 2, sc.GetAddressOf());
        if (sc) rt->CreateRadialGradientBrush(D2D1::RadialGradientBrushProperties(D2D1::Point2F(x, y), D2D1::Point2F(0, 0), r * b.size * 1.25f, r * b.size * 1.25f), sc.Get(), rb.GetAddressOf());
        if (rb) rt->FillRectangle(D2D1::RectF(cx - r, cy - r, cx + r, cy + r), rb.Get());
    }
    rt->PopLayer();
    br->SetColor(D2D1::ColorF(1, 1, 1, 0.30f * alpha));
    rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), r - 0.5f, r - 0.5f), br, 1.0f);
}

} // namespace assistant_orb
