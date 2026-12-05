#pragma once
// ClaudeBackend.h -- Developer mode: Claude as the brain of the Notch assistant, through a hidden browser.
//
//   * You link an account once (Settings > Developer > Link): a normal window opens on claude.ai/login, you sign in, it hides itself.
//     The sign-in lives in its own browser profile (%LOCALAPPDATA%\NotchOverlay\claude-profile); Unlink deletes it.
//   * From then on a request the local assistant doesn't understand is typed into claude.ai by that invisible browser, the reply is
//     read back as it is written, and Notch's chat shows it. Nothing is drawn: the browser never has a visible window after linking.
//   * The "browser" is a WebView2 (the same setup as the Claude Hub app: its own data folder, one hidden host window). All of it
//     runs on ONE worker thread; the UI thread only calls the thread-safe methods below and picks up results with poll() from its
//     normal tick -- it never blocks.
//
// Reports State::Unavailable only when WebView2Loader.dll or the WebView2 runtime is missing.
//
// This automates claude.ai's web page, which Anthropic does not offer as an API: it breaks when the page changes (the selectors
// are all in ClaudeProtocol.h) and automated use of the website may not be allowed by its terms. The supported way to put Claude
// behind an app is the Claude API.
#include <windows.h>
#include <memory>
#include <string>

namespace claudebackend {

enum class State {
    Unavailable,   // WebView2 loader / runtime missing: the feature cannot run (statusText() says why)
    NotLinked,     // no account signed in
    Linking,       // the sign-in window is open
    Starting,      // the hidden browser is coming up
    Ready,         // linked and idle
    Busy,          // a request is in flight
    Error          // the last request failed (statusText() says why); a new one can be tried
};

struct Event {
    enum class Kind { State, Partial, Final, Failed, Call, Pick } kind = Kind::State;
    unsigned id = 0;         // the request this belongs to (0 for State)
    std::wstring text;       // Partial / Final: the reply so far / in full.  Failed: why.
                             // Pick (id 0): "voices: <a | b | c> (current: x)" | "models: ..." | "voice set: <name>" | "model set: <name>" | "failed: <why>"
                             // Call (id 0): "connecting" | "live" | "listening" | "thinking" | "speaking" | "muted" | "unmuted" | "ended" | "failed: <why>"
};

class Backend {
public:
    Backend();
    ~Backend();
    Backend(const Backend&) = delete;
    Backend& operator=(const Backend&) = delete;

    // ---- any thread ----
    void warm();                                     // bring the hidden browser up now (when linked), so the first answer is quicker
    void shutdown();                                 // closes the browser (keeps the login); safe to call twice
    void beginLink();                                // opens the sign-in window
    void cancelLink();                               // closes it again without linking
    void unlink();                                   // signs out and deletes the browser profile
    void newChat();                                  // the next request starts a fresh claude.ai conversation
    unsigned ask(const std::wstring& text, bool remember);   // 0 = refused (not linked / busy / unavailable); else the request's id
    // ---- voice calls (claude.ai's voice mode in the hidden browser; the page does the audio). Results arrive as Event::Kind::Call ----
    bool startCall();                                // false = refused (not linked / busy / already on a call / unavailable)
    void endCall();                                  // hang up
    void muteCall(bool mute);                        // mute / unmute the microphone (clicks the page's own button)
    // ---- voice / model picker (clicks claude.ai's own dropdowns; results arrive as Event::Kind::Pick). The voice is chosen in Settings
    //      (not while on a call); the model can be changed on a call or in the chat. name empty = just list the options ----
    void pickList(bool voice);
    void pickSet(bool voice, const std::wstring& name);
    bool inCall() const;                             // from startCall() until the call has ended; text requests (ask) are refused meanwhile
    State state() const;
    std::wstring statusText() const;                 // one line for the Settings page
    bool linked() const;
    bool busy() const;

    // ---- UI thread, from the tick: results of ask() and state changes ----
    bool poll(Event& out);

    struct Impl;                                     // (internal)
private:
    std::unique_ptr<Impl> p_;
};

} // namespace claudebackend
