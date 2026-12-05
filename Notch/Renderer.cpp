#include "Renderer.h"
#include "AssistantOrb.h"
#include "CallPillGeom.h"
#include "UnreadCenter.h"
#include "Blister.h"
#include "MirrorGeom.h"
#include "MirrorLook.h"
#include <dwrite.h>
#include <cmath>
#include <algorithm>
#include <cwctype>

namespace {
D2D1_COLOR_F rgba(RGB c, float a = 1.0f) {
    return D2D1::ColorF(c.r / 255.0f, c.g / 255.0f, c.b / 255.0f, a);
}
float lerp(float a, float b, float t) { return a + (b - a) * t; }
}

bool Renderer::init(HWND hwnd) {
    HRESULT hr;
    hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2dFactory_.GetAddressOf());
    if (FAILED(hr)) return false;

    hr = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                              reinterpret_cast<IUnknown**>(dwriteFactory_.GetAddressOf()));
    if (FAILED(hr)) return false;

    hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                           IID_PPV_ARGS(wicFactory_.GetAddressOf()));
    if (FAILED(hr)) return false;

    D2D1_RENDER_TARGET_PROPERTIES rtProps = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        0, 0, D2D1_RENDER_TARGET_USAGE_NONE, D2D1_FEATURE_LEVEL_DEFAULT);
    hr = d2dFactory_->CreateDCRenderTarget(&rtProps, rt_.GetAddressOf());
    if (FAILED(hr)) return false;

    rt_->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0, 1), brush_.GetAddressOf());
    d2dFactory_->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
                                   D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND), nullptr, 0, roundJoinStyle_.GetAddressOf());

    // fonts -- fall back gracefully; DirectWrite just substitutes if a
    // family name isn't installed rather than failing.
    dwriteFactory_->CreateTextFormat(L"Consolas", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, (float)FONT_SIZE, L"en-us", fontMono_.GetAddressOf());
    dwriteFactory_->CreateTextFormat(L"Consolas", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 12.0f, L"en-us", fontMonoSmall_.GetAddressOf());
    dwriteFactory_->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 15.0f, L"en-us", fontSegoe_.GetAddressOf());
    dwriteFactory_->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, INPUT_FONT_SIZE, L"en-us", fontInput_.GetAddressOf());
    if (fontInput_) {
        fontInput_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER); // glyphs centred on the orb's line
        fontInput_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);            // Overlay wraps by measured width
    }
    dwriteFactory_->CreateTextFormat(L"Segoe UI Semibold", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 16.0f, L"en-us", fontSegoeSemibold_.GetAddressOf());
    // notification popup: one line each, never wrapped (Overlay cuts the text to fit before drawing)
    dwriteFactory_->CreateTextFormat(L"Segoe UI Semibold", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 14.0f, L"en-us", fontNotifTitle_.GetAddressOf());
    dwriteFactory_->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 14.0f, L"en-us", fontNotifBody_.GetAddressOf());
    dwriteFactory_->CreateTextFormat(L"Segoe UI Semibold", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 19.0f, L"en-us", fontNotifInitial_.GetAddressOf());
    for (auto* f : { fontNotifTitle_.Get(), fontNotifBody_.Get(), fontNotifInitial_.Get() })
        if (f) f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    if (fontNotifInitial_) {
        fontNotifInitial_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        fontNotifInitial_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    }

    // unread chip / list: one line each, vertically centred in the rect they are drawn into
    dwriteFactory_->CreateTextFormat(L"Segoe UI Semibold", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 13.0f, L"en-us", fontUnreadCount_.GetAddressOf());
    dwriteFactory_->CreateTextFormat(L"Segoe UI Semibold", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 12.0f, L"en-us", fontUnreadHeader_.GetAddressOf());
    dwriteFactory_->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 12.0f, L"en-us", fontUnreadAge_.GetAddressOf());
    dwriteFactory_->CreateTextFormat(L"Segoe UI Semibold", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 11.0f, L"en-us", fontUnreadInitial_.GetAddressOf());
    for (auto* f : { fontUnreadCount_.Get(), fontUnreadHeader_.Get(), fontUnreadAge_.Get(), fontUnreadInitial_.Get() }) {
        if (!f) continue;
        f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    }
    if (fontUnreadAge_) fontUnreadAge_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
    if (fontUnreadInitial_) fontUnreadInitial_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);

    // tray chip filename: small Segoe UI, centred, cut with an ellipsis (was Consolas)
    dwriteFactory_->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 11.5f, L"en-us", fontChip_.GetAddressOf());
    // tray: Segoe UI Variable (Win 11's SF-like face) when installed, plain Segoe UI otherwise
    {
        auto pick = [&](const wchar_t* pref, const wchar_t* fb) -> const wchar_t* {
            ComPtr<IDWriteFontCollection> col; UINT32 idx = 0; BOOL ex = FALSE;
            if (SUCCEEDED(dwriteFactory_->GetSystemFontCollection(col.GetAddressOf(), FALSE)) &&
                SUCCEEDED(col->FindFamilyName(pref, &idx, &ex)) && ex) return pref;
            return fb;
        };
        dwriteFactory_->CreateTextFormat(pick(L"Segoe UI Variable Text", L"Segoe UI"), nullptr,
            DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 11.5f, L"en-us",
            fontTrayLabel_.GetAddressOf());
        dwriteFactory_->CreateTextFormat(pick(L"Segoe UI Variable Text", L"Segoe UI"), nullptr,
            DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 12.5f, L"en-us",
            fontTrayHint_.GetAddressOf());
        for (auto* f : { fontTrayLabel_.Get(), fontTrayHint_.Get() }) {
            if (!f) continue;
            f->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        }
        if (fontTrayLabel_) {   // safety net: "..." instead of a hard cut if a label still overflows
            ComPtr<IDWriteInlineObject> sign;
            DWRITE_TRIMMING tr{ DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0 };
            if (SUCCEEDED(dwriteFactory_->CreateEllipsisTrimmingSign(fontTrayLabel_.Get(), sign.GetAddressOf())))
                fontTrayLabel_->SetTrimming(&tr, sign.Get());
        }
    }

    if (fontChip_) {
        fontChip_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        fontChip_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        DWRITE_TRIMMING trim{ DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0 };
        ComPtr<IDWriteInlineObject> ell;
        if (SUCCEEDED(dwriteFactory_->CreateEllipsisTrimmingSign(fontChip_.Get(), ell.GetAddressOf())))
            fontChip_->SetTrimming(&trim, ell.Get());
    }

    // suggestion chips: semibold, centred both ways, one line, cut with an ellipsis if the chip is too narrow
    dwriteFactory_->CreateTextFormat(L"Segoe UI Semibold", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 12.5f, L"en-us", fontSgChip_.GetAddressOf());
    if (fontSgChip_) {
        fontSgChip_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        fontSgChip_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        fontSgChip_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        DWRITE_TRIMMING trim{ DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0 };
        ComPtr<IDWriteInlineObject> ell;
        if (SUCCEEDED(dwriteFactory_->CreateEllipsisTrimmingSign(fontSgChip_.Get(), ell.GetAddressOf())))
            fontSgChip_->SetTrimming(&trim, ell.Get());
    }

    // Backing DIB section for UpdateLayeredWindow, top-down 32bpp BGRA.
    HDC screen = GetDC(hwnd);
    memDC_ = CreateCompatibleDC(screen);
    ReleaseDC(hwnd, screen);

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = WINDOW_W;
    bmi.bmiHeader.biHeight = -WINDOW_H; // top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    dib_ = CreateDIBSection(memDC_, &bmi, DIB_RGB_COLORS, &dibBits_, nullptr, 0);
    oldBmp_ = (HBITMAP)SelectObject(memDC_, dib_);
    return dib_ != nullptr;
}

void Renderer::shutdown() {
    orbLayer_.Reset();
    if (memDC_) {
        SelectObject(memDC_, oldBmp_);
        DeleteDC(memDC_);
        memDC_ = nullptr;
    }
    if (dib_) { DeleteObject(dib_); dib_ = nullptr; }
}

void Renderer::render(const FrameParams& p) {
    if (!rt_) return;
    RECT rc{0, 0, WINDOW_W, WINDOW_H};
    rt_->BindDC(memDC_, &rc);

    rt_->BeginDraw();
    rt_->Clear(D2D1::ColorF(0, 0, 0, 0)); // fully transparent canvas
    if (p.pull && p.pull->bubbleOnly) {   // the Settings popup's own window: nothing but the popup
        drawPull(p);
        rt_->EndDraw();
        return;
    }

    float cx = WINDOW_W / 2.0f;
    float x0 = cx - p.w / 2.0f;
    float x1 = cx + p.w / 2.0f;
    float y0 = 0.0f, y1 = p.h;                    // notch: flush with the screen edge
    if (g_notchIsland) islandSpan(p.h, y0, y1);   // island: same bottom as the notch, the gap is cut from the top

    // While the tray is dislodged from the top edge (Pull.h) drawPull owns the whole shape: neck, body, files, selector.
    const bool leaving = p.pull && p.pull->pill && p.pull->v.leaving;

    if (p.hand && p.hand->glow > 0.003f) drawHandoffGlow(p, x0, y0, x1, y1);   // white halo behind the pill
    if (leaving)      {}                  // drawn by drawPull below
    else if (p.morph && !g_notchIsland) drawMorph(p, cx);   // growing out of the screen edge: one outline, bulge -> notch
    else              drawPill(p, cx, x0, y0, x1, y1);

    if (p.content.has_value() && !leaving) {
        const std::wstring& c = *p.content;
        if (c == L"typing" || c == L"reply") {
            drawTypingOrReply(p, x0, y0, x1, y1);
        } else if (c == L"tray") {
            drawTray(p, x0, y0, x1, y1);
        } else if (c == L"player") {
            drawPlayer(p, x0, y0, x1, y1);
        } else if (c == L"notify") {
            drawNotify(p, x0, y0, x1, y1);
        } else if (c == L"unreadlist") {
            drawUnreadList(p, x0, y0, x1, y1);
        } else if (c == L"suggest") {
            drawSuggest(p, x0, y0, x1, y1);
        } else if (c == L"mirror") {
            drawMirror(p, x0, y0, x1, y1);
        } else if (c == L"voicecall") {
            drawVoiceCall(p, x0, y0, x1, y1);
        } else if (c == L"call" || c == L"notif") {
            drawCallOrNotif(p, x0, y0, x1, y1);
        } else if (c == L"music" && p.music_bar_levels) {
            drawMusicBars(x0, y0, x1, y1, *p.music_bar_levels, p.music_bar_color);
        }
    }

    // Hover-pill decorations belong to the pill. While the notch narrows into the bulb they fade out over its first few px
    // (a layer's opacity) instead of popping, then are gone.
    float decoA = 1.0f;
    if (leaving) { const float e = pull::shrinkEase(p.pull->v.shrink); decoA = 1.0f - std::clamp(e / 0.10f, 0.0f, 1.0f); decoA *= decoA; }
    ComPtr<ID2D1Layer> decoLayer;
    const bool decoFade = leaving && decoA > 0.01f && SUCCEEDED(rt_->CreateLayer(nullptr, decoLayer.GetAddressOf()));
    if (decoFade) rt_->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::IdentityMatrix(), decoA), decoLayer.Get());
    if (!leaving || decoFade) {
        if (p.tray_badge > 0) drawTrayBadge(x1, y1, p.tray_badge);
        if (p.mini_vis_levels && !p.content.has_value()) {
            float anchor = x1 - TRAY_BADGE_INSET - (p.tray_badge > 0 ? MINI_VIS_GAP_FROM_BADGE : 0);
            drawMiniVisualizer(anchor, y1, *p.mini_vis_levels, p.mini_vis_color, p.mini_vis_alpha);
            // app icon on the left; the unread chip owns that spot when there are unread notifications
            if (p.mini_app_icon && !p.unread_chip) drawMiniAppIcon(*p.mini_app_icon, x0, y1, p.mini_vis_alpha);
        }
        if (p.assistant_orb > 0.01f && !p.content.has_value()) assistant_orb::draw(d2dFactory_.Get(), rt_.Get(), brush_.Get(), orbLayer_, cx, y1 / 2.0f + 1.0f, 7.5f, p.assistant_time, p.assistant_orb);
        if (p.unread_chip && !p.content.has_value()) drawUnreadChip(p, x0, y1);
        if (p.spark && !p.content.has_value()) drawSuggestSpark(p, x0, y1);
    }
    if (decoFade) rt_->PopLayer();
    if (p.pull) drawPull(p);
    if (p.debug_str) drawDebug(*p.debug_str);

    rt_->EndDraw();
}

// ---------------------------------------------------------------------
void Renderer::drawPill(const FrameParams& p, float cx, float x0, float y0, float x1, float y1) {
    (void)cx;
    // One continuous outline: flat top edge that runs slightly PAST the pill on
    // both sides, concave fillets sweeping down into the side walls (the
    // "real notch" flare), then only the BOTTOM two corners rounded.
    // Because body and flares are a single filled path there is no seam, and
    // the flare radius shrinks with the height, so while the notch is still
    // pouring down it stays visibly welded to the top edge of the screen
    // instead of looking like a floating rounded rectangle.
    float h = y1 - y0, w = x1 - x0;
    if (h < 0.5f || w < 1.0f) return;
    if (g_notchIsland) {   // Dynamic-Island pill: detached from the edge, all four corners rounded, no flares
        // Short = a true stadium (semicircular ends, like the real island); tall (tray, player...) = the content's corner radius.
        const float full = std::min(h, w) / 2.0f;
        const float ir = std::max(0.0f, std::min(std::max((float)p.r, 24.0f), full));
        brush_->SetColor(rgba(p.color, 1.0f));
        if (ir >= full - 0.5f) rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x0, y0, x1, y1), full, full), brush_.Get());
        else                   fillSquircle(x0, y0, x1, y1, ir, brush_.Get());
        return;
    }
    float rf = std::min(FLARE_R, h / 3.0f);
    float r  = std::max(0.0f, std::min({ (float)p.r, h - rf, w / 2.0f }));

    ComPtr<ID2D1PathGeometry> geo;
    d2dFactory_->CreatePathGeometry(geo.GetAddressOf());
    {
        ComPtr<ID2D1GeometrySink> sink;
        geo->Open(sink.GetAddressOf());
        const bool fl = rf > 0.01f, rc = r > 0.01f;
        sink->BeginFigure(D2D1::Point2F(x0 - rf, y0), D2D1_FIGURE_BEGIN_FILLED);
        sink->AddLine(D2D1::Point2F(x1 + rf, y0));                                  // flat top edge (incl. flare width)
        if (fl)
            sink->AddArc(D2D1::ArcSegment(D2D1::Point2F(x1, y0 + rf), D2D1::SizeF(rf, rf), 0.0f,
                                           D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE, D2D1_ARC_SIZE_SMALL)); // right flare
        sink->AddLine(D2D1::Point2F(x1, y1 - r));                                   // down the right wall
        if (rc)
            sink->AddArc(D2D1::ArcSegment(D2D1::Point2F(x1 - r, y1), D2D1::SizeF(r, r), 0.0f,
                                           D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));         // bottom-right
        sink->AddLine(D2D1::Point2F(x0 + r, y1));                                   // across the bottom
        if (rc)
            sink->AddArc(D2D1::ArcSegment(D2D1::Point2F(x0, y1 - r), D2D1::SizeF(r, r), 0.0f,
                                           D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));         // bottom-left
        sink->AddLine(D2D1::Point2F(x0, y0 + rf));                                  // up the left wall
        if (fl)
            sink->AddArc(D2D1::ArcSegment(D2D1::Point2F(x0 - rf, y0), D2D1::SizeF(rf, rf), 0.0f,
                                           D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE, D2D1_ARC_SIZE_SMALL)); // left flare
        sink->EndFigure(D2D1_FIGURE_END_CLOSED);
        sink->Close();
    }

    brush_->SetColor(rgba(p.color, 1.0f));
    rt_->FillGeometry(geo.Get(), brush_.Get());
}

void Renderer::drawFlaredCorners(float x0, float x1, float y0, float rf, const D2D1_COLOR_F& color) {
    if (rf <= 0) return;
    // Outward wedge at each top corner -- the "real notch" flare. Built as
    // a small pie-slice geometry anchored at the pill's corner point,
    // tangent to the top edge and the outer wall (matches _draw_flared_top_corners).
    brush_->SetColor(color);
    auto wedge = [&](float cx, float cy, float a0, float a1, D2D1_POINT_2F anchor) {
        ComPtr<ID2D1PathGeometry> geo;
        d2dFactory_->CreatePathGeometry(geo.GetAddressOf());
        ComPtr<ID2D1GeometrySink> sink;
        geo->Open(sink.GetAddressOf());
        sink->BeginFigure(anchor, D2D1_FIGURE_BEGIN_FILLED);
        const int N = 14;
        for (int i = 0; i <= N; ++i) {
            float a = (a0 + (a1 - a0) * i / N) * 3.14159265f / 180.0f;
            sink->AddLine(D2D1::Point2F(cx + rf * cosf(a), cy + rf * sinf(a)));
        }
        sink->EndFigure(D2D1_FIGURE_END_CLOSED);
        sink->Close();
        rt_->FillGeometry(geo.Get(), brush_.Get());
    };
    wedge(x0 - rf, y0 + rf, 270.0f, 360.0f, D2D1::Point2F(x0, y0));
    wedge(x1 + rf, y0 + rf, 270.0f, 180.0f, D2D1::Point2F(x1, y0));
}


// ---------------------------------------------------------------------
// squircles (continuous-corner rounded rects, see Squircle.h)
namespace {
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

ComPtr<ID2D1PathGeometry> Renderer::makeSquircle(float l, float t, float r, float b, float radius) {
    ComPtr<ID2D1PathGeometry> geo;
    if (FAILED(d2dFactory_->CreatePathGeometry(geo.GetAddressOf()))) return nullptr;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(geo->Open(sink.GetAddressOf()))) return nullptr;
    D2DSink ds{ sink.Get() };
    squircle::trace(ds, l, t, r, b, radius, SQUIRCLE_SMOOTHING);
    sink->Close();
    return geo;
}

void Renderer::fillSquircle(float l, float t, float r, float b, float radius, ID2D1Brush* brush) {
    if (r - l < 0.5f || b - t < 0.5f) return;
    if (auto g = makeSquircle(l, t, r, b, radius)) rt_->FillGeometry(g.Get(), brush);
}

namespace {
bool isRtlChar(wchar_t c) {
    return (c >= 0x0590 && c <= 0x08FF) || (c >= 0xFB1D && c <= 0xFDFF) || (c >= 0xFE70 && c <= 0xFEFF);
}
// first strong character decides the line's direction (Hebrew/Arabic -> right-to-left)
bool firstStrongIsRtl(const std::wstring& s) {
    for (wchar_t c : s) { if (isRtlChar(c)) return true; if (std::iswalpha(c)) return false; }
    return false;
}
}

ComPtr<IDWriteTextLayout> Renderer::makeLayout(const std::wstring& text, float maxW, bool rtl) {
    ComPtr<IDWriteTextLayout> l;
    if (!dwriteFactory_ || !fontInput_) return l;
    dwriteFactory_->CreateTextLayout(text.c_str(), (UINT32)text.size(), fontInput_.Get(),
                                     std::max(maxW, 1.0f), (float)LINE_HEIGHT, l.GetAddressOf());
    if (l) l->SetReadingDirection(rtl ? DWRITE_READING_DIRECTION_RIGHT_TO_LEFT : DWRITE_READING_DIRECTION_LEFT_TO_RIGHT);
    return l;
}

float Renderer::measureWidth(const std::wstring& text) {
    size_t n = text.size();
    while (n > 0 && text[n - 1] == L' ') --n; // trailing spaces may hang past the edge, like a real text field
    if (n == 0) return 0.0f;
    auto l = makeLayout(text.substr(0, n), 10000.0f, false);
    if (!l) return (float)n * INPUT_FONT_SIZE * 0.55f;
    DWRITE_TEXT_METRICS m{};
    l->GetMetrics(&m);
    return m.widthIncludingTrailingWhitespace;
}

void Renderer::drawTypingOrReply(const FrameParams& p, float x0, float y0, float x1, float y1) {
    (void)y1;
    const bool typing = p.content && *p.content == L"typing";
    const float tx = x0 + PADDING;
    const float ty = y0 + (PADDING * 0.6f);
    const float maxW = x1 - PADDING - tx;
    const float a = p.content_alpha;

    if (maxW < 8.0f) return;

    brush_->SetColor(D2D1::ColorF(1, 1, 1, a));
    for (size_t i = 0; i < p.text_lines.size(); ++i) {
        const std::wstring& line = p.text_lines[i];
        bool rtl = firstStrongIsRtl(line);
        auto l = makeLayout(line, maxW, rtl);
        if (!l) continue;
        float ly = ty + (float)i * LINE_HEIGHT;
        if (!line.empty()) rt_->DrawTextLayout(D2D1::Point2F(tx, ly), l.Get(), brush_.Get());

        // caret on the last line of the typing box: a thin accent-coloured bar (bidi-aware position)
        if (typing && i + 1 == p.text_lines.size() && p.caret_alpha > 0.01f) {
            float cx = tx;
            if (!line.empty()) {
                float px = 0, py = 0; DWRITE_HIT_TEST_METRICS hm{};
                if (SUCCEEDED(l->HitTestTextPosition((UINT32)line.size() - 1, TRUE, &px, &py, &hm))) cx = tx + px;
            }
            brush_->SetColor(D2D1::ColorF(0.04f, 0.52f, 1.0f, p.caret_alpha * a));
            rt_->FillRoundedRectangle(
                D2D1::RoundedRect(D2D1::RectF(cx, ly + 3.0f, cx + 2.0f, ly + LINE_HEIGHT - 3.0f), 1.0f, 1.0f), brush_.Get());
            brush_->SetColor(D2D1::ColorF(1, 1, 1, a));
        }
    }
}

void Renderer::drawCallOrNotif(const FrameParams& p, float x0, float y0, float x1, float y1) {
    // Placeholder content per the design-prototype nature of the Python
    // original -- a label + a couple of simple glyph shapes.
    brush_->SetColor(D2D1::ColorF(1, 1, 1, p.content_alpha));
    std::wstring label = (p.content && *p.content == L"call") ? L"Incoming call" : L"Notification";
    rt_->DrawText(label.c_str(), (UINT32)label.size(), fontSegoe_.Get(),
                  D2D1::RectF(x0 + PLAYER_PAD, y0 + 10, x1 - PLAYER_PAD, y0 + 40), brush_.Get());
}

// The Claude voice-call pill. Geometry comes from CallPillGeom.h (the same numbers Overlay uses for clicks).
// Expanded (hovered): orb, status + timer, waveform, mute and hang-up buttons. Compact (resting): orb on the left, a short waveform on the right.
void Renderer::drawVoiceCall(const FrameParams& p, float x0, float y0, float x1, float y1) {
    if (!p.voice) return;
    const VoiceCallView& v = *p.voice;
    const float a = p.content_alpha;
    if (a < 0.01f) return;
    const bool expanded = (x1 - x0) > callpill::EXPANDED_MIN_W;
    const callpill::Geom g = callpill::geom(x0, x1, y0, y1, expanded);
    const float cy = g.waveCy;

    assistant_orb::draw(d2dFactory_.Get(), rt_.Get(), brush_.Get(), orbLayer_, g.orb.x, g.orb.y, g.orb.r * (1.0f + 0.10f * v.level), v.time, a);

    // waveform: green while you talk, purple while Claude does, grey while muted
    float br = 48, bg = 209, bb = 88;
    if (v.muted) { br = 120; bg = 120; bb = 125; } else if (v.speaking) { br = 176; bg = 76; bb = 255; }
    const float barW = 3.0f, gap = 3.0f, maxH = expanded ? 26.0f : 16.0f;
    brush_->SetColor(D2D1::ColorF(br / 255.f, bg / 255.f, bb / 255.f, a));
    for (int i = 0; i < g.bars; ++i) {
        const float h = std::max(3.0f, maxH * callpill::bar(i, g.bars, v.time, v.muted ? 0.0f : v.level));
        const float bx = g.waveRight - (float)(g.bars - i) * (barW + gap) + gap;
        rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(bx, cy - h / 2, bx + barW, cy + h / 2), barW / 2, barW / 2), brush_.Get());
    }
    if (!expanded) return;

    // status and timer
    brush_->SetColor(D2D1::ColorF(1, 1, 1, a));
    rt_->DrawText(v.status.c_str(), (UINT32)v.status.size(), fontSegoe_.Get(), D2D1::RectF(g.textX, cy - 21.0f, g.textRight, cy + 1.0f), brush_.Get());
    brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.55f * a));
    rt_->DrawText(v.timer.c_str(), (UINT32)v.timer.size(), fontSegoe_.Get(), D2D1::RectF(g.textX, cy + 1.0f, g.textRight, cy + 22.0f), brush_.Get());

    // buttons
    if (!fontIcon_ && dwriteFactory_) {
        dwriteFactory_->CreateTextFormat(L"Segoe MDL2 Assets", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                                         DWRITE_FONT_STRETCH_NORMAL, 16.0f, L"en-us", fontIcon_.GetAddressOf());
        if (fontIcon_) { fontIcon_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER); fontIcon_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER); }
    }
    auto glyph = [&](const callpill::Circle& c, const wchar_t* ch, float r, float gg, float b) {
        if (!fontIcon_) return;
        brush_->SetColor(D2D1::ColorF(r, gg, b, a));
        rt_->DrawText(ch, 1, fontIcon_.Get(), D2D1::RectF(c.x - c.r, c.y - c.r, c.x + c.r, c.y + c.r), brush_.Get());
    };
    {   // mute: grey disc; white disc with a dark mic and a slash when muted
        const float t = v.muteHot ? 1.0f : 0.0f;
        if (v.muted) brush_->SetColor(D2D1::ColorF(1, 1, 1, a));
        else         brush_->SetColor(D2D1::ColorF((58 + 14 * t) / 255.f, (59 + 14 * t) / 255.f, (64 + 14 * t) / 255.f, a));
        rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(g.mute.x, g.mute.y), g.mute.r, g.mute.r), brush_.Get());
        if (v.muted) {
            glyph(g.mute, L"\uE720", 0.1f, 0.1f, 0.1f);
            brush_->SetColor(D2D1::ColorF(0.1f, 0.1f, 0.1f, a));
            rt_->DrawLine(D2D1::Point2F(g.mute.x - 7, g.mute.y - 7), D2D1::Point2F(g.mute.x + 7, g.mute.y + 7), brush_.Get(), 1.8f, roundJoinStyle_.Get());
        } else glyph(g.mute, L"\uE720", 1, 1, 1);
    }
    {   // hang up: red disc
        const float t = v.hangHot ? 1.0f : 0.0f;
        brush_->SetColor(D2D1::ColorF((255 - 0 * t) / 255.f, (69 + 26 * t) / 255.f, (58 + 28 * t) / 255.f, a));
        rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(g.hang.x, g.hang.y), g.hang.r, g.hang.r), brush_.Get());
        glyph(g.hang, L"\uE778", 1, 1, 1);
    }
}

void Renderer::drawMusicBars(float x0, float y0, float x1, float y1, const std::vector<float>& levels, RGB color) {
    float cx = (x0 + x1) / 2.0f;
    float cy = (y0 + y1) / 2.0f;
    int n = (int)levels.size();
    float barW = 6.0f, gap = 5.0f;
    float groupW = n * barW + (n - 1) * gap;
    float gx0 = cx - groupW / 2.0f;
    float maxH = (y1 - y0) * 0.6f, minH = 6.0f;
    brush_->SetColor(rgba(color, 0.92f));
    for (int i = 0; i < n; ++i) {
        float lvl = std::clamp(levels[i], 0.0f, 1.0f);
        float bh = minH + (maxH - minH) * lvl;
        float bx = gx0 + i * (barW + gap);
        D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(
            D2D1::RectF(bx, cy - bh / 2, bx + barW, cy + bh / 2), barW / 2, barW / 2);
        rt_->FillRoundedRectangle(rr, brush_.Get());
    }
}

// Colour helpers for the bars: a lighter tint and a hue-shifted partner of the accent, so the gradient runs
// across the group like Apple's (and DynamicWin's "colour transition").
namespace {
void rgb2hsv(RGB c, float& h, float& sat, float& v) {
    float r = c.r / 255.f, g = c.g / 255.f, b = c.b / 255.f;
    float mx = std::max({r, g, b}), mn = std::min({r, g, b}), d = mx - mn;
    v = mx; sat = mx > 0 ? d / mx : 0; h = 0;
    if (d > 0) {
        if (mx == r) h = std::fmod((g - b) / d, 6.0f); else if (mx == g) h = (b - r) / d + 2; else h = (r - g) / d + 4;
        h *= 60; if (h < 0) h += 360;
    }
}
RGB hsv2rgb(float h, float s, float v) {
    h = std::fmod(h + 360.f, 360.f); float c = v * s, x = c * (1 - std::fabs(std::fmod(h / 60.f, 2.f) - 1)), m = v - c, r = 0, g = 0, b = 0;
    if (h < 60) { r = c; g = x; } else if (h < 120) { r = x; g = c; } else if (h < 180) { g = c; b = x; }
    else if (h < 240) { g = x; b = c; } else if (h < 300) { r = x; b = c; } else { r = c; b = x; }
    return { (uint8_t)std::lround((r + m) * 255), (uint8_t)std::lround((g + m) * 255), (uint8_t)std::lround((b + m) * 255) };
}
}

void Renderer::drawMiniVisualizer(float anchorX, float ph, const std::vector<float>& levels, RGB color, float alpha) {
    const int n = (int)levels.size();
    if (n == 0 || alpha < 0.01f) return;
    const float barW = MINI_BAR_W, gap = MINI_BAR_GAP;
    const float groupW = n * barW + (n - 1) * gap;
    const float cy = ph / 2.0f;
    const float maxBh = MINI_BAR_MAX_H, minBh = barW;      // minimum height == width: a resting bar is a dot
    const float gx0 = anchorX - groupW / 2.0f;

    // accent -> a brighter, slightly hue-shifted partner. Near-grey accents (no saturation) stay white-ish.
    float h, sat, v; rgb2hsv(color, h, sat, v);
    RGB top = hsv2rgb(h - 18.0f, std::min(1.0f, sat * 0.75f), std::min(1.0f, std::max(v, 0.55f) + 0.30f));
    RGB bot = hsv2rgb(h + 22.0f, std::min(1.0f, sat * 1.05f + 0.05f), std::max(v, 0.62f));
    D2D1_GRADIENT_STOP stops[2] = { { 0.0f, rgba(top, alpha) }, { 1.0f, rgba(bot, alpha) } };
    ComPtr<ID2D1GradientStopCollection> coll;
    ComPtr<ID2D1LinearGradientBrush> grad;
    if (SUCCEEDED(rt_->CreateGradientStopCollection(stops, 2, coll.GetAddressOf())))
        rt_->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(
            D2D1::Point2F(gx0, cy - maxBh / 2), D2D1::Point2F(gx0 + groupW, cy + maxBh / 2)), coll.Get(), grad.GetAddressOf());
    ID2D1Brush* fill = grad ? static_cast<ID2D1Brush*>(grad.Get()) : static_cast<ID2D1Brush*>(brush_.Get());
    if (!grad) brush_->SetColor(rgba(color, 0.92f * alpha));

    for (int i = 0; i < n; ++i) {
        float lvl = std::clamp(levels[i], 0.0f, 1.0f);
        float bh = minBh + (maxBh - minBh) * lvl;
        float bx = gx0 + i * (barW + gap);
        rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(bx, cy - bh / 2, bx + barW, cy + bh / 2), barW / 2, barW / 2), fill);
    }
}

// The playing app's icon on the left of the hover pill: a small squircle with a soft hairline ring.
void Renderer::drawMiniAppIcon(const ImageData& img, float x0, float ph, float alpha) {
    if (alpha < 0.01f) return;
    const float s = (float)MINI_ICON, cx = x0 + MINI_ICON_PAD + s / 2.0f, cy = ph / 2.0f;
    if (!img.square) {
        brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.10f * alpha));
        fillSquircle(cx - s / 2 - 0.75f, cy - s / 2 - 0.75f, cx + s / 2 + 0.75f, cy + s / 2 + 0.75f, s * 0.27f + 0.75f, brush_.Get());
    }
    drawRoundedImage(img, cx, cy, s / 2.0f, s * 0.27f, alpha);
}

void Renderer::drawTrayBadge(float x1, float ph, int count) {
    (void)count; // always exactly 2 tight squares, per original -- no numeral
    float sq = (float)STACK_SQ, gap = (float)STACK_GAP;
    float bx = x1 - TRAY_BADGE_INSET;
    float by = ph / 2.0f + 2.0f;
    D2D1_POINT_2F offsets[2] = { {-gap / 2, gap / 2}, {gap / 2, -gap / 2} };
    for (int i = 0; i < 2; ++i) {
        float cx = bx + offsets[i].x, cy = by + offsets[i].y;
        if (i == 1) {   // carve a thin gap so the front square reads as sitting on top of the back one
            brush_->SetColor(D2D1::ColorF(0, 0, 0, 1));
            fillSquircle(cx - sq / 2 - 1.5f, cy - sq / 2 - 1.5f, cx + sq / 2 + 1.5f, cy + sq / 2 + 1.5f, 5.0f, brush_.Get());
        }
        brush_->SetColor(D2D1::ColorF(1, 1, 1, i == 0 ? 0.35f : 0.92f));
        fillSquircle(cx - sq / 2, cy - sq / 2, cx + sq / 2, cy + sq / 2, 3.8f, brush_.Get());
    }
}

ComPtr<ID2D1Bitmap> Renderer::iconToBitmap(HICON icon, int size) {
    if (!icon) return nullptr;
    auto cached = iconCache_.find(icon);
    if (cached != iconCache_.end()) return cached->second;

    // Render the icon into its own private 32bpp DIB via a throwaway,
    // independent memory DC -- NOT memDC_, which D2D owns for the
    // duration of the frame (BindDC/BeginDraw/EndDraw). Mixing raw GDI
    // calls onto memDC_ mid-frame is what caused the garbled tray icons.
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = size;
    bmi.bmiHeader.biHeight = -size; // top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    HDC tmpDC = CreateCompatibleDC(nullptr);
    if (!tmpDC) return nullptr;
    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(tmpDC, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!dib || !bits) { DeleteDC(tmpDC); return nullptr; }
    HBITMAP oldBmp = (HBITMAP)SelectObject(tmpDC, dib);

    ZeroMemory(bits, (size_t)size * size * 4); // fully transparent background
    DrawIconEx(tmpDC, 0, 0, icon, size, size, 0, nullptr, DI_NORMAL);

    // DrawIconEx produces straight (non-premultiplied) alpha; D2D's DC
    // render target expects premultiplied.
    auto* px = reinterpret_cast<BYTE*>(bits);
    for (int i = 0; i < size * size; ++i) {
        BYTE a = px[i * 4 + 3];
        px[i * 4 + 0] = (BYTE)(px[i * 4 + 0] * a / 255);
        px[i * 4 + 1] = (BYTE)(px[i * 4 + 1] * a / 255);
        px[i * 4 + 2] = (BYTE)(px[i * 4 + 2] * a / 255);
    }

    D2D1_BITMAP_PROPERTIES props = D2D1::BitmapProperties(
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    ComPtr<ID2D1Bitmap> bmp;
    rt_->CreateBitmap(D2D1::SizeU((UINT32)size, (UINT32)size), bits, size * 4, &props, bmp.GetAddressOf());

    SelectObject(tmpDC, oldBmp);
    DeleteObject(dib);
    DeleteDC(tmpDC);

    if (bmp) iconCache_[icon] = bmp;
    return bmp;
}

void Renderer::drawTray(const FrameParams& p, float x0, float y0, float x1, float y1) {
    // Apple-style shelf: no boxes. Icons float on the black pill, selection is a soft glass highlight plus a
    // system-blue label pill (like Finder), the empty state is a quiet drop well, drag-over glows blue.
    const float aR = 10 / 255.0f, aG = 132 / 255.0f, aB = 1.0f;   // system blue (dark appearance)
    auto accent = [&](float a) { return D2D1::ColorF(aR, aG, aB, a); };
    const float cx = (x0 + x1) / 2.0f, cy = (y0 + y1) / 2.0f;

    if (p.tray_files.empty()) {
        const float l = x0 + 14, t = y0 + 14, r = x1 - 14, b = y1 - 14;
        const bool hot = p.tray_hot;
        brush_->SetColor(hot ? accent(0.14f) : D2D1::ColorF(1, 1, 1, 0.05f));
        fillSquircle(l, t, r, b, 20.0f, brush_.Get());
        brush_->SetColor(hot ? accent(0.80f) : D2D1::ColorF(1, 1, 1, 0.12f));
        if (auto g = makeSquircle(l + 0.5f, t + 0.5f, r - 0.5f, b - 0.5f, 19.5f))
            rt_->DrawGeometry(g.Get(), brush_.Get(), hot ? 1.5f : 1.0f);

        const float dy = cy - 12.0f, dr = 17.0f * (hot ? 1.08f : 1.0f);
        brush_->SetColor(hot ? accent(0.95f) : D2D1::ColorF(1, 1, 1, 0.10f));
        rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, dy), dr, dr), brush_.Get());
        const float s = 6.5f * (hot ? 1.08f : 1.0f);
        brush_->SetColor(D2D1::ColorF(1, 1, 1, hot ? 1.0f : 0.80f));
        rt_->DrawLine(D2D1::Point2F(cx - s, dy), D2D1::Point2F(cx + s, dy), brush_.Get(), 2.0f, roundJoinStyle_.Get());
        rt_->DrawLine(D2D1::Point2F(cx, dy - s), D2D1::Point2F(cx, dy + s), brush_.Get(), 2.0f, roundJoinStyle_.Get());

        if (fontTrayHint_) {
            const wchar_t* msg = L"Drop files here";
            brush_->SetColor(D2D1::ColorF(1, 1, 1, hot ? 0.90f : 0.50f));
            rt_->DrawText(msg, (UINT32)lstrlenW(msg), fontTrayHint_.Get(),
                          D2D1::RectF(x0 + 20, cy + 12, x1 - 20, cy + 34), brush_.Get());
        }
        return;
    }

    // a drag is hovering over a tray that already has files: soft blue wash + ring
    if (p.tray_hot) {
        brush_->SetColor(accent(0.07f));
        fillSquircle(x0 + 8, y0 + 8, x1 - 8, y1 - 8, 22.0f, brush_.Get());
        brush_->SetColor(accent(0.60f));
        if (auto g = makeSquircle(x0 + 8.75f, y0 + 8.75f, x1 - 8.75f, y1 - 8.75f, 21.25f))
            rt_->DrawGeometry(g.Get(), brush_.Get(), 1.5f);
    }

    // same grid maths as always (Overlay hit-tests against CHIP_W / CHIP_H / CHIP_GAP)
    const int n = (int)std::min<size_t>(p.tray_files.size(), MAX_VISIBLE_CHIPS);
    const float totalW = n * CHIP_W + (n - 1) * CHIP_GAP;
    const float gx0 = cx - totalW / 2.0f;
    const float gy0 = cy - CHIP_H / 2.0f;
    constexpr float ICON = 52.0f, LABEL_H = 20.0f;
    const float labelMaxW = CHIP_W - 10.0f;

    for (int i = 0; i < n; ++i) {
        const auto& chip = p.tray_files[i];
        const float cx0 = gx0 + i * (CHIP_W + CHIP_GAP), cy0 = gy0;
        const float ix = cx0 + (CHIP_W - ICON) / 2.0f, iy = cy0 + 10.0f;

        if (chip.selected) {   // glass highlight behind the icon
            brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.13f));
            fillSquircle(cx0 + 5, cy0 + 4, cx0 + CHIP_W - 5, cy0 + 70, 16.0f, brush_.Get());
            brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.16f));
            if (auto g = makeSquircle(cx0 + 5.5f, cy0 + 4.5f, cx0 + CHIP_W - 5.5f, cy0 + 69.5f, 15.5f))
                rt_->DrawGeometry(g.Get(), brush_.Get(), 1.0f);
        }

        ComPtr<ID2D1Bitmap> bmp = chip.icon ? iconToBitmap(chip.icon, 96) : nullptr;
        if (bmp) {
            rt_->DrawBitmap(bmp.Get(), D2D1::RectF(ix, iy, ix + ICON, iy + ICON), 1.0f,
                            D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        } else {
            brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.12f));
            fillSquircle(ix + 4, iy + 4, ix + ICON - 4, iy + ICON - 4, 10.0f, brush_.Get());
        }

        if (chip.clipboard_badge) {   // blue dot with a thin black ring so it reads against any icon
            const D2D1_POINT_2F c = D2D1::Point2F(ix + ICON - 3.0f, iy + 5.0f);
            brush_->SetColor(D2D1::ColorF(0, 0, 0, 1));
            rt_->FillEllipse(D2D1::Ellipse(c, 6.0f, 6.0f), brush_.Get());
            brush_->SetColor(accent(1.0f));
            rt_->FillEllipse(D2D1::Ellipse(c, 4.0f, 4.0f), brush_.Get());
        }

        // label: blue pill hugging the text when selected, plain text otherwise
        IDWriteTextFormat* lf = fontTrayLabel_ ? fontTrayLabel_.Get() : fontChip_.Get();
        float tw = labelMaxW;
        ComPtr<IDWriteTextLayout> lay;
        if (lf && SUCCEEDED(dwriteFactory_->CreateTextLayout(chip.label.c_str(), (UINT32)chip.label.size(), lf,
                                                              labelMaxW, LABEL_H, lay.GetAddressOf()))) {
            DWRITE_TEXT_METRICS tm{};
            if (SUCCEEDED(lay->GetMetrics(&tm))) tw = std::min(labelMaxW, tm.width);
        }
        const float ly = cy0 + CHIP_H - LABEL_H - 8.0f;
        if (chip.selected) {
            const float pw = std::min((float)CHIP_W - 6.0f, tw + 14.0f);
            const float px0 = cx0 + (CHIP_W - pw) / 2.0f;
            brush_->SetColor(accent(1.0f));
            rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(px0, ly, px0 + pw, ly + LABEL_H), 10.0f, 10.0f),
                                      brush_.Get());
        }
        brush_->SetColor(D2D1::ColorF(1, 1, 1, chip.selected ? 1.0f : 0.88f));
        rt_->DrawText(chip.label.c_str(), (UINT32)chip.label.size(), lf,
                      D2D1::RectF(cx0 + 5, ly, cx0 + CHIP_W - 5, ly + LABEL_H), brush_.Get(),
                      D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }

    if (p.tray_rubber_rect) {   // rubber band: translucent blue, hairline edge, soft corners
        const RECT& r = *p.tray_rubber_rect;
        const D2D1_RECT_F rf = D2D1::RectF((float)r.left, (float)r.top, (float)r.right, (float)r.bottom);
        brush_->SetColor(accent(0.18f));
        rt_->FillRoundedRectangle(D2D1::RoundedRect(rf, 4.0f, 4.0f), brush_.Get());
        brush_->SetColor(accent(0.75f));
        rt_->DrawRoundedRectangle(D2D1::RoundedRect(rf, 4.0f, 4.0f), brush_.Get(), 1.0f);
    }
}

void Renderer::drawPlayer(const FrameParams& p, float x0, float y0, float x1, float y1) {
    if (!p.player) return;
    const auto& snap = *p.player;
    float px = x0 + PLAYER_PAD, py = y0 + PLAYER_PAD;

    // album art: a squircle (continuous corners), like Apple's artwork tiles
    D2D1_RECT_F artRect = D2D1::RectF(px, py, px + PLAYER_ART, py + PLAYER_ART);
    const float artR = PLAYER_ART * 0.24f;
    bool drewArt = false;
    if (snap.art) {
        ComPtr<ID2D1Bitmap> bmp;
        if (SUCCEEDED(rt_->CreateBitmapFromWicBitmap(snap.art.Get(), bmp.GetAddressOf()))) {
            D2D1_SIZE_F bs = bmp->GetSize();
            ComPtr<ID2D1BitmapBrush> bb;
            if (bs.width > 0 && SUCCEEDED(rt_->CreateBitmapBrush(bmp.Get(), bb.GetAddressOf()))) {
                bb->SetTransform(D2D1::Matrix3x2F::Scale(PLAYER_ART / bs.width, PLAYER_ART / bs.height) *
                                 D2D1::Matrix3x2F::Translation(px, py));
                bb->SetInterpolationMode(D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                // faint glow in the accent colour behind the tile
                brush_->SetColor(rgba(snap.accent, 0.22f));
                fillSquircle(artRect.left - 3, artRect.top - 3, artRect.right + 3, artRect.bottom + 3, artR + 3, brush_.Get());
                fillSquircle(artRect.left, artRect.top, artRect.right, artRect.bottom, artR, bb.Get());
                drewArt = true;
            }
        }
    }
    if (!drewArt) {
        brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.12f));
        fillSquircle(artRect.left, artRect.top, artRect.right, artRect.bottom, artR, brush_.Get());
    }

    // title / artist
    float tx = px + PLAYER_ART + 16, ty = py;
    brush_->SetColor(D2D1::ColorF(1, 1, 1, 1));
    rt_->DrawText(snap.title.c_str(), (UINT32)snap.title.size(), fontSegoeSemibold_.Get(),
                  D2D1::RectF(tx, ty, x1 - PLAYER_PAD, ty + 22), brush_.Get());
    brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.65f));
    rt_->DrawText(snap.artist.c_str(), (UINT32)snap.artist.size(), fontSegoe_.Get(),
                  D2D1::RectF(tx, ty + 24, x1 - PLAYER_PAD, ty + 46), brush_.Get());

    // scrub bar
    float barY = py + PLAYER_ART + 30.0f;
    float barX0 = px, barX1 = x1 - PLAYER_PAD;
    brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.18f));
    rt_->FillRoundedRectangle(D2D1::RoundedRect(
        D2D1::RectF(barX0, barY, barX1, barY + PLAYER_PROGRESS_H), 2, 2), brush_.Get());
    float frac = snap.duration > 0 ? (float)std::clamp(snap.position / snap.duration, 0.0, 1.0) : 0.0f;
    brush_->SetColor(rgba(snap.accent, 1.0f));
    rt_->FillRoundedRectangle(D2D1::RoundedRect(
        D2D1::RectF(barX0, barY, lerp(barX0, barX1, frac), barY + PLAYER_PROGRESS_H), 2, 2), brush_.Get());
    brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.95f));
    rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(lerp(barX0, barX1, frac), barY + PLAYER_PROGRESS_H / 2.0f), 4.0f, 4.0f), brush_.Get());

    // transport row: three squircle buttons. Hovered = soft fill, pressed = smaller + brighter.
    float cy = barY + 34.0f;
    float cx = (barX0 + barX1) / 2.0f;
    float gapPx = (float)PLAYER_ICON_GAP;
    drawTransportButton(1, cx - gapPx - 4.0f, cy, snap.hoverBtn == 1, snap.hoverBtn == 1 && snap.pressBtn, false, 1.0f);
    drawTransportButton(2, cx,                 cy, snap.hoverBtn == 2, snap.hoverBtn == 2 && snap.pressBtn, snap.playing, 1.0f);
    drawTransportButton(3, cx + gapPx + 4.0f,  cy, snap.hoverBtn == 3, snap.hoverBtn == 3 && snap.pressBtn, false, 1.0f);
}

// kind: 1 previous, 2 play/pause, 3 next. (cx, cy) is the same centre Overlay::onLButtonDown hit-tests.
void Renderer::drawTransportButton(int kind, float cx, float cy, bool hot, bool pressed, bool playing, float alpha) {
    const float half = PLAYER_BTN / 2.0f * (pressed ? 0.92f : 1.0f);
    if (hot || pressed) {
        brush_->SetColor(D2D1::ColorF(1, 1, 1, (pressed ? 0.22f : 0.12f) * alpha));
        fillSquircle(cx - half, cy - half, cx + half, cy + half, half * 0.56f, brush_.Get());
    }
    const float g = pressed ? 0.88f : 1.0f;                 // glyph scale
    brush_->SetColor(D2D1::ColorF(1, 1, 1, (hot || pressed ? 1.0f : 0.92f) * alpha));
    auto poly = [&](std::initializer_list<D2D1_POINT_2F> pts) {
        ComPtr<ID2D1PathGeometry> geo; d2dFactory_->CreatePathGeometry(geo.GetAddressOf());
        ComPtr<ID2D1GeometrySink> sink; geo->Open(sink.GetAddressOf());
        bool first = true;
        for (auto& p : pts) { if (first) { sink->BeginFigure(p, D2D1_FIGURE_BEGIN_FILLED); first = false; } else sink->AddLine(p); }
        sink->EndFigure(D2D1_FIGURE_END_CLOSED); sink->Close();
        // round the joins a little so the glyph matches the squircle button
        rt_->FillGeometry(geo.Get(), brush_.Get());
        rt_->DrawGeometry(geo.Get(), brush_.Get(), 1.6f * g, roundJoinStyle_.Get());
    };
    auto bar = [&](float l, float t, float r, float b) {
        fillSquircle(cx + l * g, cy + t * g, cx + r * g, cy + b * g, (r - l) * g * 0.45f, brush_.Get());
    };
    if (kind == 2) {
        if (playing) { bar(-7.0f, -8.5f, -2.0f, 8.5f); bar(2.0f, -8.5f, 7.0f, 8.5f); }
        else         { poly({ {cx - 6.0f * g, cy - 8.5f * g}, {cx - 6.0f * g, cy + 8.5f * g}, {cx + 8.5f * g, cy} }); }
    } else if (kind == 3) {
        poly({ {cx - 8.5f * g, cy - 7.0f * g}, {cx - 8.5f * g, cy + 7.0f * g}, {cx + 3.0f * g, cy} });
        bar(5.0f, -7.0f, 8.5f, 7.0f);
    } else {
        poly({ {cx + 8.5f * g, cy - 7.0f * g}, {cx + 8.5f * g, cy + 7.0f * g}, {cx - 3.0f * g, cy} });
        bar(-8.5f, -7.0f, -5.0f, 7.0f);
    }
}

void Renderer::drawDebug(const std::wstring& s) {
    brush_->SetColor(D2D1::ColorF(0, 1, 0.4f, 0.9f));
    rt_->DrawText(s.c_str(), (UINT32)s.size(), fontMonoSmall_.Get(),
                  D2D1::RectF(4, WINDOW_H - 18, WINDOW_W - 4, WINDOW_H - 2), brush_.Get());
}

// ---------------------------------------------------------------------
// notification popup
ComPtr<ID2D1Bitmap> Renderer::bitmapFor(const ImageData& img) {
    auto it = imgCache_.find(img.uid);
    if (it != imgCache_.end()) return it->second;
    if (img.w <= 0 || img.h <= 0 || img.bgra.size() < (size_t)img.w * img.h * 4) return nullptr;
    if (imgCache_.size() > 24) imgCache_.clear(); // a handful of live popups at most; never grow forever
    D2D1_BITMAP_PROPERTIES props = D2D1::BitmapProperties(
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    ComPtr<ID2D1Bitmap> bmp;
    if (FAILED(rt_->CreateBitmap(D2D1::SizeU((UINT32)img.w, (UINT32)img.h), img.bgra.data(), (UINT32)img.w * 4, &props,
                                 bmp.GetAddressOf()))) return nullptr;
    imgCache_[img.uid] = bmp;
    return bmp;
}

// A picture clipped to a circle: a bitmap brush is scaled/moved onto the ellipse.
void Renderer::drawCircleImage(const ImageData& img, float cx, float cy, float r, float alpha) {
    if (r < 0.5f || alpha < 0.01f) return;
    ComPtr<ID2D1Bitmap> bmp = bitmapFor(img);
    if (!bmp) return;
    ComPtr<ID2D1BitmapBrush> bb;
    if (FAILED(rt_->CreateBitmapBrush(bmp.Get(), bb.GetAddressOf()))) return;
    float sc = (2.0f * r) / (float)img.w;
    bb->SetTransform(D2D1::Matrix3x2F::Scale(sc, sc) * D2D1::Matrix3x2F::Translation(cx - r, cy - r));
    bb->SetInterpolationMode(D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    bb->SetOpacity(alpha);
    if (img.square) { rt_->FillRectangle(D2D1::RectF(cx - r, cy - r, cx + r, cy + r), bb.Get()); return; }   // e.g. the AirPlay mark
    rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), r, r), bb.Get());
}

// Same, clipped to a squircle (used for app icons, which are squircles by nature).
// `radius` keeps its old meaning (corner radius in px).
void Renderer::drawRoundedImage(const ImageData& img, float cx, float cy, float half, float radius, float alpha) {
    if (half < 0.5f || alpha < 0.01f) return;
    ComPtr<ID2D1Bitmap> bmp = bitmapFor(img);
    if (!bmp) return;
    ComPtr<ID2D1BitmapBrush> bb;
    if (FAILED(rt_->CreateBitmapBrush(bmp.Get(), bb.GetAddressOf()))) return;
    float sc = (2.0f * half) / (float)img.w;
    bb->SetTransform(D2D1::Matrix3x2F::Scale(sc, sc) * D2D1::Matrix3x2F::Translation(cx - half, cy - half));
    bb->SetInterpolationMode(D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    bb->SetOpacity(alpha);
    if (img.square) { rt_->FillRectangle(D2D1::RectF(cx - half, cy - half, cx + half, cy + half), bb.Get()); return; }
    fillSquircle(cx - half, cy - half, cx + half, cy + half, radius, bb.Get());
}

// Notch Video: the phone's screen, fitted (aspect kept) inside the pill. Bezel, corner radius and notch are all
// proportional to the picture (MirrorGeom.h / MirrorLook.h), so the look is identical at every size. No handles are
// drawn: resizing works from any edge, like a normal window.
void Renderer::drawMirror(const FrameParams& p, float x0, float y0, float x1, float y1) {
    if (!p.mirror || !p.mirror->bgra || p.mirror->w <= 0 || p.mirror->h <= 0 || p.content_alpha < 0.01f) return;
    const MirrorView& m = *p.mirror;
    if (!mirrorBmp_ || mirrorW_ != m.w || mirrorH_ != m.h) {          // first picture, or the phone rotated
        D2D1_BITMAP_PROPERTIES props = D2D1::BitmapProperties(
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
        mirrorBmp_.Reset();
        if (FAILED(rt_->CreateBitmap(D2D1::SizeU((UINT32)m.w, (UINT32)m.h), m.bgra, (UINT32)m.w * 4, &props,
                                     mirrorBmp_.GetAddressOf()))) return;
        mirrorW_ = m.w; mirrorH_ = m.h; mirrorSeq_ = m.seq;
    } else if (m.seq != mirrorSeq_) {
        D2D1_RECT_U all = D2D1::RectU(0, 0, (UINT32)m.w, (UINT32)m.h);
        if (SUCCEEDED(mirrorBmp_->CopyFromMemory(&all, m.bgra, (UINT32)m.w * 4))) mirrorSeq_ = m.seq;
    }
    const mirrorgeom::Fit f = mirrorgeom::fitIn(x1 - x0, y1 - y0, m.w, m.h, m.cornerFrac);
    if (f.vw < 4.0f || f.vh < 4.0f) return;                            // still opening
    const float vx = (x0 + x1) / 2.0f - f.vw / 2.0f, vy = (y0 + y1) / 2.0f - f.vh / 2.0f;
    ComPtr<ID2D1BitmapBrush> bb;
    if (FAILED(rt_->CreateBitmapBrush(mirrorBmp_.Get(), bb.GetAddressOf()))) return;
    bb->SetTransform(D2D1::Matrix3x2F::Scale(f.k, f.k) * D2D1::Matrix3x2F::Translation(vx, vy));
    bb->SetInterpolationMode(D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    bb->SetOpacity(p.content_alpha);
    fillSquircle(vx, vy, vx + f.vw, vy + f.vh, f.videoR, bb.Get());

    // the static notch of phones that have one (portrait only: sideways we cannot tell which side it is on)
    if (m.notchW > 0.0f && m.notchH > 0.0f && m.h > m.w) {
        if (auto g = mirrorlook::notchPath(d2dFactory_.Get(), vx + f.vw / 2.0f, vy, m.notchW * f.vw, m.notchH * f.vw)) {
            brush_->SetColor(D2D1::ColorF(0, 0, 0, p.content_alpha));
            rt_->FillGeometry(g.Get(), brush_.Get());
        }
    }
}

void Renderer::drawNotify(const FrameParams& p, float x0, float y0, float x1, float y1) {
    if (!p.notif) return;
    const NotifView& n = *p.notif;
    const float cy = (y0 + y1) / 2.0f;
    const float d = (float)NOTIF_AVATAR;
    const float ax = x0 + NOTIF_PAD + d / 2.0f;                 // avatar centre
    const float t = n.avatar_t;
    const float appear = std::clamp(t * 1.8f, 0.0f, 1.0f);      // fades in over the first half of the zoom
    const float scale = std::max(t, 0.0f);

    const bool haveAvatar = n.avatar && !n.avatar->bgra.empty();
    const bool haveIcon = n.appIcon && !n.appIcon->bgra.empty();

    if (haveAvatar) {
        drawCircleImage(*n.avatar, ax, cy, d / 2.0f * scale, appear);
    } else if (haveIcon) {
        // no sender picture (system toast): the app's own icon takes the main slot
        drawRoundedImage(*n.appIcon, ax, cy, d / 2.0f * scale, 10.0f * scale, appear);
    } else {
        // nothing at all: a coloured circle with the sender's initial
        brush_->SetColor(rgba(n.initialColor, appear));
        rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(ax, cy), d / 2.0f * scale, d / 2.0f * scale), brush_.Get());
        if (fontNotifInitial_ && scale > 0.6f) {
            brush_->SetColor(D2D1::ColorF(1, 1, 1, appear));
            wchar_t ch[2] = { n.initial, 0 };
            rt_->DrawText(ch, 1, fontNotifInitial_.Get(), D2D1::RectF(ax - d / 2, cy - d / 2, ax + d / 2, cy + d / 2), brush_.Get());
        }
    }

    // App badge on the avatar's bottom-right corner: a notch-coloured ring cuts it out of the picture.
    if (haveAvatar && haveIcon) {
        const float bt = std::clamp((t - 0.45f) * 2.0f, 0.0f, 1.0f);       // pops in as the zoom lands
        const float half = NOTIF_BADGE / 2.0f * bt;
        const float bx = ax + d * 0.36f, by = cy + d * 0.36f;
        if (half > 0.5f) {
            const float ring = half + 2.2f;
            brush_->SetColor(rgba(p.color, 1.0f));
            rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(bx - ring, by - ring, bx + ring, by + ring), ring * 0.45f, ring * 0.45f), brush_.Get());
            drawRoundedImage(*n.appIcon, bx, by, half, half * 0.42f, bt);
        }
    }

    // text: sender on top, message under it, one line each
    const float tx = x0 + NOTIF_PAD + d + NOTIF_TEXT_GAP;
    const float maxW = x1 - NOTIF_PAD - tx;
    const float a = p.content_alpha;
    if (maxW < 12.0f || a < 0.01f) return;
    const D2D1_DRAW_TEXT_OPTIONS opt = (D2D1_DRAW_TEXT_OPTIONS)(D2D1_DRAW_TEXT_OPTIONS_CLIP | 0x4 /*ENABLE_COLOR_FONT: emoji in colour*/);
    const bool hasBody = !n.body.empty();
    const float titleTop = hasBody ? cy - 21.0f : cy - 10.0f;
    if (!n.title.empty() && fontNotifTitle_) {
        brush_->SetColor(D2D1::ColorF(1, 1, 1, a));
        rt_->DrawText(n.title.c_str(), (UINT32)n.title.size(), fontNotifTitle_.Get(),
                      D2D1::RectF(tx, titleTop, tx + maxW, titleTop + 20.0f), brush_.Get(), opt);
    }
    if (hasBody && fontNotifBody_) {
        brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.68f * a));
        rt_->DrawText(n.body.c_str(), (UINT32)n.body.size(), fontNotifBody_.Get(),
                      D2D1::RectF(tx, cy + 1.0f, tx + maxW, cy + 21.0f), brush_.Get(), opt);
    }
}

std::wstring Renderer::fitNotifText(const std::wstring& s, bool title, float maxW) {
    IDWriteTextFormat* fmt = title ? fontNotifTitle_.Get() : fontNotifBody_.Get();
    if (s.empty() || !fmt || !dwriteFactory_ || maxW < 8.0f) return s;
    auto width = [&](const std::wstring& t) -> float {
        ComPtr<IDWriteTextLayout> l;
        if (FAILED(dwriteFactory_->CreateTextLayout(t.c_str(), (UINT32)t.size(), fmt, 10000.0f, 40.0f, l.GetAddressOf())) || !l) return 0.0f;
        DWRITE_TEXT_METRICS m{};
        l->GetMetrics(&m);
        return m.widthIncludingTrailingWhitespace;
    };
    if (width(s) <= maxW) return s;
    // longest prefix that still fits together with the three dots
    size_t lo = 0, hi = s.size();
    while (lo < hi) {
        size_t mid = (lo + hi + 1) / 2;
        if (width(s.substr(0, mid) + L"...") <= maxW) lo = mid; else hi = mid - 1;
    }
    if (lo > 0 && lo < s.size() && s[lo - 1] >= 0xD800 && s[lo - 1] <= 0xDBFF) --lo; // never split an emoji's surrogate pair
    while (lo > 0 && s[lo - 1] == L' ') --lo;
    return s.substr(0, lo) + L"...";
}

// ---------------------------------------------------------------------
// unread notifications -- geometry comes from UnreadCenter.h, shared with Overlay's hit-testing

// Compact indicator in the hover pill: overlapping app icons (newest app in front, each cut out of the
// one behind it by a ring in the notch's colour) followed by the total, "+5".
void Renderer::drawUnreadChip(const FrameParams& p, float x0, float pillH) {
    const UnreadChipView& c = *p.unread_chip;
    const float a = std::clamp(c.alpha, 0.0f, 1.0f);
    if (a < 0.02f || c.icons.empty()) return;
    const unread::ChipGeom g = unread::chip(x0, pillH, (int)c.icons.size(), (int)c.label.size());
    const float half = g.icon / 2.0f * (1.0f + 0.16f * std::clamp(c.pulse, 0.0f, 1.0f));

    for (int i = g.icons - 1; i >= 0; --i) {          // back to front: the first (newest) icon ends up on top
        const UnreadIconView& ic = c.icons[(size_t)i];
        const float cx = g.iconCx[i];
        const float ring = half + 1.8f;
        brush_->SetColor(rgba(p.color, 1.0f));
        rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - ring, g.cy - ring, cx + ring, g.cy + ring), ring * 0.34f, ring * 0.34f), brush_.Get());
        if (ic.image && !ic.image->bgra.empty()) {
            drawRoundedImage(*ic.image, cx, g.cy, half, half * 0.32f, a);
        } else {
            brush_->SetColor(rgba(ic.color, a));
            rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - half, g.cy - half, cx + half, g.cy + half), half * 0.32f, half * 0.32f), brush_.Get());
            if (fontUnreadInitial_) {
                brush_->SetColor(D2D1::ColorF(1, 1, 1, a));
                wchar_t ch[2] = { ic.initial, 0 };
                rt_->DrawText(ch, 1, fontUnreadInitial_.Get(), D2D1::RectF(cx - half, g.cy - half, cx + half, g.cy + half), brush_.Get());
            }
        }
    }
    if (fontUnreadCount_ && !c.label.empty()) {
        brush_->SetColor(D2D1::ColorF(1, 1, 1, (c.hot ? 1.0f : 0.88f) * a));
        rt_->DrawText(c.label.c_str(), (UINT32)c.label.size(), fontUnreadCount_.Get(),
                      D2D1::RectF(g.textX, g.cy - 10.0f, g.textX + g.textW + 6.0f, g.cy + 10.0f), brush_.Get());
    }
}

// Expanded list: a quiet header ("Notifications" + Clear), then one row per notification --
// sender picture with the app's icon on its corner, sender, one line of message, and its age.
void Renderer::drawUnreadList(const FrameParams& p, float x0, float y0, float x1, float y1) {
    (void)y1;
    if (!p.ulist) return;
    const UnreadListView& v = *p.ulist;
    const float a = p.content_alpha;
    if (a < 0.01f || (x1 - x0) < 160.0f) return;
    const unread::ListGeom g = unread::list(x0, x1, y0, (int)v.rows.size());
    const D2D1_DRAW_TEXT_OPTIONS opt = (D2D1_DRAW_TEXT_OPTIONS)(D2D1_DRAW_TEXT_OPTIONS_CLIP | 0x4 /*ENABLE_COLOR_FONT*/);

    if (fontUnreadHeader_ && !v.header.empty()) {
        brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.55f * a));
        rt_->DrawText(v.header.c_str(), (UINT32)v.header.size(), fontUnreadHeader_.Get(),
                      D2D1::RectF(g.header.l, g.header.t, g.clear.l - 6.0f, g.header.b), brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }
    if (fontUnreadAge_) {
        brush_->SetColor(D2D1::ColorF(0.04f, 0.52f, 1.0f, a));           // the same Apple blue as the caret
        rt_->DrawText(L"Clear", 5, fontUnreadAge_.Get(), D2D1::RectF(g.clear.l, g.clear.t, g.clear.r, g.clear.b), brush_.Get());
    }

    const float d = unread::LIST_AVATAR;
    for (int i = 0; i < g.rows; ++i) {
        const UnreadRowView& r = v.rows[(size_t)i];
        const unread::R& rc = g.row[i];
        const float cy = (rc.t + rc.b) / 2.0f;
        if (r.hot) {
            brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.09f * a));
            rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(rc.l + 6.0f, rc.t + 2.0f, rc.r - 6.0f, rc.b - 2.0f), 11.0f, 11.0f), brush_.Get());
        }

        // sender picture (or the app's icon, or a coloured initial) with the app badge on its corner
        const float ax = x0 + unread::LIST_PAD + d / 2.0f;
        const bool haveAvatar = r.avatar && !r.avatar->bgra.empty();
        const bool haveIcon = r.appIcon && !r.appIcon->bgra.empty();
        if (haveAvatar) {
            drawCircleImage(*r.avatar, ax, cy, d / 2.0f, a);
        } else if (haveIcon) {
            drawRoundedImage(*r.appIcon, ax, cy, d / 2.0f, 9.0f, a);
        } else {
            brush_->SetColor(rgba(r.color, a));
            rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(ax, cy), d / 2.0f, d / 2.0f), brush_.Get());
            if (fontNotifInitial_) {
                brush_->SetColor(D2D1::ColorF(1, 1, 1, a));
                wchar_t ch[2] = { r.initial, 0 };
                rt_->DrawText(ch, 1, fontNotifInitial_.Get(), D2D1::RectF(ax - d / 2, cy - d / 2, ax + d / 2, cy + d / 2), brush_.Get());
            }
        }
        if (haveAvatar && haveIcon) {
            const float half = 7.5f, bx = ax + d * 0.36f, by = cy + d * 0.36f, ring = half + 1.8f;
            brush_->SetColor(rgba(p.color, a));
            rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(bx - ring, by - ring, bx + ring, by + ring), ring * 0.45f, ring * 0.45f), brush_.Get());
            drawRoundedImage(*r.appIcon, bx, by, half, half * 0.42f, a);
        }

        const float tw = g.textR - g.textL;
        const bool hasBody = !r.body.empty();
        const float titleTop = hasBody ? cy - 20.0f : cy - 10.0f;
        if (!r.title.empty() && fontNotifTitle_) {
            brush_->SetColor(D2D1::ColorF(1, 1, 1, a));
            rt_->DrawText(r.title.c_str(), (UINT32)r.title.size(), fontNotifTitle_.Get(),
                          D2D1::RectF(g.textL, titleTop, g.textL + tw, titleTop + 20.0f), brush_.Get(), opt);
        }
        if (hasBody && fontNotifBody_) {
            brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.62f * a));
            rt_->DrawText(r.body.c_str(), (UINT32)r.body.size(), fontNotifBody_.Get(),
                          D2D1::RectF(g.textL, cy, g.textL + tw, cy + 20.0f), brush_.Get(), opt);
        }
        if (fontUnreadAge_ && !r.age.empty()) {
            brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.42f * a));
            rt_->DrawText(r.age.c_str(), (UINT32)r.age.size(), fontUnreadAge_.Get(),
                          D2D1::RectF(g.ageL, titleTop, g.ageL + unread::LIST_AGE_W, titleTop + 20.0f), brush_.Get());
        }
    }
}

// ---------------------------------------------------------------------
// Morph: the pill while it is growing out of the top edge (Blister.h). ONE outline for the whole range, so
// there is no hand-off between a "blister" and a "notch":
//   * meniscus: concave arcs that meet the screen edge tangentially (no sharp corner where it touches the top);
//     at full size they are exactly the notch's flare radius, earlier they are taller and stretch toward the cursor,
//   * walls, flat bottom, and bottom corners whose radius goes from "egg" (half the width, so no flat bottom) to the
//     notch's corner radius as `fill` goes 0 -> 1,
//   * `lean` slides the bottom toward the cursor, which skews the bulb like a drop being pulled.
// At fill = 1, lean = 0 this traces the same path as drawPill. The soft edge is several inflated copies at low alpha
// (the DC render target has no blur effect); it fades out as the pill becomes crisp.
ComPtr<ID2D1PathGeometry> Renderer::makeMorphPath(const FrameParams& p, const MorphView& m, float cx, float grow) {
    const float k = 0.5523f;                                    // quarter-ellipse Bezier constant
    auto lerp = [](float a, float b, float t) { return a + (b - a) * t; };
    const float fill = std::clamp(m.fill, 0.0f, 1.0f);

    // base (un-inflated) geometry
    const float rfFull = std::min(FLARE_R, p.h / 3.0f);
    const float rFull  = std::max(0.0f, std::min({ (float)p.r, p.h - rfFull, p.w / 2.0f }));
    const float fv0    = lerp(p.h * 0.42f, rfFull, fill);                      // vertical extent of the meniscus
    const float rbx0   = std::min(p.w / 2.0f, lerp(p.w / 2.0f, rFull, fill)); // bottom-corner radius, horizontal
    const float rby0   = std::clamp(lerp(p.h - fv0, rFull, fill), 0.0f, std::max(0.0f, p.h - fv0));
    const float lf     = std::clamp(m.lean / blister::MAX_LEAN, -1.0f, 1.0f);
    const float stretch = fv0 * (1.0f + 0.15f * (1.0f - fill));            // flares are a touch wider than tall while bulge-like
    const float flL0 = stretch * (1.0f + 0.6f * (1.0f - fill) * std::max(0.0f, -lf));   // the side facing the cursor reaches further
    const float flR0 = stretch * (1.0f + 0.6f * (1.0f - fill) * std::max(0.0f, lf));

    // inflate by `grow` for the soft-edge copies
    const float hw  = p.w / 2.0f + grow;
    const float h   = p.h + grow * 0.8f;
    const float fv  = fv0 + grow * 0.5f;
    const float flL = flL0 + grow * 0.5f, flR = flR0 + grow * 0.5f;
    const float rbx = std::min(hw, rbx0 + grow);
    const float rby = std::clamp(rby0 + grow * 0.8f, 0.0f, std::max(0.0f, h - fv));
    const float lean = std::clamp(m.lean, -0.6f * rbx, 0.6f * rbx);

    const float fb  = std::max(0.0f, hw - rbx);                 // half-length of the flat bottom (0 for a pure bulge)
    const float bx  = cx + lean;
    const float bxL = bx - fb, bxR = bx + fb;
    const float eL  = std::max(1.0f, bxL - (cx - hw));          // real horizontal extents of the two bottom arcs
    const float eR  = std::max(1.0f, (cx + hw) - bxR);
    const float yS  = h - rby;                                  // where the walls end and the bottom arcs begin

    ComPtr<ID2D1PathGeometry> g;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(d2dFactory_->CreatePathGeometry(g.GetAddressOf()))) return nullptr;
    if (FAILED(g->Open(sink.GetAddressOf()))) return nullptr;
    auto bez = [&](float x1, float y1, float x2, float y2, float x3, float y3) {
        D2D1_BEZIER_SEGMENT seg = D2D1::BezierSegment(D2D1::Point2F(x1, y1), D2D1::Point2F(x2, y2), D2D1::Point2F(x3, y3));
        sink->AddBezier(&seg);
    };
    sink->BeginFigure(D2D1::Point2F(cx - hw - flL, 0.0f), D2D1_FIGURE_BEGIN_FILLED);
    bez(cx - hw - flL + flL * k, 0.0f,  cx - hw, fv * (1.0f - k),  cx - hw, fv);              // left meniscus: screen edge -> wall
    if (yS > fv + 0.01f) sink->AddLine(D2D1::Point2F(cx - hw, yS));                          // left wall
    bez(cx - hw, yS + rby * k,          bxL - eL * k, h,           bxL, h);                   // bottom-left corner
    if (fb > 0.01f) sink->AddLine(D2D1::Point2F(bxR, h));                                    // flat bottom
    bez(bxR + eR * k, h,                cx + hw, yS + rby * k,     cx + hw, yS);              // bottom-right corner
    if (yS > fv + 0.01f) sink->AddLine(D2D1::Point2F(cx + hw, fv));                          // right wall
    bez(cx + hw, fv * (1.0f - k),       cx + hw + flR - flR * k, 0.0f, cx + hw + flR, 0.0f);  // right meniscus: wall -> screen edge
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    if (FAILED(sink->Close())) return nullptr;
    return g;
}

void Renderer::drawMorph(const FrameParams& p, float cx) {
    const MorphView& m = *p.morph;
    if (p.h < 0.5f || p.w < 1.0f || m.alpha < 0.02f) return;
    if (m.soft > 0.02f) {
        const int N = 5;
        const float R = 0.6f + m.soft * 3.2f;                   // penumbra width: wide while faint, tight once solid
        for (int i = N; i >= 1; --i) {                           // outermost first; overlaps build a smooth falloff
            ComPtr<ID2D1PathGeometry> g = makeMorphPath(p, m, cx, R * (float)i / (float)N);
            if (!g) return;
            brush_->SetColor(rgba(p.color, m.alpha * m.soft * 0.17f));
            rt_->FillGeometry(g.Get(), brush_.Get());
        }
    }
    if (ComPtr<ID2D1PathGeometry> core = makeMorphPath(p, m, cx, 0.0f)) {
        brush_->SetColor(rgba(p.color, m.alpha));
        rt_->FillGeometry(core.Get(), brush_.Get());
    }
}

// ---------------------------------------------------------------------
// Suggestions -- geometry comes from SuggestCard.h, shared with Overlay's hit-testing.

float Renderer::measureChip(const std::wstring& label) {
    if (label.empty() || !fontSgChip_ || !dwriteFactory_) return 0.0f;
    ComPtr<IDWriteTextLayout> l;
    if (FAILED(dwriteFactory_->CreateTextLayout(label.c_str(), (UINT32)label.size(), fontSgChip_.Get(), 10000.0f, 40.0f, l.GetAddressOf())) || !l)
        return 0.0f;
    DWRITE_TEXT_METRICS m{};
    l->GetMetrics(&m);
    return m.width;
}

namespace {
// The colour a kind's glyph tile wears (Apple system colours).
RGB tileColorOf(sg::Kind k) {
    switch (k) {
        case sg::Kind::Code:     return RGB{ 52, 199, 89 };
        case sg::Kind::Download: return RGB{ 10, 132, 255 };
        case sg::Kind::Paste:    return RGB{ 255, 159, 10 };
        case sg::Kind::Play:     return RGB{ 255, 45, 85 };
        case sg::Kind::App:      return RGB{ 175, 82, 222 };
        case sg::Kind::Reply:    break;
    }
    return RGB{ 88, 101, 242 };
}
}

// One icon family, one stroke weight (about 1/9 of the glyph), round caps and joins. `s` is the glyph's half-size in px;
// everything is drawn in a -1..1 box around (cx, cy), optically centred (the triangle sits a hair right, the tray a hair low).
void Renderer::drawGlyph(sg::Glyph g, float cx, float cy, float s, const D2D1_COLOR_F& col) {
    if (s < 2.0f || col.a < 0.01f || !d2dFactory_) return;
    brush_->SetColor(col);
    const float sw = std::max(1.3f, s * 0.24f);
    auto P = [&](float x, float y) { return D2D1::Point2F(cx + x * s, cy + y * s); };

    auto strokePath = [&](std::initializer_list<D2D1_POINT_2F> pts) {
        ComPtr<ID2D1PathGeometry> geo;
        if (FAILED(d2dFactory_->CreatePathGeometry(geo.GetAddressOf()))) return;
        ComPtr<ID2D1GeometrySink> sink;
        if (FAILED(geo->Open(sink.GetAddressOf()))) return;
        bool first = true;
        for (const auto& pt : pts) {
            if (first) { sink->BeginFigure(pt, D2D1_FIGURE_BEGIN_HOLLOW); first = false; } else sink->AddLine(pt);
        }
        sink->EndFigure(D2D1_FIGURE_END_OPEN);
        sink->Close();
        rt_->DrawGeometry(geo.Get(), brush_.Get(), sw, roundJoinStyle_.Get());
    };
    auto star = [&](float mx, float my, float r) {          // four-point sparkle, concave sides
        ComPtr<ID2D1PathGeometry> geo;
        if (FAILED(d2dFactory_->CreatePathGeometry(geo.GetAddressOf()))) return;
        ComPtr<ID2D1GeometrySink> sink;
        if (FAILED(geo->Open(sink.GetAddressOf()))) return;
        const float k = 0.16f * r;
        sink->BeginFigure(P(mx, my - r), D2D1_FIGURE_BEGIN_FILLED);
        sink->AddQuadraticBezier(D2D1::QuadraticBezierSegment(P(mx + k, my - k), P(mx + r, my)));
        sink->AddQuadraticBezier(D2D1::QuadraticBezierSegment(P(mx + k, my + k), P(mx, my + r)));
        sink->AddQuadraticBezier(D2D1::QuadraticBezierSegment(P(mx - k, my + k), P(mx - r, my)));
        sink->AddQuadraticBezier(D2D1::QuadraticBezierSegment(P(mx - k, my - k), P(mx, my - r)));
        sink->EndFigure(D2D1_FIGURE_END_CLOSED);
        sink->Close();
        rt_->FillGeometry(geo.Get(), brush_.Get());
    };

    switch (g) {
        case sg::Glyph::Message: {                           // speech bubble with a tail at the bottom left
            rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - s, cy - 0.78f * s, cx + s, cy + 0.50f * s), 0.52f * s, 0.52f * s), brush_.Get());
            ComPtr<ID2D1PathGeometry> geo;
            if (SUCCEEDED(d2dFactory_->CreatePathGeometry(geo.GetAddressOf()))) {
                ComPtr<ID2D1GeometrySink> sink;
                if (SUCCEEDED(geo->Open(sink.GetAddressOf()))) {
                    sink->BeginFigure(P(-0.62f, 0.30f), D2D1_FIGURE_BEGIN_FILLED);
                    sink->AddLine(P(-0.86f, 0.92f));
                    sink->AddLine(P(-0.12f, 0.46f));
                    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                    sink->Close();
                    rt_->FillGeometry(geo.Get(), brush_.Get());
                }
            }
            break;
        }
        case sg::Glyph::Code:                                // < >
            strokePath({ P(-0.30f, -0.62f), P(-0.92f, 0.0f), P(-0.30f, 0.62f) });
            strokePath({ P(0.30f, -0.62f), P(0.92f, 0.0f), P(0.30f, 0.62f) });
            break;
        case sg::Glyph::Download:                            // arrow into a tray
            strokePath({ P(0.0f, -0.86f), P(0.0f, 0.34f) });
            strokePath({ P(-0.50f, -0.16f), P(0.0f, 0.38f), P(0.50f, -0.16f) });
            strokePath({ P(-0.82f, 0.88f), P(0.82f, 0.88f) });
            break;
        case sg::Glyph::Paste: {                             // clipboard
            const float w = sw;
            rt_->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - 0.70f * s, cy - 0.60f * s, cx + 0.70f * s, cy + 0.92f * s), 0.28f * s, 0.28f * s),
                                      brush_.Get(), w, roundJoinStyle_.Get());
            rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - 0.36f * s, cy - 0.92f * s, cx + 0.36f * s, cy - 0.36f * s), 0.20f * s, 0.20f * s), brush_.Get());
            break;
        }
        case sg::Glyph::Play: {                              // rounded triangle, nudged right so it looks centred
            ComPtr<ID2D1PathGeometry> geo;
            if (SUCCEEDED(d2dFactory_->CreatePathGeometry(geo.GetAddressOf()))) {
                ComPtr<ID2D1GeometrySink> sink;
                if (SUCCEEDED(geo->Open(sink.GetAddressOf()))) {
                    sink->BeginFigure(P(-0.42f, -0.74f), D2D1_FIGURE_BEGIN_FILLED);
                    sink->AddLine(P(0.84f, 0.0f));
                    sink->AddLine(P(-0.42f, 0.74f));
                    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                    sink->Close();
                    rt_->FillGeometry(geo.Get(), brush_.Get());
                    rt_->DrawGeometry(geo.Get(), brush_.Get(), sw * 0.8f, roundJoinStyle_.Get());   // soften the corners
                }
            }
            break;
        }
        case sg::Glyph::Sparkle:                             // the big star and its small companion
            star(-0.18f, 0.12f, 0.92f);
            star(0.74f, -0.66f, 0.40f);
            break;
    }
}

// A squircle tile in the kind's colour with the glyph in white: the same shape language as the app icons.
void Renderer::drawGlyphTile(sg::Glyph g, float cx, float cy, float side, RGB tile, float alpha) {
    if (alpha < 0.01f) return;
    const float half = side / 2.0f;
    brush_->SetColor(rgba(tile, alpha));
    fillSquircle(cx - half, cy - half, cx + half, cy + half, side * 0.30f, brush_.Get());
    drawGlyph(g, cx, cy, side * 0.27f, D2D1::ColorF(1, 1, 1, alpha));
}

// The hub's sparkle: a soft white star with the number of waiting suggestions. Only on the plain hover pill.
void Renderer::drawSuggestSpark(const FrameParams& p, float x0, float pillH) {
    const SuggestSparkView& v = *p.spark;
    const float a = std::clamp(v.alpha, 0.0f, 1.0f);
    if (a < 0.02f || v.count <= 0) return;
    const sg::SparkGeom g = sg::spark(x0, pillH);
    const float pop = 1.0f + 0.22f * std::clamp(v.pulse, 0.0f, 1.0f);
    if (v.hot) {
        brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.12f * a));
        rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(g.hit.l, g.cy - 11.0f, g.hit.r, g.cy + 11.0f), 11.0f, 11.0f), brush_.Get());
    }
    const float gx = v.count > 1 ? g.cx - 5.0f : g.cx;
    drawGlyph(sg::Glyph::Sparkle, gx, g.cy, g.size * 0.5f * pop, D2D1::ColorF(1.0f, 1.0f, 1.0f, (v.hot ? 1.0f : 0.86f) * a));
    if (v.count > 1 && fontUnreadCount_) {
        const std::wstring n = std::to_wstring(std::min(v.count, 9));
        brush_->SetColor(D2D1::ColorF(1, 1, 1, (v.hot ? 1.0f : 0.8f) * a));
        rt_->DrawText(n.c_str(), (UINT32)n.size(), fontUnreadCount_.Get(),
                      D2D1::RectF(g.cx + 3.0f, g.cy - 10.0f, g.cx + 20.0f, g.cy + 10.0f), brush_.Get());
    }
}

// The card: one row per suggestion. Reply rows: sender picture, sender, the message, and the suggested replies as chips
// underneath (the first in Apple blue). Action rows (code / download / paste / play): a coloured glyph tile, a title, a
// line of detail, and the buttons on the right. While the cursor is on a chip, the detail line says why it was suggested.
void Renderer::drawSuggest(const FrameParams& p, float x0, float y0, float x1, float y1) {
    (void)y1;
    if (!p.sugg) return;
    const SuggestView& v = *p.sugg;
    const float a = p.content_alpha;
    if (a < 0.01f) return;
    const D2D1_DRAW_TEXT_OPTIONS opt = (D2D1_DRAW_TEXT_OPTIONS)(D2D1_DRAW_TEXT_OPTIONS_CLIP | 0x4 /*ENABLE_COLOR_FONT*/);

    if (v.peek) {                                            // Pulse tier: a tile with the kind's glyph and one word
        if ((x1 - x0) < 60.0f) return;
        const float cy = (p.h) / 2.0f;
        const float tile = std::min(18.0f, p.h - 8.0f);
        if (tile < 8.0f) return;
        const sg::Kind k = v.peekKind;
        drawGlyphTile(sg::glyphOf(k), x0 + 8.0f + tile / 2.0f, cy, tile, tileColorOf(k), a);
        if (fontUnreadCount_ && !v.peekText.empty()) {
            brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.92f * a));
            rt_->DrawText(v.peekText.c_str(), (UINT32)v.peekText.size(), fontUnreadCount_.Get(),
                          D2D1::RectF(x0 + 8.0f + tile + 6.0f, cy - 10.0f, x1 - 6.0f, cy + 10.0f), brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }
        return;
    }
    if ((x1 - x0) < 200.0f || v.rows.empty()) return;

    const sg::CardGeom g = sg::layout(x0, x1, v.specs, v.maxH);
    const D2D1_COLOR_F blue = D2D1::ColorF(0.04f, 0.52f, 1.0f, 1.0f);
    const float d = sg::ICON;

    for (int i = 0; i < g.shown && i < (int)v.rows.size(); ++i) {
        const SuggestRowView& r = v.rows[(size_t)i];
        const sg::RowGeom& rg = g.rows[(size_t)i];
        const float headH = v.specs[(size_t)i].stacked ? sg::HEAD_H : sg::ACTION_H;

        if (r.hotHead) {
            brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.07f * a));
            rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(rg.row.l + 6.0f, rg.row.t, rg.head.r - 2.0f, rg.row.t + headH), 12.0f, 12.0f), brush_.Get());
        }

        // leading picture
        const float ax = (rg.icon.l + rg.icon.r) / 2.0f, ay = rg.cy;
        if (v.specs[(size_t)i].stacked) {
            const bool haveAvatar = r.avatar && !r.avatar->bgra.empty();
            const bool haveIcon = r.appIcon && !r.appIcon->bgra.empty();
            if (haveAvatar) {
                drawCircleImage(*r.avatar, ax, ay, d / 2.0f, a);
            } else if (haveIcon) {
                drawRoundedImage(*r.appIcon, ax, ay, d / 2.0f, d * 0.30f, a);
            } else {
                brush_->SetColor(rgba(r.color, a));
                rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(ax, ay), d / 2.0f, d / 2.0f), brush_.Get());
                if (fontNotifInitial_) {
                    brush_->SetColor(D2D1::ColorF(1, 1, 1, a));
                    wchar_t ch[2] = { r.initial, 0 };
                    rt_->DrawText(ch, 1, fontNotifInitial_.Get(), D2D1::RectF(ax - d / 2, ay - d / 2, ax + d / 2, ay + d / 2), brush_.Get());
                }
            }
            if (haveAvatar && haveIcon) {                     // the app on the picture's corner
                const float half = 7.5f, bx = ax + d * 0.36f, by = ay + d * 0.36f, ring = half + 1.8f;
                brush_->SetColor(rgba(p.color, a));
                rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(bx - ring, by - ring, bx + ring, by + ring), ring * 0.45f, ring * 0.45f), brush_.Get());
                drawRoundedImage(*r.appIcon, bx, by, half, half * 0.42f, a);
            }
        } else {
            drawGlyphTile(r.glyph, ax, ay, d, tileColorOf(r.kind), a);
        }

        // title + detail (one line each, already cut to the column)
        const float tw = sg::textWidthOf(rg);
        if (!r.title.empty() && fontNotifTitle_) {
            brush_->SetColor(D2D1::ColorF(1, 1, 1, a));
            rt_->DrawText(r.title.c_str(), (UINT32)r.title.size(), fontNotifTitle_.Get(),
                          D2D1::RectF(rg.textL, rg.titleY, rg.textL + tw, rg.titleY + 20.0f), brush_.Get(), opt);
        }
        if (!r.subtitle.empty() && fontNotifBody_) {
            brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.62f * a));
            rt_->DrawText(r.subtitle.c_str(), (UINT32)r.subtitle.size(), fontNotifBody_.Get(),
                          D2D1::RectF(rg.textL, rg.subY, rg.textL + tw, rg.subY + 20.0f), brush_.Get(), opt);
        }

        // chips: the first is the primary action (blue), the rest are quiet
        for (size_t k = 0; k < rg.chips.size() && k < r.chips.size(); ++k) {
            const sg::R& c = rg.chips[k];
            const bool hot = r.chips[k].hot;
            if (k == 0) { D2D1_COLOR_F f = blue; f.a = (hot ? 1.0f : 0.92f) * a; brush_->SetColor(f); }
            else        brush_->SetColor(D2D1::ColorF(1, 1, 1, (hot ? 0.24f : 0.13f) * a));
            fillSquircle(c.l, c.t, c.r, c.b, c.h() * 0.5f, brush_.Get());
            if (fontSgChip_ && !r.chips[k].label.empty()) {
                brush_->SetColor(D2D1::ColorF(1, 1, 1, a));
                rt_->DrawText(r.chips[k].label.c_str(), (UINT32)r.chips[k].label.size(), fontSgChip_.Get(),
                              D2D1::RectF(c.l + 6.0f, c.t, c.r - 6.0f, c.b), brush_.Get(), opt);
            }
        }
    }
}


// ---- Handoff (see Handoff.h) -------------------------------------------------------------------------------------------
// A soft white glow that blooms around the open pill and fades: stacked rounded rects, alpha falling off with distance.
void Renderer::drawHandoffGlow(const FrameParams& p, float x0, float y0, float x1, float y1) {
    const float g = p.hand->glow, spread = 26.0f;
    for (int i = 12; i >= 1; --i) {
        const float f = (float)i / 12.0f, e = spread * f * (0.55f + 0.45f * g);
        const float a = 0.17f * g * (1.0f - f) * (1.0f - f) + 0.012f * g;
        brush_->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, a));
        rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x0 - e, y0, x1 + e, y1 + e), p.r + e, p.r + e), brush_.Get());
    }
    // a brief bright rim right at the edge, like the HomePod handoff shimmer
    brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.55f * g));
    rt_->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x0 + .5f, y0, x1 - .5f, y1 - .5f), p.r, p.r), brush_.Get(), 1.5f);
}

