#pragma once
// Suggest.h -- the Windows side of the notch's "it just knows" feature: the sensors that feed Brain.h
// and the actions a suggestion performs. Everything stays on this machine: no network, no API keys, no
// cloud. The learned data lives in %LOCALAPPDATA%\NotchOverlay\brain.dat, encrypted with the Windows
// account's own key (DPAPI), so another user or a copied file can't read it.
//
// WHAT IT WATCHES (all event-driven or ~4 Hz; the whole thing idles at ~0% CPU)
//   * incoming notifications          -> reply chips ("lmao"), "copy code 482913"
//   * what you type in the chat app that just notified you, committed only when you press Enter
//     -> how you answer that person.  Never written to disk raw, never logged: only short, sanitised
//        replies (no links / e-mails / long digit runs) are kept, as pairs with the message they answered.
//   * the foreground app + the clipboard's change counter (NOT its contents, unless a paste is about to be
//     suggested) -> "copied in Chrome, you usually paste it into Figma"
//   * the Downloads folder (ReadDirectoryChangesW, kernel-signalled) -> "download finished"
//   * the playing track -> which songs you repeat, and "play it again?"
//   Clipboard items flagged by password managers as sensitive are ignored.
//
// Switches (Constants.h): SUGGEST_ENABLED, LEARN_FROM_TYPING.  In the notch's text box:
//   "suggestions off" / "suggestions on", "what do you know", "forget everything", "forget <name>".

#include <windows.h>
#include <atomic>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "Brain.h"
#include "Telemetry.h"
#include "SuggestCard.h"
#include "NotificationMonitor.h"

struct SuggestContext {
    double now = 0.0;          // steady-clock seconds (now_seconds())
    bool notchBusy = false;    // the notch is showing something else right now
};

struct SuggestDecision {
    std::shared_ptr<sg::Item> item;
    brain::Tier tier = brain::Tier::Drop;
};

enum class SuggestResult { Copied, Pasted, Opened, NeedPlay, Failed };

// A finished download in the Downloads folder.
struct DownloadEvent {
    std::wstring path;
    unsigned long long size = 0;
};

class DownloadWatcher {
public:
    bool start();
    void stop();
    bool pop(DownloadEvent& out);
private:
    void threadMain();
    std::atomic<bool> running_{false};
    std::thread thread_;
    HANDLE stopEvent_ = nullptr;
    std::mutex mutex_;
    std::deque<DownloadEvent> queue_;
};

class SuggestEngine {
public:
    bool start();      // loads the brain, starts the Downloads watcher
    void stop();       // saves

    bool enabled() const { return enabled_; }
    void setEnabled(bool on);
    void setAutoSend(bool on);                                                     // clicking a reply chip also presses Enter
    bool autoSend() const { return autoSend_; }

    // ---- sensors (UI thread)
    // A notification is about to be shown. Returns what to do with it: Pop -> show the suggestion card instead of the
    // plain popup; anything else -> show the popup as usual (the item, if any, waits in the hub).
    SuggestDecision onNotification(const std::shared_ptr<NotifEvent>& ev, const SuggestContext& ctx);
    // Call every tick: foreground / clipboard / downloads / expiry / autosave. New suggestions are appended to `out`.
    void tick(const SuggestContext& ctx, std::vector<SuggestDecision>& out);
    // Call every tick with the current now-playing state (position already interpolated).
    void onMedia(const std::wstring& title, const std::wstring& artist, bool playing, double position, double duration,
                 const SuggestContext& ctx, std::vector<SuggestDecision>& out);
    // From the keyboard hook, for every key-down the notch itself isn't consuming. Cheap unless a chat is being answered.
    void onKeyDown(DWORD vk, DWORD scan, bool shift, bool ctrl, bool alt);

    // ---- what the UI tells us
    void markShown(const std::shared_ptr<sg::Item>& item, brain::Tier tier);     // it is on screen as `tier`
    SuggestResult accept(const std::shared_ptr<sg::Item>& item, size_t chip, const SuggestContext& ctx);
    void dismiss(const std::shared_ptr<sg::Item>& item);                           // right-click: "not like this"
    void ignored(const std::shared_ptr<sg::Item>& item);                           // shown and left alone (soft no)
    void remove(const std::shared_ptr<sg::Item>& item);                            // gone without feedback (e.g. opened the chat)

    std::vector<std::shared_ptr<sg::Item>> pending(double now);                    // live suggestions, newest first

    // ---- test mode (nothing here teaches the brain; forced items are flagged `forced`)
    // "test suggestion": the best real candidates the brain has RIGHT NOW, ignoring thresholds, cooldowns and the gate.
    // Empty result -> `whyNone` says what is missing.
    std::vector<std::shared_ptr<sg::Item>> forceSuggest(const SuggestContext& ctx, std::wstring& whyNone);
    // "test reply <message>": run a made-up incoming message through the reply memory with relaxed thresholds.
    std::vector<std::shared_ptr<sg::Item>> testReply(const std::wstring& contact, const std::wstring& message,
                                                     const SuggestContext& ctx, std::wstring& whyNone);
    // "suggestions eager on|off": developer mode, in memory only (relaxed evidence / thresholds / cooldowns).
    void setEager(bool on);
    bool eager() const { return eager_; }

    // ---- transparency / control
    std::wstring status() const;
    std::vector<std::pair<std::wstring, std::wstring>> rememberedReplyExamples() const;
    void forgetEverything();
    size_t forgetContact(const std::wstring& name);
    bool fullscreen() const { return fullscreen_; }

private:
    brain::UserState userState(const SuggestContext& ctx) const;
    SuggestDecision decide(const std::shared_ptr<sg::Item>& it, float urgency, const SuggestContext& ctx, bool engineScored = false);
    void addPending(const std::shared_ptr<sg::Item>& it);
    void expire(double now);
    void pollForeground(const SuggestContext& ctx, std::vector<SuggestDecision>& out);
    void onAppSwitch(const std::string& cur, const SuggestContext& ctx, std::vector<SuggestDecision>& out);
    void onCopy(const SuggestContext& ctx, std::vector<SuggestDecision>& out);
    void trackApp(HWND fg, const SuggestContext& ctx);
    void scanBuild(const SuggestContext& ctx, std::vector<SuggestDecision>& out);
    void scanRunning(const SuggestContext& ctx);
    void scanBusy(const SuggestContext& ctx);
    void takeSnapshot(const SuggestContext& ctx);
    void pushEvent(const std::string& key, double now);
    // universal telemetry: everything the sensors see goes into the (masked, encrypted) event log, and every event key
    // feeds the sequence miner. isAction = something the user DID (opened an app, pasted), the things worth predicting.
    void track(const std::string& key, bool isAction, double now, const std::string& detail = std::string());
    void scanExtras(const SuggestContext& ctx);        // idle / power / displays: cheap sensors that only log + feed the miner
    void checkSequence(const SuggestContext& ctx, std::vector<SuggestDecision>& out);   // "after this, you usually open that"
    bool saveLog();
    bool loadLog();
    brain::ContextModel::Input ctxInput(double now) const;
    void offerNextSong(const SuggestContext& ctx, std::vector<SuggestDecision>& out);
    void checkAppHabits(const SuggestContext& ctx, std::vector<SuggestDecision>& out);
    void learnFrom(const std::shared_ptr<sg::Item>& item, bool accepted, double strength);
    void offerPaste(const std::string& dst, double minP, const SuggestContext& ctx, std::vector<SuggestDecision>& out);
    void onDownload(const DownloadEvent& d, const SuggestContext& ctx, std::vector<SuggestDecision>& out);
    void commitTyped();
    void recordPlay();
    void offerPlayAgain(const SuggestContext& ctx, std::vector<SuggestDecision>& out);
    void save();
    bool load();
    void insertText(const std::wstring& text, const SuggestContext& ctx);

    bool enabled_ = true;
    bool autoSend_ = true;
    bool enterPending_ = false;      // a reply was just inserted: press Enter shortly
    double enterAt_ = 0.0;
    std::wstring enterApp_;
    bool learning_ = true;
    bool eager_ = false;
    brain::EventLog log_{ 8000 };
    bool logDirty_ = false;
    double nextSeqCheck_ = 0.0, nextExtraScan_ = 0.0, lastLogSave_ = 0.0;
    bool idleNow_ = false;
    int acState_ = -1, displays_ = -1;
    std::string lastLoggedTitle_;
    brain::Brain brain_;
    bool dirty_ = false;
    double lastSaveSteady_ = 0.0;
    std::vector<std::shared_ptr<sg::Item>> pending_;
    uint64_t nextId_ = 1;
    DownloadWatcher downloads_;

    // foreground app
    HWND fgHwnd_ = nullptr;
    std::string fgExe_;
    std::wstring fgTitle_;
    double nextFgPoll_ = 0.0;
    bool fullscreen_ = false;

    // clipboard / paste habit
    DWORD clipSeq_ = 0, ignoreClipSeq_ = 0;
    std::string clipSrcApp_;
    double clipAt_ = -1e9;
    std::string lastPasteKey_;

    // the chat being answered (typing capture)
    struct Incoming {
        std::string contact, text;
        std::wstring appName;
        double steady = 0.0;
        bool answered = true, browser = false;
    } lastIn_;
    bool chatActive_ = false;       // the foreground window is where that message is probably being answered
    bool titleHasContact_ = false;
    std::u32string typed_;
    bool typedDirty_ = false;       // cursor moved / pasted / cut: the buffer no longer equals the text box
    struct Accepted { std::string contact, incoming, reply; double until = 0.0; } accepted_;
    double lastKeySteady_ = -100.0;

    // delayed work after an accepted reply
    std::wstring prevClip_;
    bool restorePending_ = false;
    double restoreAt_ = 0.0;
    DWORD restoreSeq_ = 0;
    bool pasteAfterFocus_ = false;
    // the unified context: what is open, what just happened, what is in front
    std::vector<std::string> running_, recentFg_;
    std::map<std::string, std::wstring> runTarget_;
    bool runPrimed_ = false;
    std::vector<std::pair<std::string, double>> events_;       // (key, steady time)
    std::string prevFgExe_, fgTab_;
    std::map<std::string, double> tabSeen_;
    std::map<std::string, std::string> lastTab_;
    struct CpuTrack { unsigned long long last = 0; double lastT = 0, busy = 0, idle = 0; bool primed = false; };
    std::map<std::string, CpuTrack> cpu_;
    double nextRunScan_ = 0.0, nextBusyScan_ = 0.0, nextSnap_ = 0.0, lastSnapAt_ = -1e9, lastShownAt_ = -1e9;
    std::vector<double> ignoredAt_;
    std::map<uint64_t, brain::FeatVec> shownCtx_;              // the context each shown card was shown in (for the "good moment" model)
    // app habits: dwell tracking + offer cooldowns
    std::string dwellExe_, lastAppKey_;
    std::wstring dwellPath_;
    double dwellStart_ = 0.0, nextAppCheck_ = 0.0;
    bool dwellRecorded_ = false;
    std::map<std::string, double> appSeen_, appOffered_;
    // clipboard history (memory only, never saved): the last few text copies, so the RIGHT one can be offered
    struct ClipEntry { std::wstring text; std::string src; double at = 0.0; DWORD seq = 0; };
    std::vector<ClipEntry> clipHist_;
    // build detection
    bool buildActive_ = false;
    double buildStart_ = 0.0, buildGone_ = 0.0, buildDoneAt_ = 0.0, nextBuildScan_ = 0.0;
    bool pasteSend_ = false;         // the pending focus-then-paste is a chat reply that should be sent with Enter
    bool pasteIsClip_ = false;       // the focus-then-paste is of the clipboard as it is (not of reply text)
    bool clipPasteCounted_ = false;  // this copy has already been learned as pasted once
    double pasteAt_ = 0.0;
    std::wstring pasteApp_, pasteText_;

    // media
    std::string curTrack_;
    std::wstring curLabel_;
    double playedSec_ = 0.0, lastMediaT_ = 0.0, lastPos_ = 0.0, notPlayingSince_ = 0.0;
    bool recordedThisPlay_ = false, endedOffered_ = false;
};
