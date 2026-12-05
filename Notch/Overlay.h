#pragma once
// Overlay.h -- the window + state machine, equivalent to the Python
// build's NotchOverlay class. Owns the Renderer, Tray, DropTarget,
// PhoneTrigger and MediaMonitor and drives them from a 60Hz WM_TIMER tick.

#include <windows.h>
#include <dwmapi.h>
#include <string>
#include <atomic>
#include <bitset>
#include <vector>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_map>
#include "Constants.h"
#include "AnimVal.h"
#include "Renderer.h"
#include "Tray.h"
#include "Pull.h"
#include "DropTarget.h"
#include "PhoneTrigger.h"
#include "Handoff.h"
#include "ScreenPinch.h"
#include "MediaMonitor.h"
#include "NotificationMonitor.h"
#include "AirPlayReceiver.h"
#include "AirPlayMirror.h"
#include "MirrorAudio.h"
#include "MirrorVideo.h"
#include "MirrorWindow.h"
#include "MirrorGeom.h"
#include "MirrorLook.h"
#include "Suggest.h"
#include "Capability.h"
#include "AssistantActions.h"   // the talk-to-your-computer assistant (Assistant.h = language, AssistantActions.h = Windows actions)
#include "Spaces.h"
#include "Apps.h"
#include "Terminal.h"
#include "CallPillGeom.h"
#include "AudioMeter.h"
#include "AudioLevelMath.h"
#include "ClaudeBackend.h"   // Developer mode: Claude behind the assistant, through a hidden browser
#include "TraySync.h"

class Overlay : public ITrayDropSink {
public:
    bool create(HINSTANCE hInstance);
    int run();

    // Notch Video: the mirroring phone's model id ("iPhone12,1"), from its AirPlay session. Any thread. It decides the
    // screen's corner radius and whether a notch is drawn (MirrorLook.h). Until it is called, MIRROR_DEFAULT_MODEL is used.
    void setMirrorModel(const std::string& model);

private:
    static LRESULT CALLBACK WndProcStatic(HWND, UINT, WPARAM, LPARAM);
    LRESULT wndProc(HWND, UINT, WPARAM, LPARAM);

    void onTimerTick();
    void onMouseMove(POINT screenPt);
    void onLButtonDown(POINT screenPt);   // on the notch this only ARMS the pull gesture; the click happens on release
    void handleClick(POINT screenPt);     // the original press handler (chat box, tray badge, player ...), now run on release
    void finishPull();                    // button came up (message or poll): resolve click / spring back / tray / bubble
    void openBubble(int tile, float fromX, float fromY, float fromW, float fromH, float fromR);
    void closeBubble();
    RECT bubbleRectScreen() const;
    bool handleBubbleClick(POINT screenPt);   // a press while the popup is open: sidebar / switch / shortcut button, else it grabs the popup to drag it
    static LRESULT CALLBACK SettingsWndProcStatic(HWND, UINT, WPARAM, LPARAM);
    LRESULT settingsWndProc(HWND, UINT, WPARAM, LPARAM);
    void openSettingsWindow(int centreX, int centreY);   // screen coords of the popup's centre
    void closeSettingsWindow();
    void renderSettingsWindow(bool force = false);
    RECT settingsBubbleRectScreen() const;
    bool escForSettings();                    // Esc: stops a shortcut recording, or closes the popup if the cursor is over it
    void syncGeneralSwitches();               // Settings > General: put the switch knobs where the real settings are
    void beginHotkeyCapture(int target = 0);  // Settings: start recording a new shortcut (0 = Mission Control, 1 = the tray's)
    void endHotkeyCapture();
    void pollHotkeyCapture();                 // tick: apply what the keyboard hook recorded (or a cancel)
    // ---- Settings > Tray: folder, shortcut, sharing over the network ----
    void toggleTrayFromHotkey();              // the tray shortcut: open the tray (from anywhere) or close it
    void pickTrayFolder();                    // "Change": folder picker, then the tray lives there
    void setShare(bool on);                   // "Share this tray": start / stop the server
    void connectToTray();                     // "Connect": use another PC's tray
    void disconnectFromTray();
    void beginField(int which);               // type into the address (1) / code (2) field -- the keyboard hook feeds ipText_ / codeText_
    void endField() { fieldFocus_ = 0; }
    void setTrayNote(const wchar_t* text);    // short message on the folder row
    std::wstring shareInfoText();             // "Address 192.168.1.20 \u00b7 code 482913" while sharing
    std::wstring traySigText();               // everything on the Tray page that can change (redraw signature)
    void fillTrayPage(PullFrame& pf);
    void onLButtonUp(POINT screenPt);
    void onRButtonDown(POINT screenPt);   // right-click on a suggestion = "not like this"
    void onKeyDown(WPARAM key);
    void onChar(wchar_t ch);

    // state transitions -- named to match the Python build 1:1
    void setState(int index); // index into STATES[], for keys '1'..'4'
    void enterIdle();
    void enterHover();
    void enterInspect();       // Alt+;: open the notch as if hovered, no text box
    void maskAltTap();         // cancel the menu-bar activation a lone Alt release would cause
    void showNotification(std::shared_ptr<NotifEvent> ev);
    void endNotification();    // popup finished / dismissed / clicked
    void pumpNotifications();  // move new events into the queue, show the next one when the notch is free
    // ---- suggestions ("it just knows"): the sensors live in SuggestEngine, this is the notch side of it ----
    SuggestContext suggestCtx() const;
    bool suggestOn() const { return SUGGEST_ENABLED && suggest_.enabled(); }
    void pumpSuggestions();                                       // sensors + keep the open card in step with the engine
    void handleSuggestions(std::vector<SuggestDecision>& ds);     // Pop -> card, Pulse -> peek, anything else waits in the hub
    void showSuggestCard(std::vector<std::shared_ptr<sg::Item>> items, bool peek);
    void openSuggestHub();                                        // the hover pill's sparkle: everything that is waiting
    void relayoutSuggestCard();
    void endSuggest();                                            // card gone: what was shown and left alone is a soft "no"
    bool onSuggestClick(POINT screenPt, bool rightClick);
    bool runSuggestCommand(const std::wstring& text);
    std::vector<sg::RowSpec> suggestSpecs();
    SuggestView buildSuggestView(const POINT* cursorClient);
    void refreshMirrorLook();  // corner radius / notch for the current phone, to the docked view and the floating window
    void pumpMirror();         // Notch Video: newest decoded picture -> the notch (Mode::Mirror)
    void attachMirror();       // hang the phone's picture from the top edge (MirrorWindow)
    void dismissMirrorConnecting();   // the "Connecting..." popup is no longer needed (the picture is here / the phone left)
    void pumpAirPlay();        // AirPlay connect / new track / disconnect -> popups
    NowPlayingSnapshot nowPlaying() const;   // the phone's AirPlay stream while one is connected, else the Windows media session
    void enterActive();
    void enterTray();
    void beginTrayMode();                 // mode + colours + content fade, without touching the size
    void settleTrayFromPull();            // let go after a pull-open: finish with one soft spring
    void drivePull();                     // live pull-to-open: the notch follows the held cursor (see Overlay.cpp)
    void enterPlayer();
    void tickHandoff();
    void requestHandoffAnim(bool preview);    // pinch the screen + pop the notch open (AirPlay connect, or the Settings preview)
    void showReply(const std::wstring& text);
    void deactivateTyping(bool clearText);
    void recalcActiveHeight();

    // geometry / hit-testing
    RECT pillRectScreen() const;      // current animated footprint, screen coords
    RECT hoverHitRectScreen() const;  // padded hover hit-test box
    RECT dragZoneRectScreen() const;  // wide drag-near heuristic zone
    std::vector<RECT> chipRectsLogical() const;
    void updateClickThrough();
    void setZOrder(bool topmost, bool force);

    // Global, focus-independent dismissal. Called from the polled Esc/
    // click-off checks in pollHotkeysAndClipboard() so "close the open
    // window" works no matter which OS window currently has real keyboard
    // focus (this overlay almost never does). Defines what "dismiss" means
    // per mode; a no-op in Idle/Hover.
    void interruptOverlay();

    // ---- hidden-by-default notch + "close blinds" fake sleep -------------
    enum class Blinds { None, Closing, Holding, Asleep, Retracting };
    void ensureShown();          // show the (normally hidden) notch window
    void hideNotchNow();         // hide it instantly, no retract animation
    void startBlinds();
    void tickBlinds();
    void cancelBlinds();
    void beginBlindsRetract(double seconds);
    void goToSleep();
    void wakeFromSleep();
    void endBlinds();
    void applyBlindsRegion();
    void installInputGuard();
    void removeInputGuard();
    bool ensureKbHook();         // typing capture + blinds guard share one keyboard hook
    void animateW(double w);
    void animateH(double h);
    void animateR(double r);
    void animateContent(bool show);
    std::vector<std::wstring> wrapText(const std::wstring& text, double usableW); // word-wrap by measured width
    void animateSize(double w, double h);
    void maintainHooks();        // unhook as soon as nothing needs them
    bool onKeyboardHook(WPARAM wp, const KBDLLHOOKSTRUCT* k);
    void drainKeys();
    bool swallowInput(bool isMove);
    static LRESULT CALLBACK BlindsWndProc(HWND, UINT, WPARAM, LPARAM);
    static LRESULT CALLBACK KbHookProc(int, WPARAM, LPARAM);
    static LRESULT CALLBACK MouseHookProc(int, WPARAM, LPARAM);
    static Overlay* s_instance_;

    // ITrayDropSink
    void OnDragEnterFiles(POINTL pt) override;
    void OnDragOver(POINTL pt) override;
    void OnDragLeave() override;
    void OnDropFiles(const std::vector<std::wstring>& paths, POINTL pt) override;

    void pollHotkeysAndClipboard();
    void sendActiveText();

    HWND hwnd_ = nullptr;
    Renderer renderer_;
    Tray tray_;
    DropTarget* dropTarget_ = nullptr;
    PhoneTrigger phone_;         // web shortcut -> "close blinds"
    MediaMonitor media_;
    // AirPlay handoff animation (Handoff.h): the screen pinches (ScreenPinch.h), then the notch springs open with the player
    ScreenPinch pinch_;
    HandoffView handView_;
    std::wstring handoffDevice_;             // the phone that connected
    bool   handoffPending_ = false;          // an AirPlay connect is waiting for the notch to be free
    double handoffPendingAt_ = 0.0;
    bool   handoffGo_ = false; double handoffGoAt_ = 0.0;       // start the animation at this time (lets Settings hide first)
    bool   handoffPopPending_ = false; double handoffPopAt_ = 0.0;   // the notch pops open at this time (the pinch's deepest point)
    bool   handoffSettingsHidden_ = false;   // the Settings window was hidden so it is not pinched twice
    double handoffAt_ = -1.0;    // when the notch popped open (<0 none)
    bool   handoffSprung_ = false;
    bool   handoffPinchOn_ = true;           // Settings > Handoff: pinch the screen on connect
    pull::Spring hoPinchT_;                  // ... its switch
    int    hoStep_ = 0;                      // Settings > Handoff: 0 = overview, 1..3 = the NFC guide
    NotificationMonitor notif_;
    SuggestEngine suggest_;        // local "brain" + sensors (Brain.h / Suggest.h): no network, nothing leaves this PC
    capability::Registry capabilities_ = assistant::makeRegistry();   // built-ins + the assistant (Assistant.h)
    std::optional<capability::Proposal> pendingConfirm_;           // a risky request waiting for "yes" (shutdown, empty bin ...)
    double pendingConfirmUntil_ = 0.0;
    void initAssistant();   // wires Reminders / media / Mission Control into assistant::host(), reloads saved timers and alarms
    void assistantTick();   // fires timers and alarms that are due
    AirPlayReceiver airplay_;      // iPhone AirPlay audio receiver ("Notch" in the phone's AirPlay list)
    MirrorAudio mirrorAudio_;      // the sound that comes with the phone's screen
    AirPlayMirror airplayMirror_;  // iPhone screen mirroring ("Notch Video"); its events arrive on network threads
    MirrorVideo mirrorVideo_{ MIRROR_DECODE_MAX };   // H.264 -> BGRA on its own thread; latest() is read on the UI thread
    MirrorVideo::Picture mirrorPic_;     // newest picture, copied for drawing
    uint64_t mirrorSeq_ = 0;
    bool mirrorWanted_ = false;          // a phone is mirroring (from mirrorEvents_, UI thread)
    bool mirrorHidden_ = false;          // Esc pressed: stay closed until the next mirroring session
    int mirrorDimW_ = 0, mirrorDimH_ = 0;   // picture size the pill was last fitted to
    MirrorWindow mirrorWin_;             // the picture as a free-floating window
    bool mirrorFloating_ = false;        // the picture lives in mirrorWin_ instead of the notch
    double mirrorScale_ = 1.0;           // the size (see MirrorGeom.h), shared by docked and floating
    int mirrorHotEdge_ = 0;              // mirrorgeom::Edge under the cursor (or being dragged) on the docked picture: picks the cursor
    bool mirrorWasDown_ = false, mirrorPress_ = false, mirrorResize_ = false;
    int mirrorEdgeSel_ = 0;              // the edge / corner being dragged
    mirrorlook::Profile mirrorLook_;     // how the current phone looks (corner radius, notch)
    std::string mirrorModel_;            // UI thread copy of the phone's model id
    std::string mirrorModelPending_;     // set from the network thread (mirrorMu_)
    bool mirrorModelDirty_ = false;
    std::atomic<bool> mirrorFramePosted_{ false };   // a "new picture" wake-up message is already queued
    POINT mirrorPressPt_{ 0, 0 }, mirrorGrab_{ 0, 0 };
    std::mutex mirrorMu_;
    std::vector<std::pair<bool, std::wstring>> mirrorEvents_;   // (connected?, phone name), drained on the UI thread
    bool airplayCardPending_ = false;   // a new AirPlay track wants its player card as soon as the notch is free

    Mode mode_ = Mode::Idle;
    std::optional<std::wstring> pendingContent_; // "call"/"music"/"notif" chosen via keys
    std::wstring inputText_;
    std::vector<std::wstring> displayLines_;
    std::wstring replyText_;

    SpringVal w_{ (double)STATES[0].w }, h_{ (double)STATES[0].h }, r_{ (double)STATES[0].r };
    AnimVal cr_{ (double)STATES[0].color.r }, cg_{ (double)STATES[0].color.g }, cb_{ (double)STATES[0].color.b };
    AnimVal contentAlpha_{0.0};
    AnimVal musicEnergy_{0.12}; // resting bump when nothing's playing, matches Python's AnimVal(0.12)
    double musicEnergyTarget_ = 0.12; // last target passed to musicEnergy_.set(), so we only call set()
                                       // when it actually changes instead of every tick (60x/sec calls
                                       // to set() were preventing the animation from ever converging)

    // Optimistic player UI state: flipped/set the instant the user clicks,
    // shown immediately regardless of whether MediaMonitor's background
    // poll has confirmed it yet. Cleared once a poll that happened *after*
    // the click comes back (snap.position_ts > *ActionTime_), or after a
    // safety timeout so a bad click never gets stuck showing a lie forever.
    std::optional<bool> localPlayingOverride_;
    double localPlayingActionTime_ = 0.0;
    std::optional<double> localSeekOverride_; // seconds
    double localSeekActionTime_ = 0.0;

    bool debug_ = false;
    bool clickThroughNow_ = true;
    double topmostTimer_ = 0.0;
    double trayRescanTimer_ = 0.0;
    bool scrubbing_ = false;      // actively dragging the player's seek bar
    double scrubFrac_ = 0.0;      // 0..1 position while dragging, for live visual feedback
    double replyDeadline_ = 0.0;
    double trayCollapseDeadline_ = 0.0;
    double playerCollapseDeadline_ = 0.0;
    bool hotkeyAltLWasDown_ = false; // previous state of the L key, for edge-detecting Alt+L
    double lbuttonDownTime_ = -1.0;
    bool oleDragActive_ = false;
    // pull-down gesture (Pull.h) + the popup an island becomes
    pull::Gesture pull_;
    bool bubbleOpen_ = false;
    int bubbleTile_ = 0;
    float bubbleCx_ = 0, bubbleCy_ = 0, bubbleFromX_ = 0, bubbleFromY_ = 0;   // window coords
    float bubbleFromW_ = 68, bubbleFromH_ = 68, bubbleFromR_ = 34;             // the circle's size when it was let go
    pull::Spring bubbleT_;
    pull::Spring mcSwitchT_;              // Settings popup: Mission Control switch, 0 = off .. 1 = on
    pull::Spring genT_[4];                // Settings > General: the "Mac-style windows" switches + Developer mode (pull::GenRow)
    pull::Spring devT_[2];                // Settings > Developer: "Claude backend" and "Remember conversation" switches
    int   bubblePage_ = 0;                // Settings popup: open sidebar section (pull::SettingsPage)
    // The Settings popup is a window of its own once it has finished growing out of the pull circle: it stays where you
    // put it (drag it anywhere on any monitor), keeps its own keyboard-recording state, and closes only with its x / Esc over it.
    HWND     settingsHwnd_ = nullptr;
    Renderer settingsRenderer_;           // a second renderer: same drawing code, its own surface
    bool     settingsOpen_ = false, settingsDrag_ = false;
    POINT    settingsPos_{0, 0}, settingsGrab_{0, 0};   // window's top-left on screen / where in it the cursor took hold
    std::wstring settingsSig_;            // what was last drawn: redraw only when this changes
    pull::Spring settingsT_;              // 1 = open .. 0 = shrunk into a circle (the close animation when the popup was moved)
    Spaces   spaces_;                     // the Spaces tile: its own window, group several real windows into one
    Terminal terminal_;                   // the Terminal tile: chat window for the assistant (Terminal.cpp); tucks into the notch as a purple dot
    std::wstring runAssistant(const std::wstring& text);   // one request in, one answer out (shared by the Terminal window)
    // ---- Developer mode: Claude as the assistant's backend (ClaudeBackend.h) ----
    claudebackend::Backend claude_;
    bool     devMode_ = false, claudeOn_ = false, claudeRemember_ = true;
    unsigned claudeReq_ = 0;              // the request being answered (0 = none)
    int      claudeTarget_ = 0;           // where its answer goes: 1 = Terminal chat, 2 = the Alt+L bubble
    std::wstring claudeHold_;             // a bubble answer that arrived while you were typing: shown when you stop
    std::wstring claudePending_;          // a request waiting for you to finish signing in (sent the moment you are)
    bool claudeSawLinking_ = false;       // the sign-in window has been up since that request (so "closed without signing in" can be told)
    // 0 = the local assistant takes it, 1 = sent to Claude, 2 = refused (why), 3 = waiting for sign-in (why = what to tell the user)
    int  claudeRoute(const std::wstring& text, std::wstring& why);
    bool runAssistantAsync(const std::wstring& text);                // Terminal: true = Claude has it, the answer comes through claudeTick()
    void claudeTick();                    // hands Claude's answers to the chat (every tick)
    // ---- voice calls (typed "call claude" / "hang up" for now; the notch pill UI comes next) ----
    std::wstring callStatus_;             // the last call status from the backend ("connecting", "listening", "speaking", "ended", "failed: ...")
    bool callCommand(const std::wstring& text, std::wstring& answer);   // true = it was a call command; answer = what to tell the user
    void pickEvent(const std::wstring& text);                           // the voice / model picker answered
    bool callHkWasDown_ = false;          // Alt+K edge (start / hang up the call)
    int  pickTarget_ = 2;                 // where a picker answer goes: 1 = Terminal chat, 2 = the bubble
    void callEvent(const std::wstring& status);                         // the backend reported a call status
    // the call pill: Mode::Pending with pendingContent_ == "voicecall" (compact island while you talk, expands on hover)
    bool   callPillOn_ = false, callMuted_ = false;
    double callStartAt_ = 0;              // when the call went live (the timer); 0 = not yet
    double callExpandUntil_ = 0;          // stays expanded until then, then settles to the compact island
    void animateCallSize(double w, double h);   // like animateSize, but ignores the notch-width setting
    void enterCallPill(double expandSeconds);
    void leaveCallPill();
    void callPillTick();                  // every tick: keeps the pill up for the length of the call, settles it to compact
    audiometer::Meter callMeter_;         // live levels: Claude's voice (our WebView2's audio session) and your microphone
    audiolevel::Smoother callOutS_, callMicS_;
    audiolevel::Gate callSpeakGate_;      // "Claude is talking", from the output level
    double callLevelT_ = 0;               // last time the levels were read
    callpill::Geom callGeomNow() const;   // the pill's button / orb positions at its current size (drawing and clicks share it)
    std::wstring runClaudeActions(const std::vector<std::wstring>& cmds);   // [[do: ...]] from Claude -> the local assistant (never pre-approved)
    void setDevMode(bool on);
    void fillDevPage(PullFrame& pf);      // Settings > Developer / General: what the renderer needs
    Apps     apps_;                       // the Apps tile: its own window, a launcher for the programs built into this exe (Reminders, ...)
    bool     settingsClosing_ = false, settingsCloseHot_ = false;
    double   reopenSettingsAt_ = 0;       // after the app restarts for a "which screens" change: when to reopen the popup
    POINT    settingsHome_{0, 0};         // where the window first appeared: if it is still there on close, the notch's own window plays the shrink back to the pull circle
    // Settings popup: recording a new Mission Control shortcut. The keyboard hook (UI thread) fills these in; the tick acts on them.
    bool  hkCapturing_ = false, hkResultReady_ = false, hkCancelRequested_ = false;
    UINT  hkHeldMods_ = 0, hkGotMods_ = 0, hkGotVk_ = 0;   // MOD_* bits held while recording / the combination that was pressed
    std::wstring hkNote_;                 // short message under the shortcut label ("Already in use")
    // Tray shortcut + network sharing (Settings > Tray)
    int   hkTarget_ = 0;                  // which shortcut is being recorded: 0 = Mission Control, 1 = tray
    bool  trayHotkeyEnabled_ = true, trayToggleRequested_ = false;
    UINT  trayHkMods_ = MOD_ALT, trayHkVk_ = 'T';
    traysync::Host   shareHost_;
    traysync::Client shareClient_;
    bool  shareOn_ = false, connectActive_ = false, connectRequested_ = false;
    std::wstring shareCode_, shareAddr_;  double shareAddrAt_ = -100.0;
    std::wstring ipText_, codeText_;      // the connect fields as typed
    int   fieldFocus_ = 0;                // 0 = not typing, 1 = address, 2 = code (the keyboard hook eats keys meanwhile)
    pull::Spring shareSwitchT_;           // "Share this tray" switch, 0..1
    std::wstring trayNote_; double trayNoteUntil_ = 0;
    double hkNoteUntil_ = 0, hkEscGraceUntil_ = 0;         // when the note fades / until when the Esc that cancelled must not also close the popup
    // File-drag probe: while the button is held near the notch the (invisible) window becomes hittable so the OS can
    // offer it an OLE drag. The tray opens ONLY if that drag really carries files (DropTarget::HasFiles) -- nothing
    // else opens it any more.
    bool dragProbe_ = false;
    bool trayHot_ = false;
    bool clickOffArmed_ = false;         // the current button press began outside the notch (fires on release)
    bool trayPulling_ = false;           // the tray opened under the hand and the button is still down
    bool ctrlVWasDown_ = false;
    bool deleteWasDown_ = false;
    bool altLWasDown_ = false;
    bool escWasDown_ = false;        // edge-detection for the global poll-based Esc dismissal
    bool glblLButtonWasDown_ = false; // edge-detection for the global poll-based click-off dismissal

    // drag-out state for a pressed chip
    int pressedChipIndex_ = -1;
    POINT pressedChipOrigin_{};
    bool dragOutInFlight_ = false;

    // rubber-band selection state
    bool rubberBanding_ = false;
    POINT rubberOrigin_{};
    std::optional<RECT> rubberRectLogical_;

    ULONGLONG lastTickMs_ = 0;

    // hidden-by-default state
    bool shown_ = false;             // is the notch window currently visible at all
    bool hoverArmed_ = true;         // top-edge hover only re-fires after the cursor leaves the strip
    double hoverDwellStart_ = -1.0;
    double activeDeadline_ = 0.0;    // empty text box auto-closes at this time
    std::wstring lastTrackTitle_;    // track-change popup
    bool trackSeen_ = false;

    // close blinds
    Blinds blinds_ = Blinds::None;
    HWND blindsHwnd_ = nullptr;
    RECT blindsStart_{};             // notch footprint (screen coords) when the command ran
    RECT blindsVirt_{};              // union of all monitors
    int blindsStartR_ = 17;
    SpringVal blindsL_, blindsR_, blindsT_, blindsB_; // the four edges of the black shape (window-local px)
    double blindsHoldUntil_ = 0.0, blindsGraceUntil_ = 0.0, hookLingerUntil_ = 0.0;
    bool blindsWakeRequested_ = false;
    HHOOK kbHook_ = nullptr, mouseHook_ = nullptr;
    // Typing capture. The text box never takes OS focus: while it is open a
    // low-level keyboard hook turns key presses into text and swallows them.
    struct KeyEvt { int vk; wchar_t ch; };  // vk != 0: control key (Esc/Enter/Backspace), else a typed character
    std::vector<KeyEvt> keyQueue_;
    std::bitset<256> swallowedDown_;        // keys whose key-down we ate; their key-up gets eaten too
    double hoverGraceUntil_ = 0.0;          // ignore hover-exit until then (the opening slit is narrower than the cursor zone)
    double caretT0_ = 0.0;                  // last text change: caret stays solid for a moment, then blinks softly
    bool fastTimer_ = false;                // true while a spring is still moving (8ms frames instead of 16ms)
    UINT timerMs_ = 16;                     // the interval currently set on the tick timer (Overlay.cpp: TIMER_MS*)
    bool inspectRequested_ = false;         // the keyboard hook ate Alt+;
    bool inspectHeld_ = false;              // its key is still down (swallows key-repeat and the matching key-up)
    double inspectLastSeen_ = 0.0;          // last key-down/repeat seen, to un-stick inspectHeld_ if a key-up is ever missed
    double inspectUntil_ = 0.0;             // an inspect popup is showing until then

    // suggestion card (Mode::Notify with cardOpen_, the same way the unread list is Mode::Notify with g_listOpen)
    bool cardOpen_ = false;                 // the card (or its peek pill) is what Mode::Notify is showing
    bool cardPeek_ = false;                 // ... as the small "something is here" pill
    std::vector<std::shared_ptr<sg::Item>> cardItems_;
    struct CardText { float width = 0.0f; std::wstring title, sub; std::vector<float> chipW; };
    std::unordered_map<uint64_t, CardText> cardText_;          // item id -> text cut to its column, measured chips
    std::unordered_map<uint64_t, std::wstring> cardWhy_;       // item id * 16 + chip -> the cut "why" line
    double suggestNextPoll_ = 0.0, sparkPulseAt_ = -10.0;
    size_t sparkCount_ = 0;                 // suggestions waiting in the hub

    // notification popup
    std::deque<std::shared_ptr<NotifEvent>> notifQueue_;
    std::shared_ptr<NotifEvent> curNotif_;
    std::shared_ptr<NotifEvent> mirrorConnectEv_;   // the "Connecting..." popup of the phone that is mirroring right now (until its picture arrives)
    NotifView notifView_;                   // text already cut to fit
    double notifShownAt_ = 0.0, notifDeadline_ = 0.0, notifNextAllowed_ = 0.0;
    bool notifExpanded_ = false;            // the notch has widened for the text yet
    bool hotkeyRequested_ = false;          // the keyboard hook saw (and ate) Alt+L; the tick opens the box
    bool suppressL_ = false;                // Alt+L opened the box: don't type the still-held L
    bool pollBaselineSet_ = false;   // fallback wake detection if the input hooks fail
    DWORD pollBaselineTick_ = 0;
};