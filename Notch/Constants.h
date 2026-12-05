#pragma once
// Constants.h -- ported 1:1 from the numeric constants in notch_overlay.pyw.
// Keep this in sync with the Python file if you tune numbers there.

#include <cstdint>
#include <string>

struct RGB { uint8_t r, g, b; };

// ---- window / canvas -------------------------------------------------
constexpr int WINDOW_W = 900;
constexpr int WINDOW_H = 680;   // tall enough for the phone's screen docked in the notch (see MIRROR_BASE_PORTRAIT)

// ---- per-state pill presets (keys 1-4) --------------------------------
struct StatePreset {
    const wchar_t* name;
    int w, h, r;
    RGB color;
    const wchar_t* content; // nullptr for idle
};

// index 0..3 == keys '1'..'4'
inline const StatePreset STATES[4] = {
    { L"idle",         260, 34, 17, {0,   0,   0},   nullptr   },
    { L"call",         420, 90, 30, {40,  160, 90},  L"call"   },
    { L"music",        460, 90, 30, {150, 70,  160}, L"music"  },
    { L"notification", 380, 70, 26, {200, 120, 40},  L"notif"  },
};

// ---- notch motion (Apple-style springs) ---------------------------------------
// One shape, three springs (width / height / corner radius). Each is a damped
// spring: response = period in seconds (smaller = snappier), damping 1.0 = no
// overshoot. Tuned to the "goo pouring down" look: the width spring is much
// stiffer than the height spring, so the notch spreads sideways almost at once
// while the height pours down behind it.
//   EXPAND  = arriving: slight overshoot (damping < 1) reads as physical mass.
//   COLLAPSE = leaving: no overshoot (damping 1.0) -- a bounce on the way out
//              feels like the UI arguing with you. Height leads, width follows.
constexpr double SPRING_W_EXPAND_RESP   = 0.20, SPRING_W_EXPAND_DAMP   = 0.74;
constexpr double SPRING_H_EXPAND_RESP   = 0.36, SPRING_H_EXPAND_DAMP   = 0.78;
constexpr double SPRING_W_COLLAPSE_RESP = 0.30, SPRING_W_COLLAPSE_DAMP = 1.0;
constexpr double SPRING_H_COLLAPSE_RESP = 0.24, SPRING_H_COLLAPSE_DAMP = 1.0;

// Hover-open is calmer than the big arrivals: essentially no overshoot (damping ~1.0 is what
// SwiftUI calls .smooth), and the height is nearly instant so the motion is the slit parting
// SIDEWAYS rather than a shape growing in every direction.
constexpr double SPRING_HOVER_W_RESP = 0.26, SPRING_HOVER_W_DAMP = 0.97;
constexpr double SPRING_HOVER_H_RESP = 0.16, SPRING_HOVER_H_DAMP = 1.0;

// Content (text, icons) is choreographed separately from the shape: on open it
// waits a beat so it isn't squeezed into a sliver, on close it is gone fast,
// before the shape closes over it.
constexpr double CONTENT_SHOW_S = 0.20, CONTENT_SHOW_DELAY = 0.07;
constexpr double CONTENT_HIDE_S = 0.10;

// ---- hover ----------------------------------------------------------
constexpr float HOVER_SCALE_W = 1.35f;
constexpr int   HOVER_HIT_PADDING = 4;

// ---- active (typing) text field --------------------------------------
constexpr RGB ACTIVE_COLOR = {0, 0, 0};
constexpr int PADDING = 16;
constexpr int FONT_SIZE = 18;
constexpr int LINE_HEIGHT = 26;
constexpr int ACTIVE_MAX_H = 220;
constexpr int HINT_ZONE_W = 56;

// Text box typography. (The lead-in dot / orb is gone; the caret is the "type here" cue.)
constexpr float INPUT_FONT_SIZE = 17.0f;

// ---- sizes -------------------------------------------------------------------------
// First hover is a small, cute pill; the text box is wider so there is room to type.
constexpr double HOVER_W = 200.0, HOVER_H = 30.0;
constexpr double ACTIVE_W = 351.0;

// ---- the notch "splits open" ---------------------------------------------------
// A closed notch is a thin slit, not a half-width pill: opening spreads out from a
// vertical tear at the top edge and closing zips back into it.
constexpr double NOTCH_SLIT_W = 14.0;
constexpr double HOVER_OPEN_GRACE = 0.5; // s: the slit is narrower than the cursor's dwell zone, so hover-exit is ignored this long

// ---- inspect (Alt+;) -----------------------------------------------------------------
// Opens the notch exactly as if the cursor were resting on it (tray badge, mini visualizer ...) with no
// text box. Closes by itself after INSPECT_SECONDS, on Esc, on a click anywhere else, or on a second press.
constexpr double INSPECT_SECONDS = 3.0;
constexpr int    INSPECT_VK = 0xBA;      // VK_OEM_1, the ';' key

// ---- notifications ---------------------------------------------------------------------
// Any Windows toast (Discord, WhatsApp, Brave, system ...) pops out of the notch: it opens small, the
// sender's picture zooms in on the left with the app's icon on its corner, then the notch widens to
// show sender + message on one line each (cut with "..." when too long). Click = open that app/chat.
constexpr bool   NOTIFICATIONS_ENABLED = true;
constexpr bool   AIRPLAY_ENABLED = true;               // iPhone AirPlay receiver (see AirPlayReceiver.h)
constexpr const wchar_t* AIRPLAY_NAME = L"Notch";       // the name the phone shows in its AirPlay list
constexpr bool   AIRPLAY_VIDEO_ENABLED = true;          // iPhone screen mirroring receiver (see AirPlayMirror.h)
constexpr const char* AIRPLAY_VIDEO_NAME = "Notch Video"; // the second AirPlay target: choose it under Screen Mirroring
constexpr int    NOTIF_W = 400, NOTIF_H = 66, NOTIF_R = 30;
constexpr int    NOTIF_START_W = 96;            // the compact notch the picture zooms into, before it widens
constexpr int    NOTIF_PAD = 13, NOTIF_AVATAR = 40, NOTIF_BADGE = 18, NOTIF_TEXT_GAP = 12;
constexpr int    NOTIF_MAX_CHARS = 200;         // hard cap before the width-based "..." cut
constexpr double NOTIF_SECONDS = 5.0;           // on screen (pauses while the cursor is on it)
constexpr double NOTIF_AVATAR_DELAY = 0.08, NOTIF_AVATAR_S = 0.34; // picture zoom: starts / lasts
constexpr double NOTIF_EXPAND_DELAY = 0.24;     // then the notch widens and the text fades in
constexpr double NOTIF_GAP_SECONDS = 0.6;       // breather between two queued notifications
constexpr double NOTIF_STALE_SECONDS = 45.0;    // a queued notification older than this is dropped
constexpr int    NOTIF_QUEUE_MAX = 6;

// ---- reply box --------------------------------------------------------
constexpr RGB REPLY_COLOR = ACTIVE_COLOR;
constexpr int REPLY_W = 480;
constexpr int REPLY_MAX_H = 260;
constexpr double REPLY_MIN_SECONDS = 6.0;
constexpr double REPLY_MAX_SECONDS = 16.0;

// ---- file tray ---------------------------------------------------------
constexpr int DRAG_ZONE_W = 640;
constexpr int DRAG_ZONE_H = 170;
constexpr double TRAY_HOLD_THRESHOLD = 0.16;
constexpr double TRAY_LINGER_SECONDS = 1.4;
constexpr int TRAY_W = 640, TRAY_H = 140, TRAY_R = 28;
constexpr RGB TRAY_COLOR = {0, 0, 0};
constexpr RGB TRAY_COLOR_HOT = {0, 0, 0};
constexpr int DRAG_START_THRESHOLD = 6;
constexpr int CHIP_W = 88, CHIP_H = 100, CHIP_GAP = 12;
constexpr int CHIP_ICON = 38;
constexpr int MAX_VISIBLE_CHIPS = 6;
constexpr int MAX_TRAY_FILES = 40;
constexpr int TRAY_BADGE_ZONE_W = 40;

// ---- top-corner flare ---------------------------------------------------
constexpr float FLARE_R = 7.0f;

// ---- empty tray dashed drop target --------------------------------------
constexpr int DASH_INSET = 10;
constexpr int DASH_LEN = 7, DASH_GAP = 6, DASH_WIDTH = 2;
constexpr int PLUS_SIZE = 13, PLUS_WIDTH = 3;
constexpr float PLUS_HOT_SCALE = 1.25f;

// ---- tray badge (stack icon) --------------------------------------------
constexpr int STACK_SQ = 12;
constexpr int STACK_GAP = 4;
constexpr int TRAY_BADGE_INSET = 22;
constexpr int MINI_VIS_GAP_FROM_BADGE = 34;

// ---- squircles ---------------------------------------------------------------------------------
// 0 = ordinary circular corner, 0.6 = the iOS / Figma "continuous corner" look.
constexpr float SQUIRCLE_SMOOTHING = 0.6f;

// ---- hover-pill music visualiser (app icon left, bouncing gradient bars right) ----------------------
constexpr int   MINI_ICON = 20;            // app icon size in the hover pill
constexpr float MINI_ICON_PAD = 14.0f;     // pill's left edge -> icon
constexpr int   MINI_BARS = 5;
constexpr float MINI_BAR_W = 2.6f, MINI_BAR_GAP = 2.2f;
constexpr float MINI_BAR_MAX_H = 15.0f;    // tallest bar (px)

// ---- expanded music player ----------------------------------------------
constexpr int PLAYER_W = 460, PLAYER_H = 190, PLAYER_R = 34;
constexpr RGB PLAYER_COLOR = {0, 0, 0};
constexpr double PLAYER_LINGER_SECONDS = 2.0;
constexpr int PLAYER_PAD = 20;
constexpr int PLAYER_ART = 64;
constexpr int PLAYER_PROGRESS_H = 4;
constexpr int PLAYER_PROGRESS_HIT_PAD = 10;
constexpr int PLAYER_ICON_GAP = 64;
constexpr int PLAYER_ICON_HIT_R = 22;
constexpr float PLAYER_BTN = 38.0f;   // squircle button size (hover/press background)

// ---- hidden-by-default notch ------------------------------------------------
// The notch is invisible until Alt+L, a top-edge hover, or a popup (reply,
// track change). Hover trigger = top-center strip of the primary monitor.
constexpr int    HOVER_EDGE_PX = 5;          // cursor y in [0, HOVER_EDGE_PX]
constexpr int    HOVER_EDGE_HALF_W = 120;    // +/- from the screen's center
constexpr double HOVER_EDGE_DWELL = 0.15;    // seconds the cursor must rest there
constexpr double ACTIVE_IDLE_SECONDS = 6.0;  // empty text box closes itself after this

// ---- "close blinds" fake sleep -------------------------------------------------
// Blinds motion: the same "goo" idea as the notch, scaled up to the whole desktop.
// Left/right edges are one (fast) spring pair, the bottom edge is a slower spring,
// so the black spreads across every monitor first and pours down behind it.
// Closing is slightly underdamped (crosses the screen edge and is clipped there, so it
// arrives with speed instead of crawling in); retracting is critically damped (no bounce
// on the way out) and the bottom edge leads, folding back up into the top edge.
constexpr double BLINDS_X_OUT_RESP = 0.50, BLINDS_X_OUT_DAMP = 0.85;
constexpr double BLINDS_Y_OUT_RESP = 0.95, BLINDS_Y_OUT_DAMP = 0.85;
constexpr double BLINDS_X_IN_RESP  = 0.42, BLINDS_Y_IN_RESP  = 0.36; // damping 1.0
constexpr double BLINDS_HOLD_SECONDS = 0.6;     // fully black, before monitors power off
constexpr double BLINDS_RETRACT_SECONDS = 0.5;  // Esc/click cancel before power-off
constexpr double BLINDS_WAKE_SECONDS = 0.3;     // overlay retract after waking
constexpr double BLINDS_INPUT_GRACE = 1.5;      // ignore stray input this long after power-off
constexpr double BLINDS_HOOK_LINGER = 0.6;      // keep eating the tail of the wake press

// ---- overlay operating mode ----------------------------------------------
enum class Mode { Idle, Hover, Active, Tray, Player, Reply, Pending, Notify, Mirror };

// ---- Notch Video: the phone's screen, docked in the notch or floating on its own ----------------------
// One number, `scale` (1.0 = default), sizes the view; see MirrorGeom.h. It scales the picture's long side:
constexpr int   MIRROR_BASE_PORTRAIT  = 600;              // a phone held upright: 600 px tall at scale 1
constexpr int   MIRROR_BASE_LANDSCAPE = 760;              // sideways: 760 px wide at scale 1
constexpr double MIRROR_SCALE_MIN = 0.35;                 // smallest the user can drag it to (the maximum is "fits the screen")

// Everything that makes the view look like a phone is a FRACTION of the picture's short side, so it looks identical
// at every size (nothing here is in fixed pixels any more). Per-model corner radius and notch size: see MirrorLook.h.
constexpr double MIRROR_BEZEL_FRAC = 0.018;               // black bezel thickness (was a fixed 8 px, which is fat when small)
constexpr const char* MIRROR_DEFAULT_MODEL = "iPhone12,1"; // used until the phone reports its own model (iPhone 11)

// Resizing works like a normal window: grab any edge or corner of the picture (aspect ratio is always kept).
constexpr int   MIRROR_EDGE_HIT = 8;                      // px: this close to an edge resizes (that is the bezel)
constexpr int   MIRROR_CORNER_HIT = 18;                   // px: this close to two edges at once = a corner
constexpr int   MIRROR_DETACH_PX = 18;                    // drag the docked picture this far and it snaps out of the notch
constexpr int   MIRROR_SNAP_R = 170;                      // let go this close to the notch and the floating view docks again
constexpr int   MIRROR_DECODE_MAX = 1280;                 // decoder output cap (long side, px); the real size follows the window
constexpr int   MIRROR_DECODE_MIN = 480;                  // ... but never below this
constexpr bool  MIRROR_STATS_LOG = true;                  // every 2 s: decode/convert/show fps + timings to the debugger (OutputDebugString)
constexpr bool  MIRROR_VIDEO_HW = true;                    // decode the phone's picture on the graphics card (Direct3D 11 / DXVA); falls back to the CPU by itself if anything fails. false = always CPU

// Sound that comes with the picture (Notch Video). The audio-only "Notch" speaker is separate and unchanged.
constexpr bool   MIRROR_AUDIO_ENABLED = true;             // false: the picture only, like before
constexpr bool   MIRROR_AUDIO_ALAC_ONLY = false;          // false: offer the phone PCM + ALAC + AAC-ELD (iOS sends AAC-ELD for a mirrored screen; AacEld.h decodes it).
                                                          //   true: offer only ALAC/PCM. iOS ignores that and still sends AAC-ELD, so leave this false.
constexpr int    MIRROR_AUDIO_PRIME_MS = 60;              // sound starts after this much has arrived (smaller = closer to the picture, more stutter risk)
constexpr int    MIRROR_AUDIO_MAX_MS = 250;               // if the backlog grows past this, the oldest sound is dropped (stops delay creeping up)
constexpr double MIRROR_AUDIO_DEFAULT_GAIN = 0.5;         // until the phone reports its volume

// ---- suggestions ("it just knows") -----------------------------------------------
// Everything is local: no network, no keys. See Suggest.h for what is watched and what is stored.
constexpr bool   SUGGEST_ENABLED       = true;    // master switch (also "suggestions off/on" in the notch text box)
constexpr bool   LEARN_FROM_TYPING     = true;    // learn how you answer people (short sanitised replies only, encrypted on disk)
constexpr double SUGGEST_TTL_REPLY     = 90.0;    // seconds a reply suggestion stays alive
constexpr double SUGGEST_TTL_CODE      = 120.0;   // "copy code 482913"
constexpr double SUGGEST_TTL_DOWNLOAD  = 180.0;   // "download finished"
constexpr double SUGGEST_TTL_PASTE     = 20.0;    // "paste what you copied?"
constexpr double SUGGEST_TTL_PLAY      = 60.0;    // "play it again?"
constexpr double SUGGEST_SAVE_SECONDS  = 120.0;   // autosave interval when something was learned
constexpr double SUGGEST_CARD_SECONDS  = 9.0;     // a popped suggestion card stays this long (paused while the cursor is on it)
constexpr double SUGGEST_PEEK_SECONDS  = 5.0;     // the small "something is here" pill
constexpr double SUGGEST_HUB_SECONDS   = 4.0;     // the card opened from the hover hub closes this long after the cursor leaves

// ---- notch look (Settings; see NotchSettings.h [notch]) ---------------------------------------------------------
inline double g_notchWidthScale = 1.0;   // 0.70 .. 1.30, applied to every target width
inline bool   g_notchIsland = false;     // false = notch flush with the top edge, true = floating pill
constexpr float ISLAND_GAP = 4.0f;       // px between the screen edge and the island
inline double scaledW(double w) { return w * g_notchWidthScale; }
// The real Dynamic Island's resting size (~126 x 37 pt): a true stadium. The notch keeps its wide, flat hover pill.
constexpr double ISLAND_HOVER_W = 100.0;
inline double hoverW() { return g_notchIsland ? ISLAND_HOVER_W : HOVER_W; }
inline double hoverH() { return HOVER_H; }
// Island vertical span for a notch of height h: the island's BOTTOM is the notch's bottom (the gap is cut from the top, not
// added below). While the pill is still smaller than the hover height it grows from / shrinks to its own centre instead.
inline void islandSpan(float h, float& y0, float& y1) {
    const float g = ISLAND_GAP, hh = (float)HOVER_H;
    if (h >= hh) { y0 = g; y1 = h; return; }
    const float hv = (hh - g) * (h > 0.0f ? h : 0.0f) / hh, c = (g + hh) * 0.5f;
    y0 = c - hv * 0.5f; y1 = c + hv * 0.5f;
}