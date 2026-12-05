#pragma once
// Renderer.h -- draws one frame of the notch pill into an off-screen,
// per-pixel-alpha DIB section using Direct2D's DC render target. Overlay
// then hands that DIB straight to UpdateLayeredWindow. This replaces the
// Python build's PIL-draw -> GL-texture-blit pipeline with a native
// equivalent that doesn't need OpenGL at all: ID2D1DCRenderTarget +
// UpdateLayeredWindow is the standard, simplest way to get a borderless,
// real-alpha, GDI-free window on Windows.

#include <windows.h>
#include <d2d1.h>
#include <d2d1helper.h>
#include <dwrite.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <string>
#include <vector>
#include <initializer_list>
#include <optional>
#include <unordered_map>
#include <memory>
#include "Constants.h"
#include "ImageData.h"
#include "Squircle.h"
#include "SuggestCard.h"
#include "Pull.h"
#include "PullIcon.h"
#include "Handoff.h"

using Microsoft::WRL::ComPtr;

struct TrayChipView {
    std::wstring label;      // filename (elided)
    HICON icon = nullptr;    // jumbo shell icon, may be null
    bool selected = false;
    bool clipboard_badge = false;
};

struct PlayerSnapshot {
    bool playing = false;
    std::wstring title, artist;
    double position = 0.0, duration = 0.0;
    ComPtr<IWICBitmapSource> art; // album art, may be null
    RGB accent{210, 210, 215};
    int hoverBtn = 0;             // 0 none, 1 prev, 2 play/pause, 3 next  (cursor over it)
    bool pressBtn = false;        // left button is down on hoverBtn
};

// A notification popup (see Overlay::showNotification). Images are optional; text is already cut to fit.
struct NotifView {
    std::shared_ptr<const ImageData> avatar, appIcon;
    wchar_t initial = L'?';           // stands in for a missing avatar
    RGB initialColor{90, 110, 200};
    std::wstring title, body;
    float avatar_t = 0.0f;            // 0..~1.08: the picture's zoom-in (overshoots slightly)
};

// ---- unread notifications (see UnreadCenter.h) ----
struct UnreadIconView {                  // one app in the compact chip
    std::shared_ptr<const ImageData> image;   // the app's icon (may be null)
    wchar_t initial = L'?';                   // stands in when there is no icon
    RGB color{90, 110, 200};
};
struct VoiceCallView {                   // content == "voicecall": the Claude voice-call pill (see CallPillGeom.h)
    std::wstring status;                 // "Listening", "Claude", "Calling\u2026" ...
    std::wstring timer;                  // "00:42" ("" while connecting)
    float level = 0.0f;                  // 0..1: how loud the call is right now (drives the orb swell and the bars)
    bool speaking = false;               // Claude is talking (purple bars) as opposed to you (green)
    bool muted = false;
    bool hangHot = false, muteHot = false;   // the cursor is on that button
    double time = 0;
};
struct UnreadChipView {                  // compact hover indicator: overlapping icons + "+N"
    std::vector<UnreadIconView> icons;   // newest app first, at most 3
    std::wstring label;                  // "+5"
    float alpha = 0.0f;                  // rides the pill's opening spring
    float pulse = 0.0f;                  // 1 -> 0 after a new arrival (little pop)
    bool hot = false;                    // cursor over it
};
struct UnreadRowView {                   // one notification in the expanded list
    std::shared_ptr<const ImageData> avatar, appIcon;
    wchar_t initial = L'?';
    RGB color{90, 110, 200};
    std::wstring title, body, age;       // already cut to fit
    bool hot = false;
};
struct UnreadListView {
    std::wstring header;                 // "Notifications" (+ " - 2 more")
    std::vector<UnreadRowView> rows;
};

// ---- suggestions (see SuggestCard.h / Suggest.h) ----
struct SuggestChipView { std::wstring label; bool hot = false; };
struct SuggestRowView {
    sg::Kind kind = sg::Kind::Reply;
    sg::Glyph glyph = sg::Glyph::Sparkle;
    std::shared_ptr<const ImageData> avatar, appIcon;   // replies / codes: the sender and the app
    wchar_t initial = L'?';
    RGB color{90, 110, 200};                            // initial's disc
    std::wstring title, subtitle;                       // already cut to fit (subtitle = the hovered chip's "why" while one is hot)
    bool hotHead = false;                               // cursor over the avatar/text (click opens the chat)
    std::vector<SuggestChipView> chips;
};
struct SuggestView {
    bool peek = false;                                  // the small "something is here" pill instead of the card
    sg::Kind peekKind = sg::Kind::Reply;
    std::wstring peekText;
    float peekMore = 0.0f;                              // 1 when more than one suggestion is waiting
    float maxH = 260.0f;
    std::vector<sg::RowSpec> specs;                     // the same specs Overlay hit-tests with
    std::vector<SuggestRowView> rows;
};
struct SuggestSparkView {                               // hover hub: sparkle + count
    float alpha = 0.0f;                                 // rides the pill's opening spring
    float pulse = 0.0f;                                 // 1 -> 0 after something new arrived
    int count = 0;
    bool hot = false;
};

// ---- Notch Video: one decoded picture of the phone's screen (BGRA, top-down; pointer valid during render()) ----
struct MirrorView {
    const uint8_t* bgra = nullptr;
    int w = 0, h = 0;
    uint64_t seq = 0;      // changes with every new picture; the renderer re-uploads only then
    float cornerFrac = 0.10f;   // the phone's screen corner radius / its width (MirrorLook.h), so corners keep their shape at any size
    float notchW = 0.0f;        // the static notch to draw, as fractions of the screen width; 0 = none (Dynamic Island / home button)
    float notchH = 0.0f;
};

// How to draw the pill while it is growing out of the screen edge (see Blister.h). The pill's size still
// comes from FrameParams::w/h (the same springs as always); this only says how "bulge-like" it still is.
// At fill = 1, soft = 0, lean = 0 the outline is the ordinary notch.
struct MorphView {
    float fill = 1.0f;    // 0 = soft bulge (egg-round bottom, stretched flares), 1 = the regular notch
    float soft = 0.0f;    // 1 = blurry penumbra, 0 = crisp
    float alpha = 1.0f;   // faint while tiny
    float lean = 0.0f;    // px the bottom is drawn toward the cursor (+ = right)
};

// Everything the renderer needs to know to draw one frame. Overlay fills
// this out each tick from its own state + AnimVal outputs.
// Everything RendererPull needs for one frame (the notch's own stretch is already folded into FrameParams::w/h).
struct PullFrame {
    pull::View v;
    bool pill = false;                 // gesture visuals: the tray dislodging from the edge, neck, circle, tile selector
    bool bubble = false;               // the popup the circle turns into
    float bubbleT = 0;                 // 0 = circle-sized .. 1 = full popup (overshoots a little)
    float bFromX = 0, bFromY = 0;      // where it grew from (centre of the circle at the moment you let go)
    float bFromW = 68.0f, bFromH = 68.0f, bFromR = 34.0f;   // ... and its size / corner radius then
    float bCx = 0, bCy = 0;            // where it ends up
    int   bubbleTile = 0;
    float mcSwitch = 0;                // Settings popup: Mission Control switch, 0 = off .. 1 = on (animated; may overshoot a hair)
    int   settingsPage = 0;            // Settings popup: which sidebar section is open (pull::SettingsPage)
    bool  bubbleOnly = false;          // the popup's own window: draw just the popup (no notch) on a cleared canvas
    bool  mcWinVisible = false, mcScreenMain = false;   // Mission Control: "which windows" = visible only / "which screens" = main only
    int   monitors = 1;                // how many monitors Windows reports (for the "which screens" hint)
    bool  closeHot = false;            // the cursor is over the red close dot (it shows its x)
    bool  hkCapturing = false;         // Settings popup: waiting for the user to press a new Mission Control shortcut
    std::wstring hkText;               // ... the current shortcut, e.g. "Alt + R"
    std::wstring hkNote;               // ... a short message under the shortcut label ("Already in use"), empty = none
    bool  notchIsland = false; int notchWidthPct = 100;   // Settings > Notch: shape (false = notch, true = island) and width in percent
    float genSwitch[4] = { 0, 0, 0, 0 };  // Settings > General: the switches (pull::GenRow), 0 = off .. 1 = on (animated)
    // Settings > Developer page (Developer mode)
    bool  devMode = false;             // Developer mode is on: the sidebar lists the Developer page
    float devSwitch[2] = { 0, 0 };     // "Claude backend" / "Remember conversation" switches, 0 = off .. 1 = on (animated)
    std::wstring claudeInfo;           // the account row's second line: "Linked \u00b7 ready", "Not linked", ...
    std::wstring claudeNote;           // the small print under the card (two short lines)
    std::wstring claudeButton;         // the account row's button: "Link" / "Unlink" / "Cancel" (empty = no button)
    bool  claudeUsable = false;        // the backend can run at all (WebView2 present); the rows dim when not
    // Settings > Handoff page
    float hoPinch = 1;                 // "Screen pinch" switch, 0 = off .. 1 = on (animated)
    int   hoStep = 0;                  // 0 = overview, 1..3 = the NFC-tag guide
    bool  hoConnected = false;         // an iPhone is connected over AirPlay right now (the guide's last step turns green)
    std::wstring hoName;               // the name the iPhone lists in AirPlay ("Notch")
    // Settings > Tray page
    std::wstring trayDir;              // the tray's folder (shown elided)
    bool  trayHkCapturing = false;     // recording the tray shortcut (instead of the Mission Control one)
    std::wstring trayHkText;           // ... the tray shortcut, e.g. "Alt + T"
    float shareSwitch = 0;             // "Share this tray": 0 = off .. 1 = on (animated)
    std::wstring shareInfo;            // under the switch: "Other PCs connect to 192.168.1.20 \u00b7 code 482913"
    std::wstring ipText, codeText;     // the connect fields as typed
    int   fieldFocus = 0;              // 0 none, 1 address field, 2 code field (typing goes there)
    bool  connected = false;           // using another PC's tray right now
    std::wstring connStatus;           // "Connected \u00b7 192.168.1.20", "Wrong code", ...
    std::wstring trayNote;             // short message on the folder row ("Disconnect first")
    std::optional<RECT> probe;         // near-invisible hit area so Windows will offer the window an OLE file drag
};

struct FrameParams {
    float w = 0, h = 0, r = 0; // float: sub-pixel edges glide instead of stepping a whole pixel
    RGB color{0, 0, 0};
    std::optional<std::wstring> content; // "call" | "music" | "notif" | "typing" | "reply" | "tray" | "player"
    float content_alpha = 1.0f;

    std::vector<std::wstring> text_lines; // typing / reply text, wrapped
    bool cursor_on = false;
    float caret_alpha = 0.0f;         // soft-blinking caret, 0..1

    float assistant_orb = 0;          // >0: the docked assistant's orb is drawn in the middle of the open pill (alpha)
    double assistant_time = 0;
    int tray_badge = 0;               // 0 = hidden
    std::vector<TrayChipView> tray_files;
    bool tray_hot = false;
    std::vector<int> tray_selected;   // indices into tray_files
    std::optional<RECT> tray_rubber_rect;

    std::optional<std::vector<float>> music_bar_levels;
    RGB music_bar_color{210, 210, 215};
    std::optional<std::vector<float>> mini_vis_levels;
    RGB mini_vis_color{210, 210, 215};
    std::shared_ptr<const ImageData> mini_app_icon;   // the app that is playing (left side of the hover pill)
    float mini_vis_alpha = 1.0f;                       // rides the pill's opening spring

    std::optional<PlayerSnapshot> player;
    std::optional<NotifView> notif;   // content == "notify"
    std::optional<MorphView> morph;             // set while the pill is still bulge-like: replaces drawPill
    std::optional<UnreadChipView> unread_chip;  // hover: drawn when there is no other content
    std::optional<UnreadListView> ulist;        // content == "unreadlist"
    std::optional<SuggestView> sugg;            // content == "suggest"
    std::optional<MirrorView> mirror;           // content == "mirror"
    std::optional<VoiceCallView> voice;         // content == "voicecall"
    std::optional<SuggestSparkView> spark;      // hover: drawn when there is no other content

    std::optional<HandoffView> hand;            // the white glow around the player right after a handoff
    std::optional<PullFrame> pull;              // pull-down gesture + popup (RendererPull.cpp)

    std::optional<std::wstring> debug_str;
};

class Renderer {
public:
    bool init(HWND hwnd);
    void shutdown();

    // Renders `p` into the internal DIB and returns the DC + bitmap size
    // ready for UpdateLayeredWindow (caller selects hbitmap into a memory
    // DC of its own, or reuses GetMemDC()).
    void render(const FrameParams& p);

    HDC memDC() const { return memDC_; }
    SIZE size() const { return { WINDOW_W, WINDOW_H }; }

    // Width in px of `text` in the input font (trailing spaces ignored) -- used for real word-wrapping.
    float measureWidth(const std::wstring& text);

    // Cuts `s` so it fits `maxW` in the notification title/body font, ending in "..." when it had to be cut.
    std::wstring fitNotifText(const std::wstring& s, bool title, float maxW);

    // Width in px of a suggestion chip's label (same font the chip is drawn with).
    float measureChip(const std::wstring& label);

private:
    void ensureDeviceResources();
    void drawPill(const FrameParams& p, float cx, float x0, float y0, float x1, float y1);
    void drawFlaredCorners(float x0, float x1, float y0, float rf, const D2D1_COLOR_F& color);
    void drawTypingOrReply(const FrameParams& p, float x0, float y0, float x1, float y1);
    void drawTray(const FrameParams& p, float x0, float y0, float x1, float y1);
    void drawHandoffGlow(const FrameParams& p, float x0, float y0, float x1, float y1);
    void drawPlayer(const FrameParams& p, float x0, float y0, float x1, float y1);
    void drawCallOrNotif(const FrameParams& p, float x0, float y0, float x1, float y1);
    void drawVoiceCall(const FrameParams& p, float x0, float y0, float x1, float y1);
    void drawMusicBars(float x0, float y0, float x1, float y1, const std::vector<float>& levels, RGB color);
    void drawMiniVisualizer(float anchorX, float ph, const std::vector<float>& levels, RGB color, float alpha);
    void drawMiniAppIcon(const ImageData& img, float x0, float ph, float alpha);
    ComPtr<ID2D1PathGeometry> makeSquircle(float l, float t, float r, float b, float radius);
    void fillSquircle(float l, float t, float r, float b, float radius, ID2D1Brush* brush);
    void drawTransportButton(int kind, float cx, float cy, bool hot, bool pressed, bool playing, float alpha);
    void drawTrayBadge(float x1, float ph, int count);
    void drawNotify(const FrameParams& p, float x0, float y0, float x1, float y1);
    void drawMorph(const FrameParams& p, float cx);
    ComPtr<ID2D1PathGeometry> makeMorphPath(const FrameParams& p, const MorphView& m, float cx, float grow);
    void drawUnreadChip(const FrameParams& p, float x0, float pillH);
    void drawUnreadList(const FrameParams& p, float x0, float y0, float x1, float y1);
    void drawMirror(const FrameParams& p, float x0, float y0, float x1, float y1);
    void drawSuggest(const FrameParams& p, float x0, float y0, float x1, float y1);
    void drawSuggestSpark(const FrameParams& p, float x0, float pillH);
    void drawGlyph(sg::Glyph g, float cx, float cy, float s, const D2D1_COLOR_F& color);
    void drawGlyphTile(sg::Glyph g, float cx, float cy, float side, RGB tile, float alpha);
    void drawCircleImage(const ImageData& img, float cx, float cy, float r, float alpha);
    void drawRoundedImage(const ImageData& img, float cx, float cy, float half, float radius, float alpha);
    ComPtr<ID2D1Bitmap> bitmapFor(const ImageData& img);
    ComPtr<IDWriteTextLayout> makeLayout(const std::wstring& text, float maxW, bool rtl);
    void drawDebug(const std::wstring& s);
    void drawPull(const FrameParams& p);
    void drawPullGlyph(int tile, float cx, float cy, float u, float a);
    // The selector's / popup's coloured pictures. Full-bleed artwork inside a circle (the way watchOS draws app icons), so there is
    // no squircle-in-a-circle mismatch: the art is designed for the circle.
    void drawPullIcon(int tile, float cx, float cy, float R, float a, float lit = 1.0f);   // lit: 0 resting .. 1 selected
    pullicon::IconSet icons_;                  // the liquid-glass tile bitmaps for this render target
    ID2D1Layer* balloonLayer() ;               // reused every frame (creating a layer per frame is wasted work)
    Microsoft::WRL::ComPtr<ID2D1Layer> balloonLayer_;
    Microsoft::WRL::ComPtr<ID2D1Layer> orbLayer_;
    void drawSettingsBadge(int page, float cx, float cy, float side, float a);    // sidebar: little coloured rounded-square badges
    ComPtr<ID2D1LinearGradientBrush> linGrad(D2D1_POINT_2F p0, D2D1_POINT_2F p1, std::initializer_list<D2D1_GRADIENT_STOP> stops, float opacity);
    // the liquid bridge between the screen edge and the body hanging off it (the same blister PhoneMirror's window uses)
    void fillNeck(const D2D1_COLOR_F& ink, float cxTop, float cxBody, float ty, float bt, float nW, float w1, float sinkMax, float q);
    void fillStub(const D2D1_COLOR_F& ink, float cx, float ty, float h);   // the bulb the edge keeps after the pinch
    ComPtr<ID2D1Bitmap> iconToBitmap(HICON icon, int size);

    ComPtr<ID2D1Factory> d2dFactory_;
    ComPtr<IDWriteFactory> dwriteFactory_;
    ComPtr<IWICImagingFactory> wicFactory_;
    ComPtr<ID2D1DCRenderTarget> rt_;
    ComPtr<ID2D1SolidColorBrush> brush_;
    ComPtr<ID2D1StrokeStyle> roundJoinStyle_;   // round joins/caps for glyph outlines

    HDC memDC_ = nullptr;
    HBITMAP dib_ = nullptr;
    HBITMAP oldBmp_ = nullptr;
    void* dibBits_ = nullptr;

    ComPtr<IDWriteTextFormat> fontMono_;
    ComPtr<IDWriteTextFormat> fontMonoSmall_;
    ComPtr<IDWriteTextFormat> fontSegoe_;
    ComPtr<IDWriteTextFormat> fontIcon_;       // Segoe MDL2 Assets, centred: the call pill's mic / hang-up glyphs (made on first use)
    ComPtr<IDWriteTextFormat> fontInput_;      // Segoe UI, vertically centred in its line box, no wrapping
    ComPtr<IDWriteTextFormat> fontSegoeSemibold_;
    ComPtr<IDWriteTextFormat> fontChip_;
    ComPtr<IDWriteTextFormat> fontTrayLabel_, fontTrayHint_;   // tray chip label / empty-state hint
    ComPtr<IDWriteTextFormat> fontNotifTitle_, fontNotifBody_, fontNotifInitial_;
    ComPtr<IDWriteTextFormat> fontSgChip_;      // suggestion chip label: semibold, centred, one line
    ComPtr<IDWriteTextFormat> fontUnreadCount_, fontUnreadHeader_, fontUnreadAge_, fontUnreadInitial_;
    ComPtr<ID2D1Bitmap> mirrorBmp_;             // the phone's screen: one bitmap, refilled in place (not via imgCache_)
    uint64_t mirrorSeq_ = 0;
    int mirrorW_ = 0, mirrorH_ = 0;
    std::unordered_map<uint64_t, ComPtr<ID2D1Bitmap>> imgCache_; // ImageData::uid -> GPU bitmap

    // HICON -> converted ID2D1Bitmap, so tray chip icons aren't re-converted
    // every frame at 60Hz. Keyed by raw HICON value; Tray.cpp owns icon
    // lifetime (shell jumbo icons are stable per file entry, not recreated
    // per frame), so this is safe to key on the pointer value.
    std::unordered_map<HICON, ComPtr<ID2D1Bitmap>> iconCache_;
};
