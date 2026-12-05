#pragma once
// PullIcon.h -- draws the tile glyphs (see PullIconTex.h). Shared by every surface that shows one: the selector circle and the
// Settings popup (Renderer), the Apps and Spaces windows. Each owns an IconSet: bitmaps belong to one render target.
#include <d2d1.h>
#include <d2d1helper.h>
#include <wrl/client.h>
#include "PullIconTex.h"

namespace pullicon {

class IconSet {
public:
    // The bitmap for `tile` on render target `rt` (made on first use; remade if the render target was replaced).
    ID2D1Bitmap* get(ID2D1RenderTarget* rt, int tile) {
        if (!rt || tile < 0 || tile > 3) return nullptr;
        if (rt != owner_) { reset(); owner_ = rt; }
        if (!bmp_[tile]) {
            const auto& px = tilePixels(tile);
            const D2D1_BITMAP_PROPERTIES props = D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
            rt->CreateBitmap(D2D1::SizeU(TEX, TEX), px.data(), TEX * 4, props, bmp_[tile].GetAddressOf());
        }
        return bmp_[tile].Get();
    }
    void reset() { for (auto& b : bmp_) b.Reset(); owner_ = nullptr; }
private:
    ID2D1RenderTarget* owner_ = nullptr;
    Microsoft::WRL::ComPtr<ID2D1Bitmap> bmp_[4];
};

// The glyph of `tile`, centred on (cx, cy), drawn so its unit circle has radius R, at opacity a.
// lit: 0 = resting (quiet), 1 = selected (lifted into glass). The gear turns a little as it comes into focus.
inline void drawTileIcon(ID2D1RenderTarget* rt, IconSet& set, int tile, float cx, float cy, float R, float a, float lit = 1.0f) {
    if (a < 0.01f || R < 1.5f) return;
    ID2D1Bitmap* bmp = set.get(rt, tile);
    if (!bmp) return;
    D2D1_MATRIX_3X2_F old; rt->GetTransform(&old);
    if (tile == 0) {                                                   // 8 identical teeth: any multiple of 45 deg is the same picture
        const float turn = (1.0f - std::min(std::max(lit, 0.0f), 1.0f)) * -45.0f;
        rt->SetTransform(D2D1::Matrix3x2F::Rotation(turn, D2D1::Point2F(cx, cy)) * old);
    }
    rt->DrawBitmap(bmp, D2D1::RectF(cx - R, cy - R, cx + R, cy + R), a, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    rt->SetTransform(old);
}

// ---- the glass ------------------------------------------------------------------------------------------------------------
// Apple's Liquid Glass shows itself through its EDGES: a fine specular line that is brightest toward the light and where the light
// leaves the glass, with a faint halo, and (when it is the active control) a glow that comes from within. No dome, no gradients.

// The glow from within a lens of radius R at (cx, cy): the selected control "illuminates". a = 0 (resting) .. 1 (selected).
inline void drawGlassGlow(ID2D1RenderTarget* rt, float cx, float cy, float R, float a) {
    if (!rt || a < 0.01f || R < 2.0f) return;
    const D2D1_GRADIENT_STOP st[3] = { { 0.0f, D2D1::ColorF(1, 1, 1, 0.20f) }, { 0.65f, D2D1::ColorF(1, 1, 1, 0.05f) }, { 1.0f, D2D1::ColorF(1, 1, 1, 0.0f) } };
    Microsoft::WRL::ComPtr<ID2D1GradientStopCollection> sc;
    Microsoft::WRL::ComPtr<ID2D1RadialGradientBrush> rb;
    if (FAILED(rt->CreateGradientStopCollection(st, 3, sc.GetAddressOf()))) return;
    if (FAILED(rt->CreateRadialGradientBrush(D2D1::RadialGradientBrushProperties(D2D1::Point2F(cx, cy), D2D1::Point2F(-0.22f * R, -0.30f * R), R * 1.25f, R * 1.25f),
                                             sc.Get(), rb.GetAddressOf()))) return;
    rb->SetOpacity(a);
    rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), R, R), rb.Get());
}

// The specular rim along a shape: `g` (any geometry; its bounds are l,t,r,b), or the circle inscribed in l,t,r,b when g is null.
// Brightest at the top-left, a second, softer bright at the bottom-right, almost nothing between. a scales all of it.
inline void drawGlassRim(ID2D1RenderTarget* rt, float l, float t, float r, float b, ID2D1Geometry* g, float a, float width = 1.3f) {
    if (!rt || a < 0.01f) return;
    const D2D1_GRADIENT_STOP st[4] = { { 0.00f, D2D1::ColorF(1, 1, 1, 0.90f) }, { 0.28f, D2D1::ColorF(1, 1, 1, 0.12f) },
                                       { 0.62f, D2D1::ColorF(1, 1, 1, 0.07f) }, { 1.00f, D2D1::ColorF(1, 1, 1, 0.60f) } };
    Microsoft::WRL::ComPtr<ID2D1GradientStopCollection> sc;
    Microsoft::WRL::ComPtr<ID2D1LinearGradientBrush> lb;
    if (FAILED(rt->CreateGradientStopCollection(st, 4, sc.GetAddressOf()))) return;
    if (FAILED(rt->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(D2D1::Point2F(l, t), D2D1::Point2F(r, b)), sc.Get(), lb.GetAddressOf()))) return;
    const D2D1_ELLIPSE e = D2D1::Ellipse(D2D1::Point2F((l + r) / 2, (t + b) / 2), (r - l) / 2, (b - t) / 2);
    lb->SetOpacity(a * 0.20f);                                   // a faint halo first: the glass has thickness ...
    if (g) rt->DrawGeometry(g, lb.Get(), width + 2.4f); else rt->DrawEllipse(e, lb.Get(), width + 2.4f);
    lb->SetOpacity(a);                                           // ... then the fine specular line itself
    if (g) rt->DrawGeometry(g, lb.Get(), width); else rt->DrawEllipse(e, lb.Get(), width);
}

} // namespace pullicon
