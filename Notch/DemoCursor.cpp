// DemoCursor.cpp -- see DemoCursor.h.
//
// Threads: one UI thread (demo window + pointer overlay + animation timer) and one detached worker thread (the script and
// every UI Automation call). UIA never runs on the UI thread, so the demo window stays responsive and Stop always works.
// The worker only talks to the UI thread through PostMessage and two atomics, and shares State through shared_ptr, so the
// window can close at any moment without the worker touching freed memory.
#include "DemoCursor.h"

#include <windows.h>
#include <shellscalingapi.h>   // GetDpiForMonitor (shcore is already linked)
#include <uiautomation.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cwctype>
#include <memory>
#include <mutex>
#include <thread>

namespace democursor {
namespace {

constexpr UINT WM_DEMO_MOVE = WM_APP + 1;     // worker -> UI: wParam = control id, lParam = move sequence number
constexpr UINT WM_DEMO_STATUS = WM_APP + 2;   // worker -> UI: lParam = new std::wstring* (UI deletes it)
enum : int { ID_EDIT = 101, ID_APPLY, ID_RESULT, ID_STOP, ID_STATUS };
constexpr COLORREF KEY = RGB(255, 0, 255);        // colour-key: these pixels of the pointer window are see-through
constexpr COLORREF ACCENT = RGB(217, 119, 87);
constexpr UINT_PTR TIMER_ID = 1;
constexpr DWORD MOVE_MS = 700;
constexpr int COUNTDOWN_S = 5;

struct State {
    std::atomic<bool> cancel{false};
    std::atomic<bool> finished{false};
    std::atomic<int> arrivedSeq{0};
    HWND win = nullptr, edit = nullptr, apply = nullptr, result = nullptr, stopBtn = nullptr, status = nullptr, ptr = nullptr;
    UINT dpi = 96;
    HFONT font = nullptr;
    // pointer animation -- UI thread only
    POINT from{}, to{}, cur{};
    DWORD t0 = 0;
    int seq = 0;
    bool moving = false;
};

std::mutex g_mu;
std::shared_ptr<State> g_state;

int S(const State* s, int v) { return MulDiv(v, (int)s->dpi, 96); }

template <class T>
struct Com {
    T* p = nullptr;
    Com() = default;
    Com(const Com&) = delete;
    Com& operator=(const Com&) = delete;
    ~Com() { if (p) p->Release(); }
    T** put() { return &p; }
    T* operator->() const { return p; }
    explicit operator bool() const { return p != nullptr; }
};

// ---------------------------------------------------------------------------------------------------------------------
//  The pointer overlay: layered (colour-keyed), click-through, non-activating, topmost. Moved with SetWindowPos only.
// ---------------------------------------------------------------------------------------------------------------------
LRESULT CALLBACK PtrProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_NCHITTEST: return HTTRANSPARENT;
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        const int d = (int)GetDpiForWindow(h);
        auto sc = [&](int v) { return MulDiv(v, d, 96); };
        RECT rc;
        GetClientRect(h, &rc);
        HBRUSH key = CreateSolidBrush(KEY);
        FillRect(dc, &rc, key);
        DeleteObject(key);
        HBRUSH fill = CreateSolidBrush(ACCENT);
        HPEN pen = CreatePen(PS_SOLID, std::max(1, sc(1)), RGB(70, 35, 25));
        HGDIOBJ ob = SelectObject(dc, fill), op = SelectObject(dc, pen);
        const POINT arrow[] = { { 0, 0 }, { 0, sc(17) }, { sc(4), sc(13) }, { sc(7), sc(20) }, { sc(10), sc(19) }, { sc(7), sc(12) }, { sc(12), sc(12) } };
        Polygon(dc, arrow, (int)(sizeof arrow / sizeof arrow[0]));
        RoundRect(dc, sc(14), sc(16), sc(76), sc(38), sc(10), sc(10));
        SelectObject(dc, ob);
        SelectObject(dc, op);
        DeleteObject(fill);
        DeleteObject(pen);
        HFONT f = CreateFontW(-sc(13), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, NONANTIALIASED_QUALITY, 0, L"Segoe UI");   // no ClearType: it would fringe against the colour key
        HGDIOBJ of = SelectObject(dc, f);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 255, 255));
        RECT tr{ sc(14), sc(16), sc(76), sc(38) };
        DrawTextW(dc, L"Claude", -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        SelectObject(dc, of);
        DeleteObject(f);
        EndPaint(h, &ps);
        return 0;
    }
    }
    return DefWindowProcW(h, m, w, l);
}

// ---------------------------------------------------------------------------------------------------------------------
//  The demo window (UI thread)
// ---------------------------------------------------------------------------------------------------------------------
void halt(State* s, const wchar_t* msg) {              // Stop: cancel queued work, hide the pointer
    s->cancel = true;
    KillTimer(s->win, TIMER_ID);
    s->moving = false;
    if (s->ptr) ShowWindow(s->ptr, SW_HIDE);
    SetWindowTextW(s->status, msg);
}

void beginMove(State* s, int id, int seq) {
    if (s->cancel) return;
    RECT r;
    GetWindowRect(id == ID_EDIT ? s->edit : s->apply, &r);   // physical screen pixels (thread is per-monitor DPI aware)
    s->from = s->cur;
    s->to = { (r.left + r.right) / 2, (r.top + r.bottom) / 2 };
    s->t0 = GetTickCount();
    s->seq = seq;
    s->moving = true;
    SetWindowPos(s->ptr, HWND_TOPMOST, s->cur.x, s->cur.y, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    SetTimer(s->win, TIMER_ID, 15, nullptr);
}

void stepMove(State* s) {
    if (!s->moving || s->cancel) { KillTimer(s->win, TIMER_ID); return; }
    const double t = std::min(1.0, (double)(GetTickCount() - s->t0) / (double)MOVE_MS);
    const double e = t < 0.5 ? 2 * t * t : 1 - std::pow(-2 * t + 2, 2) / 2;
    s->cur.x = s->from.x + (LONG)std::lround((s->to.x - s->from.x) * e);
    s->cur.y = s->from.y + (LONG)std::lround((s->to.y - s->from.y) * e);
    SetWindowPos(s->ptr, HWND_TOPMOST, s->cur.x, s->cur.y, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    if (t >= 1.0) { s->moving = false; KillTimer(s->win, TIMER_ID); s->arrivedSeq = s->seq; }
}

LRESULT CALLBACK WinProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_NCCREATE) SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR)((CREATESTRUCTW*)l)->lpCreateParams);
    State* s = (State*)GetWindowLongPtrW(h, GWLP_USERDATA);
    switch (m) {
    case WM_COMMAND:
        if (!s) break;
        if (LOWORD(w) == ID_APPLY && HIWORD(w) == BN_CLICKED) {
            wchar_t buf[256]{};
            GetWindowTextW(s->edit, buf, 256);
            std::wstring r = L"Result: ";
            r += buf[0] ? buf : L"(empty)";
            SetWindowTextW(s->result, r.c_str());
            return 0;
        }
        if (LOWORD(w) == ID_STOP) { halt(s, L"Stopped."); return 0; }
        break;
    case WM_DEMO_MOVE: if (s) beginMove(s, (int)w, (int)l); return 0;
    case WM_TIMER: if (s && w == TIMER_ID) stepMove(s); return 0;
    case WM_DEMO_STATUS: {
        std::unique_ptr<std::wstring> t((std::wstring*)l);
        if (s && !s->cancel) SetWindowTextW(s->status, t->c_str());
        return 0;
    }
    case WM_CLOSE: if (s) s->cancel = true; DestroyWindow(h); return 0;
    case WM_DESTROY:
        if (s) {
            s->cancel = true;
            KillTimer(h, TIMER_ID);
            if (s->ptr) DestroyWindow(s->ptr);
            s->ptr = nullptr;
            s->finished = true;
        }
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

// ---------------------------------------------------------------------------------------------------------------------
//  The script (worker thread): UI Automation Value + Invoke only.
// ---------------------------------------------------------------------------------------------------------------------
void say(const std::shared_ptr<State>& s, const std::wstring& t) {
    if (!IsWindow(s->win)) return;
    auto* p = new std::wstring(t);
    if (!PostMessageW(s->win, WM_DEMO_STATUS, 0, (LPARAM)p)) delete p;
}

bool nap(const std::shared_ptr<State>& s, int ms) {   // sleep that notices Stop
    for (int i = 0; i < ms; i += 20) { if (s->cancel) return false; Sleep(20); }
    return !s->cancel;
}

bool moveTo(const std::shared_ptr<State>& s, int id, int& seq) {
    ++seq;
    if (!PostMessageW(s->win, WM_DEMO_MOVE, (WPARAM)id, (LPARAM)seq)) return false;
    while (s->arrivedSeq.load() < seq) if (!nap(s, 20)) return false;
    return nap(s, 150);
}

bool getPattern(IUIAutomationElement* el, PATTERNID pid, REFIID iid, void** out) {
    Com<IUnknown> u;
    if (FAILED(el->GetCurrentPattern(pid, u.put())) || !u) return false;
    return SUCCEEDED(u->QueryInterface(iid, out));
}

void run(const std::shared_ptr<State>& s) {
    int seq = 0;
    auto fail = [&](const std::wstring& why) { say(s, L"NOT DONE: " + why + L" (no SendInput fallback was used)"); };

    for (int i = COUNTDOWN_S; i > 0; --i) {
        say(s, L"Switch to Notepad now. Starting in " + std::to_wstring(i) + L"...");
        if (!nap(s, 1000)) return;
    }
    const HWND fgBefore = GetForegroundWindow();

    Com<IUIAutomation> ui;
    if (FAILED(CoCreateInstance(__uuidof(CUIAutomation), nullptr, CLSCTX_INPROC_SERVER, __uuidof(IUIAutomation), (void**)ui.put())) || !ui) {
        fail(L"UI Automation is not available");
        return;
    }

    // 1. text field: UIA Value
    say(s, L"Pointer moving to the text field...");
    if (!moveTo(s, ID_EDIT, seq)) return;
    say(s, L"Setting the text through UIA Value...");
    {
        Com<IUIAutomationElement> el;
        if (FAILED(ui->ElementFromHandle(s->edit, el.put())) || !el) { fail(L"could not get the text field element"); return; }
        Com<IUIAutomationValuePattern> vp;
        if (!getPattern(el.p, UIA_ValuePatternId, __uuidof(IUIAutomationValuePattern), (void**)vp.put()) || !vp) { fail(L"the text field does not support UIA Value"); return; }
        BOOL ro = FALSE;
        vp->get_CurrentIsReadOnly(&ro);
        if (ro) { fail(L"the text field is read-only"); return; }
        BSTR b = SysAllocString(L"hello");
        const HRESULT hr = vp->SetValue(b);
        SysFreeString(b);
        if (FAILED(hr)) { fail(L"UIA Value.SetValue failed"); return; }
        BSTR cv = nullptr;
        vp->get_CurrentValue(&cv);
        const bool ok = cv && wcscmp(cv, L"hello") == 0;
        SysFreeString(cv);
        if (!ok) { fail(L"the text field did not keep the value"); return; }
    }
    if (!nap(s, 300)) return;

    // 2. Apply: UIA Invoke
    say(s, L"Pointer moving to Apply...");
    if (!moveTo(s, ID_APPLY, seq)) return;
    say(s, L"Pressing Apply through UIA Invoke...");
    {
        Com<IUIAutomationElement> el;
        if (FAILED(ui->ElementFromHandle(s->apply, el.put())) || !el) { fail(L"could not get the Apply element"); return; }
        Com<IUIAutomationInvokePattern> ip;
        if (!getPattern(el.p, UIA_InvokePatternId, __uuidof(IUIAutomationInvokePattern), (void**)ip.put()) || !ip) { fail(L"Apply does not support UIA Invoke"); return; }
        if (FAILED(ip->Invoke())) { fail(L"UIA Invoke failed"); return; }
    }

    // 3. verify the result label (read back through UIA, not through the window)
    bool labelOk = false;
    for (int i = 0; i < 40 && !s->cancel && !labelOk; ++i) {
        Com<IUIAutomationElement> el;
        if (SUCCEEDED(ui->ElementFromHandle(s->result, el.put())) && el) {
            BSTR nm = nullptr;
            if (SUCCEEDED(el->get_CurrentName(&nm)) && nm) labelOk = wcscmp(nm, L"Result: hello") == 0;
            SysFreeString(nm);
        }
        if (!labelOk) nap(s, 50);
    }
    if (s->cancel) return;
    const bool fgSame = GetForegroundWindow() == fgBefore;
    if (!labelOk) { fail(L"Apply was invoked but the result label did not change to \"Result: hello\""); return; }
    say(s, std::wstring(L"PASS: Value set to \"hello\", Apply invoked, label updated. ") +
           (fgSame ? L"Foreground window unchanged." : L"Note: the foreground window changed during the run."));
}

void worker(std::shared_ptr<State> s) {
    const HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    run(s);
    if (SUCCEEDED(hr)) CoUninitialize();
}

// ---------------------------------------------------------------------------------------------------------------------
//  UI thread
// ---------------------------------------------------------------------------------------------------------------------
void uiMain(std::shared_ptr<State> s) {
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);   // physical-pixel coordinates, whatever the process default
    static std::once_flag once;
    std::call_once(once, [] {
        HINSTANCE hi = GetModuleHandleW(nullptr);
        WNDCLASSEXW wc{ sizeof wc };
        wc.hInstance = hi;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wc.lpszClassName = L"NotchDemoWnd";
        wc.lpfnWndProc = WinProc;
        RegisterClassExW(&wc);
        WNDCLASSEXW pc{ sizeof pc };
        pc.hInstance = hi;
        pc.lpszClassName = L"NotchDemoPtr";
        pc.lpfnWndProc = PtrProc;
        RegisterClassExW(&pc);
    });
    HINSTANCE hi = GetModuleHandleW(nullptr);

    HMONITOR mon = MonitorFromPoint(POINT{ 0, 0 }, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{ sizeof mi };
    GetMonitorInfoW(mon, &mi);
    UINT dx = 96, dy = 96;
    if (SUCCEEDED(GetDpiForMonitor(mon, MDT_EFFECTIVE_DPI, &dx, &dy)) && dx) s->dpi = dx;

    const DWORD style = WS_CAPTION | WS_SYSMENU, ex = WS_EX_TOPMOST | WS_EX_NOACTIVATE;
    RECT rc{ 0, 0, S(s.get(), 360), S(s.get(), 196) };
    AdjustWindowRectExForDpi(&rc, style, FALSE, ex, s->dpi);
    const int x = mi.rcWork.right - (rc.right - rc.left) - S(s.get(), 24), y = mi.rcWork.top + S(s.get(), 24);
    s->win = CreateWindowExW(ex, L"NotchDemoWnd", L"Claude demo window", style, x, y, rc.right - rc.left, rc.bottom - rc.top,
                             nullptr, nullptr, hi, s.get());
    if (!s->win) { s->finished = true; return; }

    LOGFONTW lf{};
    SystemParametersInfoForDpi(SPI_GETICONTITLELOGFONT, sizeof lf, &lf, 0, s->dpi);
    s->font = CreateFontIndirectW(&lf);
    auto mk = [&](const wchar_t* cls, const wchar_t* txt, DWORD st, DWORD exs, int id, int l, int t, int w, int h) {
        HWND c = CreateWindowExW(exs, cls, txt, WS_CHILD | WS_VISIBLE | st, S(s.get(), l), S(s.get(), t), S(s.get(), w), S(s.get(), h),
                                 s->win, (HMENU)(INT_PTR)id, hi, nullptr);
        SendMessageW(c, WM_SETFONT, (WPARAM)s->font, TRUE);
        return c;
    };
    s->edit = mk(L"EDIT", L"", ES_AUTOHSCROLL | WS_BORDER, WS_EX_CLIENTEDGE, ID_EDIT, 16, 16, 328, 26);
    s->apply = mk(L"BUTTON", L"Apply", BS_PUSHBUTTON, 0, ID_APPLY, 16, 52, 100, 28);
    s->stopBtn = mk(L"BUTTON", L"Stop", BS_PUSHBUTTON, 0, ID_STOP, 128, 52, 100, 28);
    s->result = mk(L"STATIC", L"Result: (none)", SS_LEFT, 0, ID_RESULT, 16, 96, 328, 22);
    s->status = mk(L"STATIC", L"Starting...", SS_LEFT, 0, ID_STATUS, 16, 128, 328, 56);

    s->ptr = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOPMOST | WS_EX_TOOLWINDOW, L"NotchDemoPtr", L"",
                             WS_POPUP, 0, 0, S(s.get(), 84), S(s.get(), 42), nullptr, nullptr, hi, nullptr);
    if (s->ptr) SetLayeredWindowAttributes(s->ptr, KEY, 0, LWA_COLORKEY);
    s->cur = { (mi.rcWork.left + mi.rcWork.right) / 2, (mi.rcWork.top + mi.rcWork.bottom) / 2 };   // the pointer starts mid-screen, hidden

    ShowWindow(s->win, SW_SHOWNOACTIVATE);   // never steals focus: the user is about to switch to Notepad
    UpdateWindow(s->win);
    std::thread(worker, s).detach();

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    if (s->font) DeleteObject(s->font);
    s->finished = true;
}


// ---------------------------------------------------------------------------------------------------------------------
//  Ghost pointer for real actions: one lazily created thread owning a click-through pointer window.
// ---------------------------------------------------------------------------------------------------------------------
constexpr UINT WM_GHOST_GO = WM_APP + 10;
constexpr UINT_PTR GHOST_TIMER = 7;
std::atomic<HWND> g_ghost{ nullptr };
std::atomic<LONG> g_gx{ 0 }, g_gy{ 0 };
std::atomic<int> g_goSeq{ 0 }, g_arrived{ 0 };
std::atomic<ULONGLONG> g_hideAt{ 0 };          // 0 = stay visible
std::once_flag g_ghostOnce;

struct GhostAnim { POINT from{}, to{}, cur{}; ULONGLONG t0 = 0; bool moving = false, shown = false; int seq = 0; };
GhostAnim g_anim;                               // ghost thread only

LRESULT CALLBACK GhostProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_GHOST_GO) {
        g_anim.seq = (int)w;
        g_anim.from = g_anim.shown ? g_anim.cur : POINT{ g_gx.load() - 220, g_gy.load() - 160 };
        g_anim.to = { g_gx.load(), g_gy.load() };
        g_anim.t0 = GetTickCount64(); g_anim.moving = true;
        SetWindowPos(h, HWND_TOPMOST, g_anim.from.x, g_anim.from.y, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        g_anim.cur = g_anim.from; g_anim.shown = true;
        SetTimer(h, GHOST_TIMER, 15, nullptr);
        return 0;
    }
    if (m == WM_TIMER && w == GHOST_TIMER) {
        const ULONGLONG now = GetTickCount64();
        if (g_anim.moving) {
            const double t = std::min(1.0, (double)(now - g_anim.t0) / 600.0);
            const double e = t < 0.5 ? 2 * t * t : 1 - std::pow(-2 * t + 2, 2) / 2;
            g_anim.cur.x = g_anim.from.x + (LONG)std::lround((g_anim.to.x - g_anim.from.x) * e);
            g_anim.cur.y = g_anim.from.y + (LONG)std::lround((g_anim.to.y - g_anim.from.y) * e);
            SetWindowPos(h, HWND_TOPMOST, g_anim.cur.x, g_anim.cur.y, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
            if (t >= 1.0) { g_anim.moving = false; g_arrived = g_anim.seq; }
        }
        const ULONGLONG ha = g_hideAt.load();
        if (ha && now >= ha && !g_anim.moving) { ShowWindow(h, SW_HIDE); g_anim.shown = false; g_hideAt = 0; KillTimer(h, GHOST_TIMER); }
        return 0;
    }
    return PtrProc(h, m, w, l);
}

void ghostThread() {
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    HINSTANCE hi = GetModuleHandleW(nullptr);
    WNDCLASSEXW pc{ sizeof pc };
    pc.hInstance = hi; pc.lpszClassName = L"NotchGhostPtr"; pc.lpfnWndProc = GhostProc;
    RegisterClassExW(&pc);
    HWND h = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOPMOST | WS_EX_TOOLWINDOW, L"NotchGhostPtr", L"",
                             WS_POPUP, 0, 0, 84, 42, nullptr, nullptr, hi, nullptr);
    if (h) SetLayeredWindowAttributes(h, KEY, 0, LWA_COLORKEY);
    g_ghost = h;
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageW(&msg); }
}

HWND ghostWnd() {
    std::call_once(g_ghostOnce, [] { std::thread(ghostThread).detach(); });
    for (int i = 0; i < 100 && !g_ghost.load(); ++i) Sleep(10);
    return g_ghost.load();
}
}  // namespace

void ghostGlide(void* target, unsigned waitMs) {
    HWND t = (HWND)target;
    if (!t || !IsWindow(t)) return;
    HWND g = ghostWnd();
    if (!g) return;
    const DPI_AWARENESS_CONTEXT old = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);   // physical pixels
    RECT rc{};
    POINT c{};
    if (GetClientRect(t, &rc) && rc.right > 0) { c = { rc.right / 2, std::min<LONG>(rc.bottom / 2, rc.bottom - 40) }; ClientToScreen(t, &c); }
    else { GetWindowRect(t, &rc); c = { (rc.left + rc.right) / 2, (rc.top + rc.bottom) / 2 }; }
    if (old) SetThreadDpiAwarenessContext(old);
    g_hideAt = 0;
    g_gx = c.x; g_gy = c.y;
    const int seq = g_goSeq.fetch_add(1) + 1;
    PostMessageW(g, WM_GHOST_GO, (WPARAM)seq, 0);
    for (unsigned i = 0; i < waitMs && g_arrived.load() < seq; i += 15) Sleep(15);
}

void ghostRelease(unsigned lingerMs) {
    if (!g_ghost.load()) return;
    g_hideAt = GetTickCount64() + lingerMs + 1;
}

bool isCommand(const std::wstring& text) {
    size_t a = 0, b = text.size();
    while (a < b && iswspace(text[a])) ++a;
    while (b > a && iswspace(text[b - 1])) --b;
    std::wstring t = text.substr(a, b - a);
    std::transform(t.begin(), t.end(), t.begin(), [](wchar_t c) { return (wchar_t)towlower(c); });
    return t == L"demo cursor";
}

std::wstring start() {
    std::lock_guard<std::mutex> lk(g_mu);
    if (g_state && !g_state->finished) return L"The demo window is already open.";
    g_state = std::make_shared<State>();
    std::thread(uiMain, g_state).detach();
    return L"Demo window opened. Switch to Notepad now \u2014 the Claude pointer starts in 5 seconds.";
}

void stop() {
    std::shared_ptr<State> st;
    { std::lock_guard<std::mutex> lk(g_mu); st = g_state; }
    if (st && !st->finished) {
        st->cancel = true;
        if (st->win) PostMessageW(st->win, WM_CLOSE, 0, 0);
    }
}

}  // namespace democursor
