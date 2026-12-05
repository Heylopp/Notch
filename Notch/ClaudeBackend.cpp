// ClaudeBackend.cpp -- see ClaudeBackend.h.
//
// The hidden browser is a WebView2 (the same technology and per-account setup as the Claude Hub app): one environment with its
// own data folder, a browser window that is never shown after linking, and page scripts that type the request and read the reply.
//   * linking: the window is shown on claude.ai/login; when the page shows the message box (= signed in) it is hidden again
//   * normal use: the hidden page is navigated to a fresh chat, the prompt is typed in, the reply is read back while it streams
// The page scripts and the "is the reply finished" logic live in ClaudeProtocol.h (tested without Windows).
// Everything browser-related runs on ONE worker thread with its own message loop (WebView2 needs one).
#include "ClaudeBackend.h"
#include "ClaudeProtocol.h"
#include "NotchSettings.h"

#include <shellapi.h>
#include <wrl.h>
#include <algorithm>
#include <atomic>
#include <deque>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>
#include "WebView2.h"

using Microsoft::WRL::Callback;
using Microsoft::WRL::ClassicCom;
using Microsoft::WRL::ComPtr;
using Microsoft::WRL::Make;
using Microsoft::WRL::RuntimeClass;
using Microsoft::WRL::RuntimeClassFlags;
namespace fs = std::filesystem;

namespace claudebackend {

namespace {
enum Op { OpWarm, OpLink, OpCancelLink, OpUnlink, OpAsk, OpNewChat, OpCallStart, OpCallEnd, OpCallMute, OpPick };
struct Cmd { Op op; unsigned id = 0; std::wstring text; bool remember = true; };
constexpr UINT WM_CB_WAKE = WM_APP + 41;   // the queue has something
constexpr UINT WM_CB_QUIT = WM_APP + 42;   // close the browser and leave the loop
constexpr UINT_PTR TIMER_ID = 7;
constexpr UINT TIMER_MS = 300;
constexpr int HOST_W = 1000, HOST_H = 800;  // the hidden page keeps a real, desktop-sized layout
inline double nowS() { return (double)GetTickCount64() / 1000.0; }

// %TEMP%\notch_voice.log: what the voice call did and, when it failed, every button label the page showed (so the selectors in
// ClaudeProtocol.h can be fixed from one real log). 256 KB cap, never throws.
void vlog(const std::wstring& line) {
    try {
        wchar_t tmp[MAX_PATH]; if (!GetTempPathW(MAX_PATH, tmp)) return;
        const std::wstring path = std::wstring(tmp) + L"notch_voice.log";
        std::error_code ec; if (fs::exists(path, ec) && fs::file_size(path, ec) > 256 * 1024) fs::remove(path, ec);
        SYSTEMTIME st; GetLocalTime(&st);
        wchar_t ts[32]; swprintf(ts, 32, L"%02d:%02d:%02d ", st.wHour, st.wMinute, st.wSecond);
        const std::wstring w = std::wstring(ts) + line + L"\n";
        const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
        std::string u((size_t)std::max(n, 0), '\0');
        if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &u[0], n, nullptr, nullptr);
        FILE* f = _wfopen(path.c_str(), L"ab"); if (!f) return;
        fwrite(u.data(), 1, u.size(), f); fclose(f);
    } catch (...) {}
}

// The lighter-browser flags from Claude Hub, plus -- important for a window nobody sees -- no background throttling.
const wchar_t* kBrowserArgs =
    L"--disable-features=msSmartScreenProtection,Translate,OptimizationHints,MediaRouter,IsolateOrigins,site-per-process,IntensiveWakeUpThrottling,CalculateNativeWinOcclusion,BackForwardCache "
    L"--disable-extensions --disable-component-update --disable-background-networking --disable-sync "
    L"--disable-default-apps --no-first-run "
    L"--disable-renderer-backgrounding --disable-backgrounding-occluded-windows --disable-background-timer-throttling "
    L"--autoplay-policy=no-user-gesture-required";   // voice calls: Claude's voice must play without a click in a window nobody sees

class EnvOptions : public RuntimeClass<RuntimeClassFlags<ClassicCom>, ICoreWebView2EnvironmentOptions> {
    static HRESULT Dup(const wchar_t* s, LPWSTR* out) {
        size_t n = (wcslen(s) + 1) * sizeof(wchar_t);
        *out = (LPWSTR)CoTaskMemAlloc(n);
        if (!*out) return E_OUTOFMEMORY;
        memcpy(*out, s, n); return S_OK;
    }
public:
    STDMETHODIMP get_AdditionalBrowserArguments(LPWSTR* v) override { return Dup(kBrowserArgs, v); }
    STDMETHODIMP put_AdditionalBrowserArguments(LPCWSTR) override { return S_OK; }
    STDMETHODIMP get_Language(LPWSTR* v) override { return Dup(L"", v); }
    STDMETHODIMP put_Language(LPCWSTR) override { return S_OK; }
    STDMETHODIMP get_TargetCompatibleBrowserVersion(LPWSTR* v) override { return Dup(L"86.0.616.0", v); }
    STDMETHODIMP put_TargetCompatibleBrowserVersion(LPCWSTR) override { return S_OK; }
    STDMETHODIMP get_AllowSingleSignOnUsingOSPrimaryAccount(BOOL* v) override { *v = FALSE; return S_OK; }
    STDMETHODIMP put_AllowSingleSignOnUsingOSPrimaryAccount(BOOL) override { return S_OK; }
};

// How the environment is created. Default: WebView2Loader.dll is loaded the first time it is needed (so Notch starts, and every
// other feature works, even where it is missing). With CLAUDE_WEBVIEW2_STATIC (WebView2LoaderStatic.lib linked in) the function
// declared by WebView2.h is called directly and no dll is needed.
using PFN_CreateEnv = HRESULT(STDAPICALLTYPE*)(PCWSTR, PCWSTR, ICoreWebView2EnvironmentOptions*, ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler*);
#ifdef CLAUDE_WEBVIEW2_STATIC
PFN_CreateEnv createEnvFn() { return &CreateCoreWebView2EnvironmentWithOptions; }
#else
PFN_CreateEnv createEnvFn() {
    static PFN_CreateEnv fn = [] {
        HMODULE m = LoadLibraryW(L"WebView2Loader.dll");
        return m ? (PFN_CreateEnv)GetProcAddress(m, "CreateCoreWebView2EnvironmentWithOptions") : nullptr;
    }();
    return fn;
}
#endif

const wchar_t* HOST_CLASS = L"NotchClaudeHost";
} // namespace

// ===========================================================================================================================
//  Shared part: what the UI thread and the worker thread both touch
// ===========================================================================================================================
struct Backend::Impl {
    std::mutex m;
    std::deque<Cmd> cmds;
    std::deque<Event> events;
    std::atomic<int> state{ (int)State::NotLinked };
    std::wstring status;                       // guarded by m
    std::atomic<bool> isLinked{ false }, isBusy{ false }, available{ true }, threadUp{ false };
    std::atomic<bool> onCall{ false };         // a voice call is starting / running (ask() is refused meanwhile)
    std::atomic<unsigned> nextId{ 1 };
    std::thread th;
    std::atomic<HWND> hwnd{ nullptr };

    Impl() {
        isLinked = notchsettings::loadClaudeLinked();
        setState(isLinked ? State::Ready : State::NotLinked);
    }
    void setState(State s, const std::wstring& text = L"") {
        std::wstring t = text;
        if (t.empty()) {
            switch (s) {
                case State::Unavailable: t = L"Not available"; break;
                case State::NotLinked:   t = L"Not linked"; break;
                case State::Linking:     t = L"Sign in in the window\u2026"; break;
                case State::Starting:    t = L"Starting the browser\u2026"; break;
                case State::Ready:       t = L"Linked \u00b7 ready"; break;
                case State::Busy:        t = L"Asking Claude\u2026"; break;
                case State::Error:       t = L"Something went wrong"; break;
            }
        }
        { std::lock_guard<std::mutex> lk(m); status = t; }
        state = (int)s;
        emit(Event::Kind::State, 0, t);
    }
    void emit(Event::Kind k, unsigned id, const std::wstring& text) {
        Event e; e.kind = k; e.id = id; e.text = text;
        std::lock_guard<std::mutex> lk(m);
        events.push_back(std::move(e));
        if (events.size() > 400) events.pop_front();
    }
    void post(Cmd c) {
        { std::lock_guard<std::mutex> lk(m); cmds.push_back(std::move(c)); }
        if (HWND h = hwnd.load()) PostMessageW(h, WM_CB_WAKE, 0, 0);
    }
    void ensureThread();
    void stopThread();
    void threadMain();
};

// ===========================================================================================================================
//  The worker: owns the host window and the WebView2. Everything here runs on the worker thread.
// ===========================================================================================================================
namespace {
struct Worker {
    Backend::Impl& I;
    HWND host = nullptr;
    ComPtr<ICoreWebView2Environment> env;
    ComPtr<ICoreWebView2Controller> ctl;
    ComPtr<ICoreWebView2> wv;
    bool creating = false;                    // environment / controller are being made
    std::vector<std::function<void()>> afterReady;
    bool navDone = false;                     // the last Navigate() finished
    bool scriptBusy = false; double scriptAt = 0;
    bool chatOpen = false;                    // a claude.ai conversation is open in the page (the next request can continue it)
    bool dead = false;                        // the browser process went away: torn down on the next tick (not from inside its own event)

    // sign-in
    bool linking = false; double linkPollAt = 0;
    bool pendingLink = false;                 // Link was pressed while the old profile was still being deleted
    static std::atomic<bool>& wiping() { static std::atomic<bool> w{ false }; return w; }

    // the request in flight
    struct Job {
        bool active = false;
        unsigned id = 0;
        std::wstring prompt;
        bool cont = false;
        enum Phase { Nav, Probe, Send, Await } phase = Nav;
        double t0 = 0, phaseAt = 0;
        int sendTries = 0;
        claudeproto::ReplyTracker tracker;
    } job;

    // the voice call in progress (one at a time; shares the hidden page with text requests, which are refused meanwhile)
    struct Call {
        bool active = false, hang = false;
        int wantMute = -1;                    // -1 nothing pending, 0 unmute, 1 mute
        enum Phase { Nav, Probe, Click, Verify, Live, Hang } phase = Nav;
        double phaseAt = 0, nextAt = 0, hangAt = 0;
        int clickTries = 0, reconnects = 0;   // reconnects: automatic retries after the page dropped the call (max 1)
        claudeproto::VoiceTracker tracker{};   // {} so Call{} can aggregate-init it (the ctor is explicit)
        std::wstring last;                    // the last status emitted (no repeats)
    } call;

    // the voice / model picker in progress (one at a time; shares the hidden page)
    struct Pick {
        bool active = false, voice = false;
        std::wstring name;
        enum Phase { Nav, Open, Read } phase = Nav;
        double phaseAt = 0, nextAt = 0;
        int tries = 0;
    } pick;

    explicit Worker(Backend::Impl& i) : I(i) {}

    // ------------------------------------------------------------------------------------------------------------------------
    //  the host window: never visible after linking; visible only while the sign-in is wanted
    // ------------------------------------------------------------------------------------------------------------------------
    static LRESULT CALLBACK WndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
        Worker* self = (Worker*)GetWindowLongPtrW(h, GWLP_USERDATA);
        if (msg == WM_NCCREATE) {
            self = (Worker*)((CREATESTRUCTW*)lp)->lpCreateParams;
            SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR)self);
        }
        if (!self) return DefWindowProcW(h, msg, wp, lp);
        switch (msg) {
            case WM_SIZE: self->layout(); return 0;
            case WM_TIMER: if (wp == TIMER_ID) self->tick(); return 0;
            case WM_CB_WAKE: self->drain(); return 0;
            case WM_CB_QUIT: self->closeBrowser(); DestroyWindow(h); return 0;
            case WM_CLOSE:                                    // the x on the sign-in window: stop linking, never destroy (it is reused)
                if (self->linking) self->endLink(false);
                else ShowWindow(h, SW_HIDE);
                return 0;
            case WM_DESTROY: PostQuitMessage(0); return 0;
        }
        return DefWindowProcW(h, msg, wp, lp);
    }
    bool createHost() {
        HINSTANCE inst = GetModuleHandleW(nullptr);
        WNDCLASSW wc{};
        wc.lpfnWndProc = WndProc; wc.hInstance = inst; wc.lpszClassName = HOST_CLASS;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW); wc.hbrBackground = CreateSolidBrush(RGB(0x1b, 0x1a, 0x17));
        RegisterClassW(&wc);                                  // fails harmlessly if it already exists
        host = CreateWindowExW(0, HOST_CLASS, L"Link your Claude account", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                               CW_USEDEFAULT, CW_USEDEFAULT, HOST_W, HOST_H, nullptr, nullptr, inst, this);
        return host != nullptr;
    }
    void layout() {
        if (!ctl || !host) return;
        RECT rc; GetClientRect(host, &rc);
        ctl->put_Bounds(rc);
    }
    void showHost(bool show) {
        if (!host) return;
        if (show) {
            const int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
            const int w = std::min(HOST_W, sw - 80), h = std::min(HOST_H, sh - 100);
            SetWindowPos(host, HWND_TOPMOST, (sw - w) / 2, (sh - h) / 2, w, h, SWP_SHOWWINDOW);   // above the notch's own always-on-top windows
            ShowWindow(host, SW_SHOW); SetForegroundWindow(host);
            if (ctl) ctl->put_IsVisible(TRUE);
        } else {
            ShowWindow(host, SW_HIDE);
            SetWindowPos(host, nullptr, 0, 0, HOST_W, HOST_H, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_HIDEWINDOW);  // back to the full desktop layout
            if (ctl) ctl->put_IsVisible(FALSE);               // hidden pages keep their size, so the page still lays out and answers
        }
        layout();
    }

    // ------------------------------------------------------------------------------------------------------------------------
    //  the browser
    // ------------------------------------------------------------------------------------------------------------------------
    void closeBrowser() {
        if (ctl) ctl->Close();                                // flushes cookies / storage to disk
        ctl.Reset(); wv.Reset(); env.Reset();
        navDone = false; chatOpen = false; scriptBusy = false; creating = false;
    }

    void ensureBrowser(std::function<void()> then) {
        if (wv) { then(); return; }
        afterReady.push_back(std::move(then));
        if (creating) return;
        creating = true;
        I.setState(State::Starting);
        PFN_CreateEnv create = createEnvFn();
        if (!create) { browserFailed(L"WebView2Loader.dll missing", true); return; }
        const std::wstring folder = notchsettings::claudeProfileDir();
        auto opts = Make<EnvOptions>();
        HRESULT hr = create(nullptr, folder.c_str(), opts.Get(),
            Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
                [this](HRESULT hrE, ICoreWebView2Environment* e) -> HRESULT {
                    if (FAILED(hrE) || !e) { browserFailed(L"WebView2 runtime missing", true); return S_OK; }
                    env = e;
                    HRESULT hrC = env->CreateCoreWebView2Controller(host,
                        Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                            [this](HRESULT hrK, ICoreWebView2Controller* c) -> HRESULT {
                                if (FAILED(hrK) || !c) { browserFailed(L"Couldn't start the browser", false); return S_OK; }
                                ctl = c; ctl->get_CoreWebView2(&wv);
                                hookBrowser();
                                ctl->put_IsVisible(linking ? TRUE : FALSE);
                                layout();
                                creating = false;
                                auto todo = std::move(afterReady); afterReady.clear();
                                for (auto& f : todo) f();
                                return S_OK;
                            }).Get());
                    if (FAILED(hrC)) browserFailed(L"Couldn't start the browser", false);
                    return S_OK;
                }).Get());
        if (FAILED(hr)) browserFailed(L"Couldn't start the browser", false);
    }

    void browserFailed(const std::wstring& why, bool unavailable) {
        creating = false; afterReady.clear();
        env.Reset(); ctl.Reset(); wv.Reset();
        if (unavailable) I.available = false;
        if (job.active) endJob(false, why);
        if (call.active) finishCall(L"failed: " + why);
        if (linking) { linking = false; showHost(false); }
        I.setState(unavailable ? State::Unavailable : (I.isLinked ? State::Error : State::NotLinked), why);
    }

    void hookBrowser() {
        EventRegistrationToken t1, t2, t3;
        wv->add_NewWindowRequested(
            Callback<ICoreWebView2NewWindowRequestedEventHandler>(
                [](ICoreWebView2*, ICoreWebView2NewWindowRequestedEventArgs* a) -> HRESULT {
                    LPWSTR p = nullptr; a->get_Uri(&p);
                    std::wstring u = p ? p : L""; CoTaskMemFree(p);
                    for (auto h : { L"accounts.google.com", L"appleid.apple.com", L"claude.ai", L"anthropic.com" })
                        if (u.find(h) != std::wstring::npos) return S_OK;   // sign-in popups are fine
                    a->put_Handled(TRUE);                                    // anything else opens in the normal browser
                    ShellExecuteW(nullptr, L"open", u.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                    return S_OK;
                }).Get(), &t1);
        wv->add_NavigationCompleted(
            Callback<ICoreWebView2NavigationCompletedEventHandler>(
                [this](ICoreWebView2*, ICoreWebView2NavigationCompletedEventArgs*) -> HRESULT { navDone = true; return S_OK; }).Get(), &t2);
        wv->add_ProcessFailed(
            Callback<ICoreWebView2ProcessFailedEventHandler>(
                [this](ICoreWebView2*, ICoreWebView2ProcessFailedEventArgs* a) -> HRESULT {
                    COREWEBVIEW2_PROCESS_FAILED_KIND k = COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_EXITED;
                    a->get_ProcessFailedKind(&k);
                    if (k == COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED) {   // the whole browser went: a new one starts next time
                        dead = true;
                        if (job.active) endJob(false, L"The hidden browser stopped. Try again.");
                        if (call.active) finishCall(L"failed: The hidden browser stopped.");
                        if (linking) endLink(false);
                    }
                    return S_OK;
                }).Get(), &t3);
        // Voice calls: the page asks for the microphone. Allowed for claude.ai only; anything else keeps the browser's default (deny).
        EventRegistrationToken t4;
        wv->add_PermissionRequested(
            Callback<ICoreWebView2PermissionRequestedEventHandler>(
                [](ICoreWebView2*, ICoreWebView2PermissionRequestedEventArgs* a) -> HRESULT {
                    COREWEBVIEW2_PERMISSION_KIND k = COREWEBVIEW2_PERMISSION_KIND_UNKNOWN_PERMISSION;
                    a->get_PermissionKind(&k);
                    if (k != COREWEBVIEW2_PERMISSION_KIND_MICROPHONE) return S_OK;
                    LPWSTR p = nullptr; a->get_Uri(&p);
                    const std::wstring u = p ? p : L""; CoTaskMemFree(p);
                    if (u.rfind(L"https://claude.ai/", 0) == 0 || u == L"https://claude.ai") a->put_State(COREWEBVIEW2_PERMISSION_STATE_ALLOW);
                    return S_OK;
                }).Get(), &t4);
    }

    void runScript(const std::wstring& js, std::function<void(const std::wstring&)> cb) {
        if (!wv) { cb(L""); return; }
        scriptBusy = true; scriptAt = nowS();
        HRESULT hr = wv->ExecuteScript(js.c_str(),
            Callback<ICoreWebView2ExecuteScriptCompletedHandler>(
                [this, cb](HRESULT hr2, LPCWSTR json) -> HRESULT {
                    scriptBusy = false;
                    cb((SUCCEEDED(hr2) && json) ? std::wstring(json) : std::wstring());
                    return S_OK;
                }).Get());
        if (FAILED(hr)) { scriptBusy = false; cb(L""); }
    }
    std::wstring withMsgs(const std::wstring& expr) const {     // hubMsgs() defined, then the expression
        return L"(function(){" + std::wstring(claudeproto::kMsgsJs) + std::wstring(claudeproto::kTextJs) + L"return " + expr + L";})()";
    }

    std::wstring withVoice(const std::wstring& expr) const {    // hubVoice() defined, then the expression
        return L"(function(){" + std::wstring(claudeproto::kVoiceJs) + L"return " + expr + L";})()";
    }

    // ------------------------------------------------------------------------------------------------------------------------
    //  commands (from the UI thread)
    // ------------------------------------------------------------------------------------------------------------------------
    void drain() {
        for (;;) {
            Cmd c;
            { std::lock_guard<std::mutex> lk(I.m); if (I.cmds.empty()) return; c = std::move(I.cmds.front()); I.cmds.pop_front(); }
            switch (c.op) {
                case OpWarm:
                    if (I.isLinked && !job.active)
                        ensureBrowser([this] { if (!job.active && !linking) { navDone = false; wv->Navigate(L"https://claude.ai/new"); I.setState(State::Ready); } });
                    break;
                case OpLink:       startLink(); break;
                case OpCancelLink: if (linking) endLink(false); break;
                case OpUnlink:     doUnlink(); break;
                case OpNewChat:    chatOpen = false; break;
                case OpAsk:        startJob(c); break;
                case OpCallStart:  startCall(); break;
                case OpCallEnd:    if (call.active) call.hang = true; break;
                case OpCallMute:   if (call.active) call.wantMute = c.remember ? 1 : 0; break;
                case OpPick:       startPick(c); break;
            }
        }
    }

    void startLink() {
        if (job.active) return;
        if (wiping()) { pendingLink = true; I.setState(State::Starting, L"Finishing the sign-out\u2026"); return; }
        pendingLink = false;
        linking = true; linkPollAt = nowS() + 2.0;
        I.setState(State::Linking);
        ensureBrowser([this] {
            if (!linking) return;
            showHost(true);
            navDone = false; wv->Navigate(L"https://claude.ai/login");
        });
    }
    void endLink(bool success) {
        linking = false; pendingLink = false;
        showHost(false);
        if (success) {
            I.isLinked = true; notchsettings::saveClaudeLinked(true);
            chatOpen = false; navDone = false;
            if (wv) wv->Navigate(L"https://claude.ai/new");
            I.setState(State::Ready);
        } else {
            I.setState(I.isLinked ? State::Ready : State::NotLinked);
        }
    }
    void doUnlink() {
        if (job.active) endJob(false, L"Unlinked.");
        if (call.active) finishCall(L"ended");
        pick.active = false;
        linking = false; pendingLink = false; showHost(false);
        if (wv) {                                             // cookies first (the login), then the whole profile once the browser is gone
            ComPtr<ICoreWebView2_2> w2; ComPtr<ICoreWebView2CookieManager> cm;
            if (SUCCEEDED(wv->QueryInterface(IID_PPV_ARGS(&w2))) && SUCCEEDED(w2->get_CookieManager(&cm)) && cm) cm->DeleteAllCookies();
        }
        closeBrowser();
        I.isLinked = false; notchsettings::saveClaudeLinked(false);
        I.setState(State::NotLinked);
        const fs::path p = notchsettings::claudeProfileDir();
        wiping() = true;
        std::thread([p] {
            for (int i = 0; i < 24; ++i) {                    // the browser process needs a moment to let go of its files
                std::error_code ec; if (!fs::exists(p, ec)) break;
                fs::remove_all(p, ec);
                if (!fs::exists(p, ec)) break;
                Sleep(500);
            }
            wiping() = false;
        }).detach();
    }

    // ------------------------------------------------------------------------------------------------------------------------
    //  a request: (navigate to a fresh chat) -> wait for the message box -> type + send -> read the reply until it is finished
    // ------------------------------------------------------------------------------------------------------------------------
    void startJob(const Cmd& c) {
        if (job.active || linking || call.active) { I.isBusy = false; I.emit(Event::Kind::Failed, c.id, L"Claude is busy."); return; }
        job = Job{};
        job.active = true; job.id = c.id; job.t0 = nowS();
        job.cont = c.remember && chatOpen;
        job.prompt = job.cont ? c.text : std::wstring(claudeproto::kPreamble) + c.text;   // a new conversation is told how to answer
        I.setState(State::Busy);
        ensureBrowser([this] {
            if (!job.active) return;
            if (!job.cont) { navDone = false; wv->Navigate(L"https://claude.ai/new"); job.phase = Job::Nav; }
            else job.phase = Job::Probe;
            job.phaseAt = nowS();
        });
    }
    void endJob(bool ok, const std::wstring& text) {
        const unsigned id = job.id;
        job.active = false;
        I.isBusy = false;
        if (ok) { I.emit(Event::Kind::Final, id, text); I.setState(State::Ready); }
        else    { I.emit(Event::Kind::Failed, id, text); I.setState(I.isLinked ? State::Error : State::NotLinked, text); }
    }

    void stepJob() {
        const double now = nowS();
        switch (job.phase) {
            case Job::Nav:
                if (navDone) { job.phase = Job::Probe; job.phaseAt = now; }
                else if (now - job.phaseAt > 40) endJob(false, L"Couldn't reach claude.ai.");
                break;
            case Job::Probe:
                runScript(claudeproto::kStateJs, [this](const std::wstring& json) {
                    if (!job.active) return;
                    const auto m = claudeproto::parseFlat(json);
                    if (claudeproto::flag(m, L"login")) {                   // the session ended: ask for a new sign-in
                        I.isLinked = false; notchsettings::saveClaudeLinked(false);
                        endJob(false, L"Signed out of claude.ai. Link your account again.");
                        I.setState(State::NotLinked, L"Signed out \u00b7 link again");
                    } else if (claudeproto::flag(m, L"composer")) { job.phase = Job::Send; job.phaseAt = nowS(); }
                    else if (nowS() - job.phaseAt > 30) endJob(false, L"claude.ai didn't finish loading.");
                });
                break;
            case Job::Send: {
                const std::wstring expr = L"(" + std::wstring(claudeproto::kSendJs) + L")(\"" + std::to_wstring(job.id) + L"\"," + claudeproto::jsLiteral(job.prompt) + L")";
                runScript(withMsgs(expr), [this](const std::wstring& json) {
                    if (!job.active) return;
                    const auto m = claudeproto::parseFlat(json);
                    if (claudeproto::flag(m, L"ok")) { chatOpen = true; job.phase = Job::Await; job.tracker.begin(nowS()); }
                    else if (++job.sendTries >= 6) endJob(false, L"Couldn't type into claude.ai (" + claudeproto::field(m, L"why") + L").");
                    else { job.phase = Job::Probe; job.phaseAt = nowS(); }
                });
                break;
            }
            case Job::Await:
                runScript(withMsgs(claudeproto::kPollJs), [this](const std::wstring& json) {
                    if (!job.active || job.phase != Job::Await) return;
                    const auto m = claudeproto::parseFlat(json);
                    if (!claudeproto::flag(m, L"ok")) return;               // a hiccup in the page: the next poll will do
                    using V = claudeproto::ReplyTracker::Verdict;
                    const V v = job.tracker.feed(claudeproto::flag(m, L"gen"), claudeproto::flag(m, L"fresh"), claudeproto::cleanReply(claudeproto::field(m, L"text")), nowS());
                    if (v == V::Partial) I.emit(Event::Kind::Partial, job.id, job.tracker.text());
                    else if (v == V::Done) endJob(true, job.tracker.text());
                    else if (v == V::Timeout) endJob(false, L"Claude didn't answer.");
                });
                break;
        }
    }

    // ------------------------------------------------------------------------------------------------------------------------
    //  a voice call: (open a chat) -> click the page's voice button -> watch the session until it is gone -> click Stop to hang up
    // ------------------------------------------------------------------------------------------------------------------------
    void emitCall(const std::wstring& text) {
        if (text == call.last) return;
        call.last = text;
        I.emit(Event::Kind::Call, 0, text);
        vlog(L"call: " + text);
    }
    void finishCall(const std::wstring& text) {
        const bool wasActive = call.active;
        call.active = false; call.hang = false;
        I.onCall = false;
        if (wasActive) { call.last.clear(); emitCall(text); }
        I.setState(I.isLinked ? State::Ready : State::NotLinked);
    }
    // Failure with a look at what the page showed: the button labels go to the log so the selectors can be fixed.
    void failCall(const std::wstring& why) {
        runScript(withVoice(claudeproto::kVoiceDumpJs), [this, why](const std::wstring& json) {
            const auto m = claudeproto::parseFlat(json);
            vlog(L"voice failed: " + why + L" | path=" + claudeproto::field(m, L"path") + L" | buttons: " + claudeproto::field(m, L"labels"));
            runScript(withVoice(claudeproto::kVoiceStopJs), [this, why](const std::wstring& j2) {   // don't leave a half-started session running in the hidden page
                vlog(L"cleanup stop: " + j2);
                finishCall(L"failed: " + why);
            });
        });
    }

    // ------------------------------------------------------------------------------------------------------------------------
    //  the voice / model picker: (go to the right page) -> click the dropdown open -> read the options (and click one)
    // ------------------------------------------------------------------------------------------------------------------------
    std::wstring withPick(const std::wstring& expr) const {
        return L"(function(){" + std::wstring(claudeproto::kPickJs) + L"return " + expr + L";})()";
    }
    void emitPick(const std::wstring& t) { I.emit(Event::Kind::Pick, 0, t); vlog(L"pick: " + t); }
    void finishPick(const std::wstring& t) {
        const bool leaveSettings = pick.voice && pick.phase != Pick::Nav;
        pick.active = false;
        if (leaveSettings && wv && !call.active) { chatOpen = false; navDone = false; wv->Navigate(L"https://claude.ai/new"); }   // back to a fresh chat
        emitPick(t);
    }
    void failPick(const std::wstring& why, const std::wstring& items = L"") {
        runScript(withVoice(claudeproto::kVoiceDumpJs), [this, why, items](const std::wstring& json) {
            const auto m = claudeproto::parseFlat(json);
            vlog(L"pick failed: " + why + L" | path=" + claudeproto::field(m, L"path") + L" | options: " + items + L" | buttons: " + claudeproto::field(m, L"labels"));
            finishPick(L"failed: " + why + (items.empty() ? L"" : L" Options: " + items));
        });
    }
    void startPick(const Cmd& c) {
        const size_t nl = c.text.find(L'\n');
        const bool voice = c.text.compare(0, nl == std::wstring::npos ? c.text.size() : nl, L"voice") == 0;
        if (pick.active || job.active || linking || !I.isLinked) { emitPick(L"failed: Claude is busy."); return; }
        if (voice && call.active) { emitPick(L"failed: Hang up first \u2014 the voice is chosen in claude.ai's settings."); return; }
        pick = Pick{};
        pick.active = true; pick.voice = voice;
        pick.name = nl == std::wstring::npos ? L"" : c.text.substr(nl + 1);
        pick.phaseAt = nowS();
        ensureBrowser([this] {
            if (!pick.active) return;
            if (pick.voice) { navDone = false; wv->Navigate(L"https://claude.ai/settings/capabilities"); pick.phase = Pick::Nav; }
            else if (call.active || chatOpen) pick.phase = Pick::Open;               // the page already has a model button
            else { navDone = false; wv->Navigate(L"https://claude.ai/new"); pick.phase = Pick::Nav; }
            pick.phaseAt = nowS(); pick.nextAt = nowS() + 0.5;
        });
    }
    void stepPick() {
        const double now = nowS();
        if (now < pick.nextAt) return;
        const std::wstring kind = pick.voice ? L"voice" : L"model";
        switch (pick.phase) {
            case Pick::Nav:
                if (navDone) { pick.phase = Pick::Open; pick.phaseAt = now; pick.nextAt = now + 1.5; }     // let the page draw
                else if (now - pick.phaseAt > 40) finishPick(L"failed: Couldn't reach claude.ai.");
                break;
            case Pick::Open:
                runScript(withPick(L"hubPickOpen(" + claudeproto::jsLiteral(kind) + L")"), [this](const std::wstring& json) {
                    if (!pick.active) return;
                    const auto m = claudeproto::parseFlat(json);
                    if (claudeproto::flag(m, L"ok")) { pick.phase = Pick::Read; pick.tries = 0; pick.nextAt = nowS() + 0.8; }
                    else if (++pick.tries >= 4) failPick(claudeproto::field(m, L"why").empty() ? L"Couldn't find the control on claude.ai." : claudeproto::field(m, L"why"));
                    else pick.nextAt = nowS() + 1.0;
                });
                break;
            case Pick::Read:
                runScript(withPick(L"hubPickRead(" + claudeproto::jsLiteral(kind) + L"," + claudeproto::jsLiteral(pick.name) + L")"), [this, kind](const std::wstring& json) {
                    if (!pick.active) return;
                    const auto m = claudeproto::parseFlat(json);
                    const std::wstring items = claudeproto::field(m, L"items"), cur = claudeproto::field(m, L"cur");
                    if (claudeproto::flag(m, L"ok")) {
                        if (pick.name.empty()) finishPick(kind + L"s: " + items + (cur.empty() ? L"" : L" (current: " + cur + L")"));
                        else finishPick(kind + L" set: " + claudeproto::field(m, L"picked"));
                    } else if (claudeproto::field(m, L"why") == L"not found") failPick(L"No " + kind + L" called \"" + pick.name + L"\".", items);
                    else if (++pick.tries >= 4) failPick(L"The " + kind + L" list didn't open.");
                    else pick.nextAt = nowS() + 0.8;
                });
                break;
        }
    }

    void startCall() {
        if (job.active || linking || call.active) { I.onCall = false; I.emit(Event::Kind::Call, 0, L"failed: busy"); return; }
        call = Call{};
        call.active = true; call.phaseAt = nowS();
        I.setState(State::Busy, L"On a call");
        emitCall(L"connecting");
        ensureBrowser([this] {
            if (!call.active) return;
            if (!chatOpen) { navDone = false; wv->Navigate(L"https://claude.ai/new"); call.phase = Call::Nav; }
            else call.phase = Call::Probe;                      // continue the open conversation (the call becomes part of it)
            call.phaseAt = nowS();
        });
    }
    void stepCall() {
        const double now = nowS();
        if (call.hang && call.phase < Call::Click) { finishCall(L"ended"); return; }      // hung up before it ever started
        if (call.hang && (call.phase == Call::Verify || call.phase == Call::Live)) call.phase = Call::Hang;
        if (now < call.nextAt) return;
        switch (call.phase) {
            case Call::Nav:
                if (navDone) { call.phase = Call::Probe; call.phaseAt = now; }
                else if (now - call.phaseAt > 40) finishCall(L"failed: Couldn't reach claude.ai.");
                break;
            case Call::Probe:
                runScript(claudeproto::kStateJs, [this](const std::wstring& json) {
                    if (!call.active) return;
                    const auto m = claudeproto::parseFlat(json);
                    if (claudeproto::flag(m, L"login")) {
                        I.isLinked = false; notchsettings::saveClaudeLinked(false);
                        I.setState(State::NotLinked, L"Signed out \u00b7 link again");
                        call.active = false; I.onCall = false; call.last.clear(); I.emit(Event::Kind::Call, 0, L"failed: Signed out of claude.ai. Link your account again.");
                    } else if (claudeproto::flag(m, L"composer")) { call.phase = Call::Click; call.phaseAt = nowS(); chatOpen = true; }
                    else if (nowS() - call.phaseAt > 30) finishCall(L"failed: claude.ai didn't finish loading.");
                });
                break;
            case Call::Click:
                runScript(withVoice(claudeproto::kVoiceStartJs), [this](const std::wstring& json) {
                    if (!call.active) return;
                    const auto m = claudeproto::parseFlat(json);
                    if (claudeproto::flag(m, L"ok")) { vlog(L"clicked: " + claudeproto::field(m, L"label")); call.phase = Call::Verify; call.tracker.begin(nowS()); call.nextAt = nowS() + 0.8; }
                    else if (++call.clickTries >= 5) failCall(L"Couldn't find the voice button on claude.ai.");
                    else call.nextAt = nowS() + 1.0;               // the page may still be drawing: try again
                });
                break;
            case Call::Verify:
            case Call::Live:
                runScript(withVoice(claudeproto::kVoiceStateJs), [this](const std::wstring& json) {
                    if (!call.active || call.phase == Call::Hang) return;
                    using V = claudeproto::VoiceTracker::Verdict;
                    const auto st = claudeproto::parseVoice(claudeproto::parseFlat(json));
                    const V v = call.tracker.feed(st, nowS());
                    if (v == V::Live) {
                        call.phase = Call::Live;
                        const std::wstring& ph = call.tracker.phase();
                        emitCall(st.muted ? L"muted" : (ph == L"listening" || ph == L"thinking" || ph == L"speaking") ? ph : L"live");
                    } else if (v == V::Ended) {
                        if (!call.hang && call.reconnects < 1) {                  // we didn't hang up: the page dropped it -- try once more
                            ++call.reconnects; call.clickTries = 0; call.phase = Call::Click; call.nextAt = nowS() + 1.0;
                            emitCall(L"connecting"); vlog(L"call dropped: reconnecting");
                        } else finishCall(L"ended");
                    }
                    else if (v == V::Timeout) failCall(L"Voice mode didn't start.");
                    call.nextAt = nowS() + 0.5;
                });
                if (call.wantMute >= 0 && call.phase == Call::Live) {       // (queued behind the poll above: the page runs scripts in order)
                    const bool mute = call.wantMute == 1; call.wantMute = -1;
                    runScript(withVoice(claudeproto::kVoiceMuteJs), [this, mute](const std::wstring&) { if (call.active) emitCall(mute ? L"muted" : L"unmuted"); });
                }
                break;
            case Call::Hang:
                if (call.hangAt == 0) call.hangAt = now;
                runScript(withVoice(claudeproto::kVoiceStateJs), [this](const std::wstring& js) {
                    if (!call.active) return;
                    const auto st = claudeproto::parseVoice(claudeproto::parseFlat(js));
                    if (st.ok && !st.active) { vlog(L"hang up: call is gone"); finishCall(L"ended"); return; }
                    if (nowS() - call.hangAt > 4.0) {       // clicking didn't end it: leaving the page always drops the session
                        runScript(withVoice(claudeproto::kVoiceDumpJs), [this](const std::wstring& j3) {
                            vlog(L"hang up: End button didn't work, reloading page. buttons: " + claudeproto::field(claudeproto::parseFlat(j3), L"labels"));
                            chatOpen = false; navDone = false; if (wv) wv->Navigate(L"https://claude.ai/new");
                            finishCall(L"ended");
                        });
                        return;
                    }
                    runScript(withVoice(claudeproto::kVoiceStopJs), [this](const std::wstring& j2) { vlog(L"hang up: " + j2); });
                });
                call.nextAt = now + 1.0;
                break;
        }
    }

    void tick() {
        const double now = nowS();
        drain();
        if (dead) { dead = false; closeBrowser(); }
        if (scriptBusy && now - scriptAt > 12) scriptBusy = false;      // a script that never came back: stop waiting for it
        if (pendingLink && !wiping()) startLink();
        if (linking && wv && !scriptBusy && now >= linkPollAt) {         // signed in yet? (the message box only exists once you are)
            linkPollAt = now + 1.2;
            runScript(claudeproto::kStateJs, [this](const std::wstring& json) {
                if (!linking) return;
                const auto m = claudeproto::parseFlat(json);
                if (claudeproto::flag(m, L"composer") && !claudeproto::flag(m, L"login")) endLink(true);
            });
        }
        if (job.active && wv && !scriptBusy) stepJob();
        if (pick.active && wv && !scriptBusy) stepPick();
        if (call.active && wv && !scriptBusy) stepCall();
    }
};
} // namespace

// ===========================================================================================================================
//  Thread + public API
// ===========================================================================================================================
void Backend::Impl::ensureThread() {
    std::lock_guard<std::mutex> lk(m);
    if (threadUp) return;
    if (th.joinable()) th.join();
    threadUp = true;
    th = std::thread([this] { threadMain(); });
}

void Backend::Impl::threadMain() {
    const HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    {
        Worker worker(*this);
        if (worker.createHost()) {
            hwnd = worker.host;
            SetTimer(worker.host, TIMER_ID, TIMER_MS, nullptr);
            worker.drain();
            MSG msg;
            while (GetMessageW(&msg, nullptr, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageW(&msg); }
            hwnd = nullptr;
        } else {
            available = false;
            setState(State::Unavailable, L"Browser window failed");
            std::lock_guard<std::mutex> lk(m);                       // nobody will answer what is queued
            for (const Cmd& c : cmds) if (c.op == OpAsk) { Event e; e.kind = Event::Kind::Failed; e.id = c.id; e.text = L"The browser host couldn't start."; events.push_back(e); }
            cmds.clear(); isBusy = false;
        }
        worker.closeBrowser();
    }
    if (SUCCEEDED(co)) CoUninitialize();
    threadUp = false;
}

void Backend::Impl::stopThread() {
    if (!th.joinable()) return;
    for (int i = 0; i < 100 && !hwnd.load() && threadUp; ++i) Sleep(20);   // the window may still be coming up
    if (HWND h = hwnd.load()) PostMessageW(h, WM_CB_QUIT, 0, 0);
    th.join();
}

Backend::Backend() : p_(new Impl) {
#ifndef CLAUDE_WEBVIEW2_STATIC
    if (!createEnvFn()) {
        p_->available = false;
        p_->setState(State::Unavailable, L"WebView2Loader.dll missing");
    }
#endif
}
Backend::~Backend() { shutdown(); }

void Backend::shutdown() { p_->stopThread(); }

void Backend::warm() {
    if (!p_->available || !p_->isLinked) return;
    p_->ensureThread();
    p_->post({ OpWarm });
}
void Backend::beginLink() {
    if (!p_->available) return;
    p_->ensureThread();
    p_->post({ OpLink });
}
void Backend::cancelLink() { if (p_->threadUp) p_->post({ OpCancelLink }); }
void Backend::unlink() {
    if (!p_->available) return;
    p_->ensureThread();
    p_->post({ OpUnlink });
}
void Backend::newChat() { if (p_->threadUp) p_->post({ OpNewChat }); }

bool Backend::startCall() {
    if (!p_->available || !p_->isLinked || p_->isBusy) return false;
    bool expected = false;
    if (!p_->onCall.compare_exchange_strong(expected, true)) return false;      // one call at a time
    p_->ensureThread();
    p_->post({ OpCallStart });
    return true;
}
void Backend::endCall() { if (p_->threadUp && p_->onCall) p_->post({ OpCallEnd }); }
void Backend::muteCall(bool mute) {
    if (!p_->threadUp || !p_->onCall) return;
    Cmd c{ OpCallMute }; c.remember = mute;
    p_->post(std::move(c));
}
bool Backend::inCall() const { return p_->onCall; }
void Backend::pickList(bool voice) { pickSet(voice, L""); }
void Backend::pickSet(bool voice, const std::wstring& name) {
    if (!p_->available || !p_->isLinked) { p_->emit(Event::Kind::Pick, 0, L"failed: Link your Claude account first."); return; }
    p_->ensureThread();
    Cmd c{ OpPick }; c.text = std::wstring(voice ? L"voice" : L"model") + L"\n" + name;
    p_->post(std::move(c));
}

unsigned Backend::ask(const std::wstring& text, bool remember) {
    if (!p_->available || !p_->isLinked || text.empty() || p_->onCall) return 0;
    bool expected = false;
    if (!p_->isBusy.compare_exchange_strong(expected, true)) return 0;      // one request at a time
    const unsigned id = p_->nextId++;
    p_->setState(State::Busy);                                             // before the post: the worker may finish before we return
    p_->ensureThread();
    Cmd c{ OpAsk, id, text, remember };
    p_->post(std::move(c));
    return id;
}

State Backend::state() const { return (State)p_->state.load(); }
std::wstring Backend::statusText() const { std::lock_guard<std::mutex> lk(p_->m); return p_->status; }
bool Backend::linked() const { return p_->isLinked; }
bool Backend::busy() const { return p_->isBusy; }

bool Backend::poll(Event& out) {
    std::lock_guard<std::mutex> lk(p_->m);
    if (p_->events.empty()) return false;
    out = std::move(p_->events.front());
    p_->events.pop_front();
    return true;
}

} // namespace claudebackend
