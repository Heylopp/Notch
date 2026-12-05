#include "Suggest.h"
#include "AnimVal.h"
#include "Constants.h"
#include <shellapi.h>
#include <tlhelp32.h>
#include <set>
#include <shlobj.h>
#include <wincrypt.h>
#include <ctime>
#include <cctype>
#include <cwctype>
#include <cstdio>
#include <algorithm>

namespace {

// ------------------------------------------------------------------ small helpers
std::string toUtf8(const std::wstring& w) {
    if (w.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s((size_t)std::max(n, 0), '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}
std::wstring fromUtf8(const std::string& s) {
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w((size_t)std::max(n, 0), L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
    return w;
}
std::wstring lowerW(std::wstring s) {
    std::transform(s.begin(), s.end(), s.begin(), [](wchar_t c) { return (wchar_t)towlower(c); });
    return s;
}
double unixNow() { return (double)time(nullptr); }
void localHourWday(double unixSec, int& hour, int& wday) {
    time_t t = (time_t)unixSec;
    tm lt{};
    if (localtime_s(&lt, &t) == 0) { hour = lt.tm_hour; wday = lt.tm_wday; } else { hour = 12; wday = 1; }
}

std::wstring windowTitle(HWND h) {
    wchar_t buf[256] = {};
    int n = GetWindowTextW(h, buf, 255);
    return std::wstring(buf, (size_t)std::max(n, 0));
}

// lowercase exe file name of the process that owns `h` ("chrome.exe"), or empty
std::string exeOf(HWND h) {
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (!pid) return std::string();
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!p) return std::string();
    wchar_t path[MAX_PATH * 2] = {};
    DWORD n = (DWORD)(sizeof(path) / sizeof(path[0]));
    std::string out;
    if (QueryFullProcessImageNameW(p, 0, path, &n)) {
        std::wstring full(path, n);
        size_t s = full.find_last_of(L"\\/");
        out = toUtf8(lowerW(s == std::wstring::npos ? full : full.substr(s + 1)));
    }
    CloseHandle(p);
    return out;
}

// full path of the process that owns `h`, or empty
std::wstring exePathOf(HWND h) {
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (!pid) return std::wstring();
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!p) return std::wstring();
    wchar_t path[MAX_PATH * 2] = {};
    DWORD n = (DWORD)(sizeof(path) / sizeof(path[0]));
    std::wstring out;
    if (QueryFullProcessImageNameW(p, 0, path, &n)) out.assign(path, n);
    CloseHandle(p);
    return out;
}

bool isBrowserExe(const std::string& e) {
    static const char* b[] = { "chrome.exe", "msedge.exe", "firefox.exe", "brave.exe", "opera.exe", "vivaldi.exe", "arc.exe" };
    for (const char* s : b) if (e == s) return true;
    return false;
}

// "Some chat - Claude - Google Chrome" -> "claude": the site / web app behind the active tab, learned rather than listed.
std::string tabEntity(const std::wstring& title) {
    std::vector<std::wstring> parts;
    std::wstring cur;
    for (size_t i = 0; i < title.size(); ++i) {
        const wchar_t ch = title[i];
        if ((ch == L'-' || ch == L'|' || ch == 0x2014 || ch == 0x2013) && i > 0 && i + 1 < title.size() && title[i - 1] == L' ' && title[i + 1] == L' ') { parts.push_back(cur); cur.clear(); }
        else cur += ch;
    }
    parts.push_back(cur);
    std::string last;
    for (auto& p : parts) {
        std::wstring t = lowerW(p);
        while (!t.empty() && t.front() == L' ') t.erase(t.begin());
        while (!t.empty() && t.back() == L' ') t.pop_back();
        if (t.empty()) continue;
        static const wchar_t* br[] = { L"google chrome", L"microsoft edge", L"mozilla firefox", L"firefox", L"brave", L"opera", L"vivaldi", L"arc", L"chrome", L"edge" };
        bool isBrowser = t.find(L"google chrome") != std::wstring::npos || t.find(L"microsoft edge") != std::wstring::npos;
        for (const wchar_t* b : br) if (t == b) { isBrowser = true; break; }
        if (isBrowser) continue;
        last = toUtf8(t.size() > 28 ? t.substr(0, 28) : t);
    }
    bool letter = false;
    for (unsigned char c : last) if (std::isalpha(c) || c >= 0x80) { letter = true; break; }
    return letter ? last : std::string();
}

bool isCloakedW(HWND w) {
    static HMODULE dwm = LoadLibraryW(L"dwmapi.dll");
    using Fn = HRESULT(WINAPI*)(HWND, DWORD, PVOID, DWORD);
    static Fn fn = dwm ? reinterpret_cast<Fn>(reinterpret_cast<void*>(GetProcAddress(dwm, "DwmGetWindowAttribute"))) : nullptr;
    if (!fn) return false;
    DWORD cloaked = 0;
    return SUCCEEDED(fn(w, 14 /*DWMWA_CLOAKED*/, &cloaked, sizeof(cloaked))) && cloaked != 0;
}

// What to run to start this app again: the packaged-app id for Store / UWP apps, else the exe path.
std::wstring launchTargetOf(HWND w) {
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    if (!pid) return std::wstring();
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!p) return std::wstring();
    std::wstring out;
    using Fn = LONG(WINAPI*)(HANDLE, UINT32*, PWSTR);
    static Fn fn = reinterpret_cast<Fn>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "GetApplicationUserModelId")));
    if (fn) {
        wchar_t id[256] = {};
        UINT32 n = 256;
        if (fn(p, &n, id) == ERROR_SUCCESS && n > 1) out = L"shell:AppsFolder\\" + std::wstring(id);
    }
    if (out.empty()) {
        wchar_t path[MAX_PATH * 2] = {};
        DWORD n = (DWORD)(sizeof(path) / sizeof(path[0]));
        if (QueryFullProcessImageNameW(p, 0, path, &n)) out.assign(path, n);
    }
    CloseHandle(p);
    return out;
}

struct RunCtx { std::vector<std::pair<std::string, HWND>> out; std::set<std::string> seen; std::string self; };
struct ChildFind { DWORD hostPid; HWND found; };

BOOL CALLBACK findCoreChild(HWND ch, LPARAM lp) {
    auto* f = reinterpret_cast<ChildFind*>(lp);
    DWORD pid = 0;
    GetWindowThreadProcessId(ch, &pid);
    if (pid && pid != f->hostPid) { f->found = ch; return FALSE; }
    return TRUE;
}

// every real, visible application window: Explorer folder windows count, the desktop / taskbar / Start do not
BOOL CALLBACK enumRunningCb(HWND w, LPARAM lp) {
    auto* c = reinterpret_cast<RunCtx*>(lp);
    if (!IsWindowVisible(w) || GetWindow(w, GW_OWNER)) return TRUE;
    const LONG ex = GetWindowLongW(w, GWL_EXSTYLE);
    if ((ex & WS_EX_TOOLWINDOW) && !(ex & WS_EX_APPWINDOW)) return TRUE;
    if (GetWindowTextLengthW(w) <= 0) return TRUE;
    wchar_t cls[96] = {};
    GetClassNameW(w, cls, 96);
    static const wchar_t* bad[] = { L"Progman", L"WorkerW", L"Shell_TrayWnd", L"Shell_SecondaryTrayWnd", L"NotifyIconOverflowWindow",
                                    L"TopLevelWindowForOverflowXamlIsland", L"XamlExplorerHostIslandWindow", L"Windows.UI.Core.CoreWindow" };
    for (const wchar_t* b : bad) if (wcscmp(cls, b) == 0) return TRUE;
    if (isCloakedW(w)) return TRUE;
    HWND real = w;
    std::string exe = exeOf(w);
    if (exe == "applicationframehost.exe") {                       // a Store app lives behind a frame host: find the real process
        DWORD hp = 0;
        GetWindowThreadProcessId(w, &hp);
        ChildFind f{ hp, nullptr };
        EnumChildWindows(w, findCoreChild, reinterpret_cast<LPARAM>(&f));
        if (!f.found) return TRUE;
        real = f.found; exe = exeOf(real);
    }
    static const char* noise[] = { "searchhost.exe", "startmenuexperiencehost.exe", "shellexperiencehost.exe", "textinputhost.exe", "lockapp.exe",
                                   "logonui.exe", "dwm.exe", "ctfmon.exe", "widgets.exe", "searchapp.exe" };
    if (exe.empty() || exe == c->self) return TRUE;
    for (const char* n : noise) if (exe == n) return TRUE;
    if (exe == "explorer.exe" && wcscmp(cls, L"CabinetWClass") != 0) return TRUE;   // only folder windows, not the shell itself
    if (c->seen.insert(exe).second) c->out.emplace_back(exe, real);
    return TRUE;
}

std::wstring prettyApp(const std::string& exe) {
    std::wstring w = fromUtf8(exe);
    if (w.size() > 4 && lowerW(w.substr(w.size() - 4)) == L".exe") w.resize(w.size() - 4);
    struct M { const wchar_t* k; const wchar_t* v; };
    static const M map[] = { { L"msedge", L"Edge" }, { L"chrome", L"Chrome" }, { L"code", L"VS Code" }, { L"explorer", L"Explorer" },
                             { L"whatsapp", L"WhatsApp" }, { L"whatsapp.root", L"WhatsApp" }, { L"winword", L"Word" }, { L"excel", L"Excel" },
                             { L"powerpnt", L"PowerPoint" }, { L"notepad", L"Notepad" }, { L"devenv", L"Visual Studio" } };
    for (const M& m : map) if (lowerW(w) == m.k) return m.v;
    for (auto& c : w) if (c == L'_' || c == L'-') c = L' ';
    if (!w.empty()) w[0] = (wchar_t)towupper(w[0]);
    return w;
}

bool isBrowserName(const std::wstring& appName) {
    const std::wstring a = lowerW(appName);
    for (const wchar_t* b : { L"chrome", L"edge", L"firefox", L"brave", L"opera", L"vivaldi", L"arc" })
        if (a.find(b) != std::wstring::npos) return true;
    return false;
}

bool isFullscreenWindow(HWND h) {
    if (!h || !IsWindowVisible(h) || IsIconic(h)) return false;
    wchar_t cls[64] = {};
    GetClassNameW(h, cls, 63);
    const std::wstring c = cls;
    if (c == L"Progman" || c == L"WorkerW" || c == L"Shell_TrayWnd" || c == L"Shell_SecondaryTrayWnd") return false;
    RECT r;
    if (!GetWindowRect(h, &r)) return false;
    HMONITOR mon = MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{ sizeof(mi) };
    if (!GetMonitorInfoW(mon, &mi)) return false;
    return r.left <= mi.rcMonitor.left && r.top <= mi.rcMonitor.top && r.right >= mi.rcMonitor.right && r.bottom >= mi.rcMonitor.bottom;
}

// ------------------------------------------------------------------ clipboard
// 0 = empty, 1 = has text, 2 = has something else (image, files ...) and no text
int clipboardKind() {
    if (IsClipboardFormatAvailable(CF_UNICODETEXT)) return 1;
    return CountClipboardFormats() > 0 ? 2 : 0;
}
bool clipboardIsSensitive() {   // password managers set this so clipboard tools skip the item
    static const UINT fmt = RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing");
    return fmt && IsClipboardFormatAvailable(fmt);
}
bool openClipboardRetry() {
    for (int i = 0; i < 6; ++i) { if (OpenClipboard(nullptr)) return true; Sleep(4); }
    return false;
}
std::wstring readClipboardText() {
    std::wstring out;
    if (!openClipboardRetry()) return out;
    if (HANDLE hd = GetClipboardData(CF_UNICODETEXT)) {
        if (auto* p = (const wchar_t*)GlobalLock(hd)) { out = p; GlobalUnlock(hd); }
    }
    CloseClipboard();
    return out;
}
bool setClipboardText(const std::wstring& text) {
    if (!openClipboardRetry()) return false;
    EmptyClipboard();
    const size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, bytes);
    bool ok = false;
    if (g) {
        if (void* p = GlobalLock(g)) { memcpy(p, text.c_str(), bytes); GlobalUnlock(g); ok = SetClipboardData(CF_UNICODETEXT, g) != nullptr; }
        if (!ok) GlobalFree(g);
    }
    CloseClipboard();
    return ok;
}

void sendEnter() {
    INPUT in[2] = {};
    for (auto& i : in) { i.type = INPUT_KEYBOARD; i.ki.wVk = VK_RETURN; }
    in[1].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(2, in, sizeof(INPUT));
}

void sendCtrlV() {
    INPUT in[4] = {};
    for (auto& i : in) i.type = INPUT_KEYBOARD;
    in[0].ki.wVk = VK_CONTROL;
    in[1].ki.wVk = 'V';
    in[2].ki.wVk = 'V';       in[2].ki.dwFlags = KEYEVENTF_KEYUP;
    in[3].ki.wVk = VK_CONTROL; in[3].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(4, in, sizeof(INPUT));
}

// Types text as Unicode key events: touches no clipboard at all (used when the clipboard holds an image / files
// we must not overwrite).
void typeText(const std::wstring& text) {
    std::vector<INPUT> in;
    for (wchar_t c : text) {
        INPUT d{}; d.type = INPUT_KEYBOARD; d.ki.wScan = c; d.ki.dwFlags = KEYEVENTF_UNICODE;
        INPUT u = d; u.ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
        in.push_back(d); in.push_back(u);
    }
    if (!in.empty()) SendInput((UINT)in.size(), in.data(), sizeof(INPUT));
}

std::wstring sizeLabel(unsigned long long b) {
    wchar_t buf[48];
    if (b < 1024ull) swprintf(buf, 48, L"%llu B", b);
    else if (b < 1024ull * 1024) swprintf(buf, 48, L"%.0f KB", b / 1024.0);
    else if (b < 1024ull * 1024 * 1024) swprintf(buf, 48, L"%.1f MB", b / (1024.0 * 1024.0));
    else swprintf(buf, 48, L"%.2f GB", b / (1024.0 * 1024.0 * 1024.0));
    return buf;
}

std::wstring cutW(const std::wstring& s, size_t n) {
    if (s.size() <= n) return s;
    size_t k = n;
    if (k > 0 && s[k - 1] >= 0xD800 && s[k - 1] <= 0xDBFF) --k;
    return s.substr(0, k) + L"…";
}

// ------------------------------------------------------------------ storage (DPAPI)
std::wstring dataDir() {
    wchar_t base[MAX_PATH] = {};
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    std::wstring d = n ? std::wstring(base, n) : std::wstring(L".");
    d += L"\\NotchOverlay";
    CreateDirectoryW(d.c_str(), nullptr);
    return d;
}
DATA_BLOB entropyBlob() {
    static const BYTE e[] = { 'n','o','t','c','h','-','b','r','a','i','n','-','v','1' };
    DATA_BLOB b; b.pbData = const_cast<BYTE*>(e); b.cbData = (DWORD)sizeof(e);
    return b;
}
bool writeAll(const std::wstring& path, const std::string& bytes) {
    const std::wstring tmp = path + L".tmp";
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD wrote = 0;
    bool ok = WriteFile(h, bytes.data(), (DWORD)bytes.size(), &wrote, nullptr) && wrote == bytes.size();
    CloseHandle(h);
    if (!ok) { DeleteFileW(tmp.c_str()); return false; }
    return MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
}
bool readAll(const std::wstring& path, std::string& out) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    bool ok = GetFileSizeEx(h, &sz) && sz.QuadPart >= 0 && sz.QuadPart < (64ll << 20);
    if (ok) {
        out.resize((size_t)sz.QuadPart);
        DWORD got = 0;
        ok = sz.QuadPart == 0 || (ReadFile(h, &out[0], (DWORD)sz.QuadPart, &got, nullptr) && got == (DWORD)sz.QuadPart);
    }
    CloseHandle(h);
    return ok;
}

}  // namespace

// ====================================================================== downloads
namespace {
bool isPartialName(const std::wstring& nameLower) {
    static const wchar_t* ext[] = { L".crdownload", L".part", L".partial", L".download", L".opdownload", L".tmp", L".temp", L".!ut", L".aria2", L".filepart" };
    for (const wchar_t* e : ext) {
        const size_t n = wcslen(e);
        if (nameLower.size() >= n && nameLower.compare(nameLower.size() - n, n, e) == 0) return true;
    }
    return false;
}
bool isIgnoredName(const std::wstring& nameLower) {
    if (nameLower.empty() || nameLower[0] == L'.' || nameLower.rfind(L"~$", 0) == 0 || nameLower == L"desktop.ini") return true;
    return isPartialName(nameLower);
}
}  // namespace

bool DownloadWatcher::start() {
    if (running_) return true;
    stopEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!stopEvent_) return false;
    running_ = true;
    thread_ = std::thread([this] { threadMain(); });
    return true;
}

void DownloadWatcher::stop() {
    if (!running_) return;
    running_ = false;
    if (stopEvent_) SetEvent(stopEvent_);
    if (thread_.joinable()) thread_.join();
    if (stopEvent_) { CloseHandle(stopEvent_); stopEvent_ = nullptr; }
}

bool DownloadWatcher::pop(DownloadEvent& out) {
    std::lock_guard<std::mutex> lk(mutex_);
    if (queue_.empty()) return false;
    out = std::move(queue_.front());
    queue_.pop_front();
    return true;
}

// A download is "finished" when (a) a browser renames its partial file (.crdownload / .part ...) to the real name,
// or (b) a new file appears under its final name and stops growing for ~2 s (apps that write in place).
void DownloadWatcher::threadMain() {
    PWSTR known = nullptr;
    std::wstring dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Downloads, 0, nullptr, &known)) && known) { dir = known; CoTaskMemFree(known); }
    if (dir.empty()) return;

    HANDLE h = CreateFileW(dir.c_str(), FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ev) { CloseHandle(h); return; }

    struct Cand { ULONGLONG size = 0, lastChangeMs = 0; };
    std::map<std::wstring, Cand> cands;                       // new files under their final name, waiting to stop growing
    std::map<std::wstring, ULONGLONG> recent;                 // name -> when it was last reported (dedupe)
    alignas(DWORD) BYTE buf[32 * 1024];

    auto report = [&](const std::wstring& name) {
        const std::wstring full = dir + L"\\" + name;
        WIN32_FILE_ATTRIBUTE_DATA fa{};
        if (!GetFileAttributesExW(full.c_str(), GetFileExInfoStandard, &fa)) return;
        if (fa.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return;
        const ULONGLONG now = GetTickCount64();
        auto it = recent.find(name);
        if (it != recent.end() && now - it->second < 10000) return;
        recent[name] = now;
        if (recent.size() > 200) recent.clear();
        DownloadEvent d;
        d.path = full;
        d.size = ((unsigned long long)fa.nFileSizeHigh << 32) | fa.nFileSizeLow;
        std::lock_guard<std::mutex> lk(mutex_);
        queue_.push_back(std::move(d));
        while (queue_.size() > 8) queue_.pop_front();
    };

    while (running_) {
        OVERLAPPED ov{};
        ov.hEvent = ev;
        ResetEvent(ev);
        if (!ReadDirectoryChangesW(h, buf, sizeof(buf), FALSE,
                                   FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE,
                                   nullptr, &ov, nullptr)) break;
        HANDLE waits[2] = { ev, stopEvent_ };
        bool got = false;
        while (running_) {
            DWORD w = WaitForMultipleObjects(2, waits, FALSE, cands.empty() ? INFINITE : 500);
            if (w == WAIT_OBJECT_0) { got = true; break; }
            if (w == WAIT_OBJECT_0 + 1) break;
            // timeout: see which candidates have stopped growing
            const ULONGLONG now = GetTickCount64();
            for (auto it = cands.begin(); it != cands.end();) {
                const std::wstring full = dir + L"\\" + it->first;
                WIN32_FILE_ATTRIBUTE_DATA fa{};
                if (!GetFileAttributesExW(full.c_str(), GetFileExInfoStandard, &fa)) { it = cands.erase(it); continue; }
                const ULONGLONG sz = ((ULONGLONG)fa.nFileSizeHigh << 32) | fa.nFileSizeLow;
                if (sz != it->second.size) { it->second.size = sz; it->second.lastChangeMs = now; ++it; continue; }
                if (now - it->second.lastChangeMs >= 2000 && sz > 0) { report(it->first); it = cands.erase(it); }
                else ++it;
            }
        }
        if (!got) { CancelIoEx(h, &ov); break; }

        DWORD bytes = 0;
        if (!GetOverlappedResult(h, &ov, &bytes, FALSE) || bytes == 0) continue;
        bool prevWasPartialOld = false;
        for (BYTE* p = buf;;) {
            auto* fn = reinterpret_cast<FILE_NOTIFY_INFORMATION*>(p);
            std::wstring name(fn->FileName, fn->FileNameLength / sizeof(wchar_t));
            const std::wstring low = lowerW(name);
            switch (fn->Action) {
                case FILE_ACTION_RENAMED_OLD_NAME:
                    prevWasPartialOld = isPartialName(low);
                    break;
                case FILE_ACTION_RENAMED_NEW_NAME:
                    if (prevWasPartialOld && !isIgnoredName(low)) report(name);   // browser finished: partial -> final name
                    prevWasPartialOld = false;
                    break;
                case FILE_ACTION_ADDED:
                    if (!isIgnoredName(low)) { Cand& c = cands[name]; c.lastChangeMs = GetTickCount64(); }
                    prevWasPartialOld = false;
                    break;
                case FILE_ACTION_MODIFIED: {
                    auto it = cands.find(name);
                    if (it != cands.end()) it->second.lastChangeMs = GetTickCount64();
                    prevWasPartialOld = false;
                    break;
                }
                case FILE_ACTION_REMOVED:
                    cands.erase(name);
                    prevWasPartialOld = false;
                    break;
                default: break;
            }
            if (fn->NextEntryOffset == 0) break;
            p += fn->NextEntryOffset;
        }
    }
    CloseHandle(ev);
    CloseHandle(h);
}

// ====================================================================== engine: lifecycle + storage
bool SuggestEngine::start() {
    enabled_ = GetFileAttributesW((dataDir() + L"\\suggest.off").c_str()) == INVALID_FILE_ATTRIBUTES;
    autoSend_ = GetFileAttributesW((dataDir() + L"\\autosend.off").c_str()) == INVALID_FILE_ATTRIBUTES;
    learning_ = LEARN_FROM_TYPING;
    load();
    lastSaveSteady_ = now_seconds();
    downloads_.start();
    clipSeq_ = GetClipboardSequenceNumber();
    return true;
}

void SuggestEngine::stop() {
    downloads_.stop();
    if (dirty_) save();
}

void SuggestEngine::setAutoSend(bool on) {
    autoSend_ = on;
    const std::wstring flag = dataDir() + L"\\autosend.off";
    if (on) DeleteFileW(flag.c_str());
    else {
        HANDLE h = CreateFileW(flag.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    }
}

void SuggestEngine::setEnabled(bool on) {
    enabled_ = on;
    const std::wstring flag = dataDir() + L"\\suggest.off";
    if (on) DeleteFileW(flag.c_str());
    else {
        HANDLE h = CreateFileW(flag.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
        pending_.clear();
        typed_.clear();
    }
}

void SuggestEngine::save() {
    const std::string blob = brain_.serialize();
    DATA_BLOB in; in.pbData = (BYTE*)blob.data(); in.cbData = (DWORD)blob.size();
    DATA_BLOB ent = entropyBlob(), out{};
    if (!CryptProtectData(&in, L"NotchOverlay brain", &ent, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return;
    std::string bytes = "NBR1";
    bytes.append((const char*)out.pbData, out.cbData);
    LocalFree(out.pbData);
    if (writeAll(dataDir() + L"\\brain.dat", bytes)) dirty_ = false;
    if (logDirty_ && now_seconds() - lastLogSave_ > 60.0) { lastLogSave_ = now_seconds(); saveLog(); }   // the event log is bigger: at most once a minute
}

bool SuggestEngine::saveLog() {
    const std::string blob = log_.save();
    DATA_BLOB in; in.pbData = (BYTE*)blob.data(); in.cbData = (DWORD)blob.size();
    DATA_BLOB ent = entropyBlob(), out{};
    if (!CryptProtectData(&in, L"NotchOverlay events", &ent, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return false;
    std::string bytes = "NLG1";
    bytes.append((const char*)out.pbData, out.cbData);
    LocalFree(out.pbData);
    if (!writeAll(dataDir() + L"\\events.dat", bytes)) return false;
    logDirty_ = false;
    return true;
}

bool SuggestEngine::loadLog() {
    std::string bytes;
    if (!readAll(dataDir() + L"\\events.dat", bytes) || bytes.size() < 5 || bytes.compare(0, 4, "NLG1") != 0) return false;
    DATA_BLOB in; in.pbData = (BYTE*)bytes.data() + 4; in.cbData = (DWORD)(bytes.size() - 4);
    DATA_BLOB ent = entropyBlob(), out{};
    if (!CryptUnprotectData(&in, nullptr, &ent, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return false;
    log_.load(std::string((const char*)out.pbData, out.cbData));
    LocalFree(out.pbData);
    return true;
}

bool SuggestEngine::load() {
    loadLog();
    std::string bytes;
    if (!readAll(dataDir() + L"\\brain.dat", bytes) || bytes.size() < 5 || bytes.compare(0, 4, "NBR1") != 0) return false;
    DATA_BLOB in; in.pbData = (BYTE*)bytes.data() + 4; in.cbData = (DWORD)(bytes.size() - 4);
    DATA_BLOB ent = entropyBlob(), out{};
    if (!CryptUnprotectData(&in, nullptr, &ent, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return false;
    const std::string blob((const char*)out.pbData, out.cbData);
    LocalFree(out.pbData);
    return brain_.load(blob);
}

std::wstring SuggestEngine::status() const {
    std::wstring s = enabled_ ? L"Suggestions are on" : L"Suggestions are off";
    s += L" · remembering " + std::to_wstring(brain_.replies.size()) + L" of your replies";
    s += L" · " + std::to_wstring(brain_.habits.size()) + L" habits · " + std::to_wstring(brain_.ctx.size()) + L" context patterns";
    s += L" · learning from typing: ";
    s += learning_ ? L"on" : L"off";
    s += L".";
    {   // what the brain actually leans on (counts and scores only, never message text)
        const double ux = unixNow();
        int hour, wday;
        localHourWday(ux, hour, wday);
        auto pct = [](double p) { return std::to_wstring((int)std::lround(std::clamp(p, 0.0, 1.0) * 100.0)) + L"%"; };
        std::wstring apps, songs, ev, who;
        for (const auto& r : brain_.habits.rank("app", ux, hour, wday, std::string(), 3))
            apps += (apps.empty() ? L"" : L", ") + prettyApp(r.item->key) + L" " + pct(r.score);
        for (const auto& r : brain_.habits.rank("song", ux, hour, wday, std::string(), 3))
            songs += (songs.empty() ? L"" : L", ") + cutW(fromUtf8(r.item->label), 28) + L" " + pct(r.score);
        std::vector<std::pair<double, std::string>> opens;
        for (const auto& key : brain_.ctx.actionsWithPrefix("open:")) opens.emplace_back(brain_.ctx.evidence(key).pos, key.substr(5));
        std::sort(opens.begin(), opens.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        for (size_t i = 0; i < opens.size() && i < 3; ++i) {
            const auto e = brain_.ctx.evidence("open:" + opens[i].second);
            ev += (ev.empty() ? L"" : L", ") + prettyApp(opens[i].second) + L" " + std::to_wstring((int)std::lround(e.pos)) + L"/" + std::to_wstring((int)std::lround(e.tot));
        }
        const auto cc = brain_.replies.contactCounts();
        for (size_t i = 0; i < cc.size() && i < 3; ++i)
            who += (who.empty() ? L"" : L", ") + fromUtf8(cc[i].first) + L" \u00D7" + std::to_wstring(cc[i].second);
        if (!apps.empty())  s += L" Top apps: " + apps + L".";
        if (!songs.empty()) s += L" Top songs: " + songs + L".";
        if (!ev.empty())    s += L" Launch evidence (seen/samples): " + ev + L".";
        if (!who.empty())   s += L" Replies kept per contact: " + who + L".";
        s += L" Event log: " + std::to_wstring(log_.size()) + L" events (masked), " + std::to_wstring(brain_.seq.edges()) + L" learned sequences.";
        if (eager_)         s += L" Eager mode is ON.";
    }
    s += L" Stored only on this PC, encrypted. Say “forget everything” to wipe it.";
    return s;
}

std::vector<std::pair<std::wstring, std::wstring>> SuggestEngine::rememberedReplyExamples() const {
    std::vector<std::pair<std::wstring, std::wstring>> out;
    for (const auto& example : brain_.replies.replyExamples())
        out.emplace_back(fromUtf8(example.first), fromUtf8(example.second));
    return out;
}

void SuggestEngine::forgetEverything() {
    brain_.clear(); log_.clear(); logDirty_ = true; lastLogSave_ = 0.0; events_.clear(); shownCtx_.clear(); ignoredAt_.clear();
    pending_.clear();
    typed_.clear();
    accepted_ = Accepted{};
    lastIn_ = Incoming{};
    save();
}

size_t SuggestEngine::forgetContact(const std::wstring& name) {
    const size_t before = brain_.replies.size();
    brain_.replies.forgetContact(toUtf8(name));
    dirty_ = true;
    save();
    return before - brain_.replies.size();
}

// ====================================================================== engine: gate + pending
brain::UserState SuggestEngine::userState(const SuggestContext& ctx) const {
    brain::UserState u;
    u.fullscreen = fullscreen_;
    u.dnd = !enabled_;
    u.notchBusy = ctx.notchBusy;
    u.secSinceKey = std::max(0.0, ctx.now - lastKeySteady_);
    return u;
}

void SuggestEngine::addPending(const std::shared_ptr<sg::Item>& it) {
    pending_.erase(std::remove_if(pending_.begin(), pending_.end(),
                                  [&](const std::shared_ptr<sg::Item>& p) { return p->dedupe == it->dedupe; }), pending_.end());
    pending_.insert(pending_.begin(), it);
    while (pending_.size() > 12) pending_.pop_back();
}

SuggestDecision SuggestEngine::decide(const std::shared_ptr<sg::Item>& it, float urgency, const SuggestContext& ctx, bool engineScored) {
    SuggestDecision d;
    const std::string kind = sg::kindName(it->kind);
    // "is this a good moment?": P(you accept this kind of card | typing state, app, hour, recent ignores...) and a little
    // exploration noise that shrinks as that kind of card collects evidence
    ignoredAt_.erase(std::remove_if(ignoredAt_.begin(), ignoredAt_.end(), [&](double t) { return ctx.now - t > 1800.0; }), ignoredAt_.end());
    int hour, wday;
    localHourWday(unixNow(), hour, wday);
    const brain::FeatVec f = brain::ContextModel::interruptFeats(kind, fgExe_, std::max(0.0, ctx.now - lastKeySteady_), running_.size(), hour,
                                                                 ctx.now - lastShownAt_, (int)ignoredAt_.size(), ctx.now - dwellStart_ < 5.0, fullscreen_);
    const double q = brain_.ctx.acceptProb(f), nz = eager_ ? 1.0 : brain_.ctx.noise(kind), c0 = it->confidence;
    it->confidence = (float)(engineScored ? std::clamp(1.7 * c0 * q * nz, 0.0, 0.95) : std::clamp(c0 * (0.55 + 0.9 * q) * nz, 0.0, 0.97));

    if (eager_) it->confidence = std::max(it->confidence, 0.55f);        // developer mode: let it through the gate
    brain::Candidate c;
    c.kind = kind; c.confidence = it->confidence; c.urgency = urgency;
    d.tier = brain_.gate.decide(c, userState(ctx), unixNow());
    it->tier = d.tier;
    if (d.tier != brain::Tier::Drop) {
        d.item = it; addPending(it);
        shownCtx_[it->id] = f;
        if (shownCtx_.size() > 64) shownCtx_.erase(shownCtx_.begin());
        if (d.tier != brain::Tier::Silent) lastShownAt_ = ctx.now;
    }
    return d;
}

void SuggestEngine::markShown(const std::shared_ptr<sg::Item>& item, brain::Tier tier) {
    if (!item) return;
    item->tier = tier;
    if (tier == brain::Tier::Pop || tier == brain::Tier::Pulse) item->shownLoud = true;
    brain_.gate.shown(tier, unixNow());
    dirty_ = true;
}

void SuggestEngine::expire(double now) {
    for (auto& it : pending_) {
        if (now < it->expires || it->resolved) continue;
        it->resolved = true;
        if (it->shownLoud) { brain_.gate.feedback(sg::kindName(it->kind), false, true); learnFrom(it, false, 0.85); dirty_ = true; }   // it was offered and left alone
    }
    pending_.erase(std::remove_if(pending_.begin(), pending_.end(),
                                  [&](const std::shared_ptr<sg::Item>& p) { return p->resolved || now >= p->expires; }), pending_.end());
}

std::vector<std::shared_ptr<sg::Item>> SuggestEngine::pending(double now) {
    std::vector<std::shared_ptr<sg::Item>> out;
    for (auto& p : pending_) if (!p->resolved && now < p->expires) out.push_back(p);
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a->created > b->created; });
    return out;
}

void SuggestEngine::ignored(const std::shared_ptr<sg::Item>& item) {
    if (!item || item->resolved || !item->shownLoud) return;
    if (item->forced) { item->shownLoud = false; return; }
    item->shownLoud = false;                       // counted once; it stays available in the hub until it expires
    brain_.gate.feedback(sg::kindName(item->kind), false, true);
    learnFrom(item, false, 0.85);
    dirty_ = true;
}

void SuggestEngine::dismiss(const std::shared_ptr<sg::Item>& item) {
    if (!item || item->resolved) return;
    item->resolved = true;
    if (item->forced) { pending_.erase(std::remove(pending_.begin(), pending_.end(), item), pending_.end()); return; }   // a test: learns nothing
    brain_.gate.feedback(sg::kindName(item->kind), false, false);
    learnFrom(item, false, 0.5);
    if (item->kind == sg::Kind::Reply)
        for (const auto& c : item->chips) brain_.replies.feedback(item->contact, toUtf8(c.label), false, unixNow());
    dirty_ = true;
    pending_.erase(std::remove(pending_.begin(), pending_.end(), item), pending_.end());
}

void SuggestEngine::remove(const std::shared_ptr<sg::Item>& item) {
    if (!item) return;
    item->resolved = true;
    pending_.erase(std::remove(pending_.begin(), pending_.end(), item), pending_.end());
}

// ====================================================================== engine: notifications -> replies / codes
SuggestDecision SuggestEngine::onNotification(const std::shared_ptr<NotifEvent>& ev, const SuggestContext& ctx) {
    SuggestDecision none;
    if (!enabled_ || !ev || ev->appName.empty()) return none;       // (AirPlay and other internal popups have no app name)
    const double ux = unixNow();
    const std::string title = toUtf8(ev->title), body = toUtf8(ev->body);
    pushEvent("notif:" + toUtf8(lowerW(ev->appName)), ctx.now);
    if (body.empty()) return none;

    const std::string code = brain::findVerificationCode(title + " " + body);

    // remember who just wrote, for learning how you answer (a code message is not a conversation)
    lastIn_.contact = title; lastIn_.text = body; lastIn_.appName = ev->appName; lastIn_.steady = ctx.now;
    lastIn_.answered = !code.empty(); lastIn_.browser = isBrowserName(ev->appName);
    typed_.clear(); typedDirty_ = false;

    auto it = std::make_shared<sg::Item>();
    it->id = nextId_++;
    it->created = ctx.now;
    it->contact = title; it->appName = ev->appName; it->incoming = ev->body; it->source = ev;
    it->title = ev->title; it->subtitle = ev->body;

    if (!code.empty()) {
        it->kind = sg::Kind::Code;
        it->dedupe = "code:" + code;
        it->title = ev->appName.empty() ? L"Verification code" : ev->appName;
        it->subtitle = L"Code " + fromUtf8(code);
        sg::Chip c; c.label = L"Copy"; c.act = sg::Act::CopyText; c.arg = fromUtf8(code);
        c.why = L"This looks like a one-time code";
        it->chips.push_back(c);
        it->confidence = 0.95f;
        it->expires = ctx.now + SUGGEST_TTL_CODE;
        return decide(it, 0.95f, ctx);
    }

    auto sug = brain_.replies.suggest(title, body, ux, title, 3);
    if (sug.empty()) return none;
    it->kind = sg::Kind::Reply;
    it->dedupe = "reply:" + brain::lowerUtf8(title);
    for (const auto& s : sug) {
        sg::Chip c;
        c.label = fromUtf8(s.text); c.why = fromUtf8(s.why); c.act = sg::Act::PasteText; c.arg = c.label;
        it->chips.push_back(std::move(c));
    }
    it->confidence = sug[0].confidence;
    it->expires = ctx.now + SUGGEST_TTL_REPLY;
    return decide(it, 0.85f, ctx);
}

// ====================================================================== test mode (forced suggestions)
// Everything below builds REAL cards from what the brain and the sensors hold right now, but skips the learned
// thresholds, the cooldowns and the gate. Items are flagged `forced`: accepting / dismissing / ignoring them teaches
// the brain nothing, and a forced reply is never auto-sent.
void SuggestEngine::setEager(bool on) {
    eager_ = on;
    brain_.ctx.setEager(on);
    brain::Gate::Tuning t;                                   // defaults
    if (on) { t.pop = 0.15f; t.pulse = 0.10f; t.silent = 0.02f; t.popGap = 2.0; t.pulseGap = 1.0; t.popsPerDay = 1000; t.typingQuiet = 0.3; }
    brain_.gate.t = t;
}

std::vector<std::shared_ptr<sg::Item>> SuggestEngine::testReply(const std::wstring& contactW, const std::wstring& messageW,
                                                                const SuggestContext& ctx, std::wstring& whyNone) {
    std::vector<std::shared_ptr<sg::Item>> out;
    const std::string contact = toUtf8(contactW), msg = toUtf8(messageW);
    if (msg.empty()) { whyNone = L"there is no message to answer"; return out; }
    if (brain_.replies.size() == 0) {
        whyNone = L"it hasn't learned any of your replies yet (answer a few chats that just notified you)";
        return out;
    }
    const auto sug = brain_.replies.suggest(contact, msg, unixNow(), contact, 3, 0.01f);
    if (sug.empty()) {
        whyNone = L"none of the " + std::to_wstring(brain_.replies.size()) + L" replies it remembers look like that message";
        return out;
    }
    auto it = std::make_shared<sg::Item>();
    it->id = nextId_++;
    it->kind = sg::Kind::Reply;
    it->forced = true;
    it->dedupe = "forced:reply";
    it->contact = contact;
    it->appName = lastIn_.appName;                           // where a click puts the text (empty: it is just copied)
    it->incoming = messageW;
    it->title = contactW.empty() ? L"Test" : contactW;
    it->subtitle = L"Forced \u00B7 " + cutW(messageW, 60);
    for (const auto& s : sug) {
        sg::Chip c;
        c.label = fromUtf8(s.text); c.why = fromUtf8(s.why); c.arg = c.label;
        c.act = it->appName.empty() ? sg::Act::CopyText : sg::Act::PasteText;
        it->chips.push_back(std::move(c));
    }
    it->confidence = sug[0].confidence;
    it->created = ctx.now; it->expires = ctx.now + 30.0;
    out.push_back(it);
    return out;
}

std::vector<std::shared_ptr<sg::Item>> SuggestEngine::forceSuggest(const SuggestContext& ctx, std::wstring& whyNone) {
    struct Cand { std::shared_ptr<sg::Item> it; double score; };
    std::vector<Cand> cands;
    std::vector<std::wstring> why;
    const double now = ctx.now, ux = unixNow();
    int hour, wday;
    localHourWday(ux, hour, wday);
    auto pct = [](double p) { return std::to_wstring((int)std::lround(std::clamp(p, 0.0, 1.0) * 100.0)) + L"%"; };
    auto fresh = [&](sg::Kind k, const std::string& dedupe) {
        auto it = std::make_shared<sg::Item>();
        it->id = nextId_++; it->kind = k; it->forced = true; it->dedupe = dedupe;
        it->created = now; it->expires = now + 30.0;
        return it;
    };
    auto isRunning = [&](const std::string& exe) { return exe == fgExe_ || std::find(running_.begin(), running_.end(), exe) != running_.end(); };
    auto launchable = [&](const std::wstring& target) {
        return !target.empty() && (target.rfind(L"shell:", 0) == 0 || GetFileAttributesW(target.c_str()) != INVALID_FILE_ATTRIBUTES);
    };
    auto appItem = [&](const std::string& exe, const std::wstring& target, const std::wstring& why, double conf) {
        auto it = fresh(sg::Kind::App, "forced:app:" + exe);
        it->title = L"Open " + prettyApp(exe) + L"?";
        it->subtitle = L"Forced \u00B7 " + why;
        sg::Chip c; c.label = L"Open"; c.act = sg::Act::OpenFile; c.arg = target; c.why = why;
        it->chips.push_back(c);
        it->confidence = (float)conf;
        return it;
    };

    // ---- apps: the model's own ranking of everything it could open, however unsure
    {
        const auto cx = brain_.ctx.build(ctxInput(now));
        struct A { std::string exe; std::wstring target; double p, p0; };
        std::vector<A> apps;
        size_t known = 0, open = 0;
        for (const auto& key : brain_.ctx.actionsWithPrefix("open:")) {
            ++known;
            const std::string exe = key.substr(5);
            if (isRunning(exe)) { ++open; continue; }
            const std::wstring target = fromUtf8(brain_.ctx.target(key));
            if (!launchable(target)) continue;
            const auto v = brain_.ctx.assess(key, cx);
            apps.push_back({ exe, target, v.p, v.p0 });
        }
        std::sort(apps.begin(), apps.end(), [](const A& a, const A& b) { return a.p > b.p; });
        for (size_t i = 0; i < apps.size() && i < 2; ++i) {
            const A& a = apps[i];
            cands.push_back({ appItem(a.exe, a.target, pct(a.p) + L" chance now (usually " + pct(a.p0) + L")", a.p), 0.05 + 0.7 * a.p });
        }
        if (apps.empty()) {                                  // nothing from the context model: fall back to plain habit
            for (const auto& r : brain_.habits.rank("app", ux, hour, wday, fgExe_, 6)) {
                const std::string exe = r.item->key;
                const std::wstring target = fromUtf8(r.item->label);
                if (isRunning(exe) || !launchable(target)) continue;
                cands.push_back({ appItem(exe, target, L"you open it often (habit score " + pct(r.score) + L")", r.score), 0.05 + 0.5 * r.score });
                break;
            }
            if (cands.empty())
                why.push_back(known == 0 ? L"no app launches learned yet"
                                         : open == known ? L"every app it has learned is already open"
                                                         : L"no learned app has a launchable target");
        }
    }

    // ---- paste: the newest copy, to where it most likely goes
    if (clipHist_.empty()) why.push_back(L"nothing copied since the notch started");
    else {
        const ClipEntry& e = clipHist_.back();
        const auto cx = brain_.ctx.build(ctxInput(now));
        std::string dst;
        double bp = 0.0;
        for (const auto& key : brain_.ctx.actionsWithPrefix("paste:")) {
            const std::string d = key.substr(6);
            if (d == e.src || isRunning(d) == false) continue;       // (must be open to paste into)
            const double p = brain_.ctx.assess(key, cx).p;
            if (p > bp) { bp = p; dst = d; }
        }
        if (dst.empty()) { brain::PasteModel::Pred pr; if (brain_.paste.predict(e.src, ux, pr) && pr.dst != e.src && isRunning(pr.dst)) dst = pr.dst; }
        if (dst.empty()) for (const auto& r : recentFg_) if (r != e.src) { dst = r; break; }
        if (dst.empty() && fgExe_ != e.src) dst = fgExe_;
        std::wstring preview = e.text;
        for (auto& ch : preview) if (ch == L'\r' || ch == L'\n' || ch == L'\t') ch = L' ';
        auto it = fresh(sg::Kind::Paste, "forced:paste");
        it->title = cutW(preview, 60);
        if (dst.empty()) it->subtitle = L"Forced \u00B7 paste into whatever is in front \u00B7 copied in " + prettyApp(e.src);
        else {
            it->subtitle = L"Forced \u00B7 paste into " + prettyApp(dst) + L" \u00B7 copied in " + prettyApp(e.src);
            it->appName = fromUtf8(dst);
            if (it->appName.size() > 4 && lowerW(it->appName.substr(it->appName.size() - 4)) == L".exe") it->appName.resize(it->appName.size() - 4);
        }
        sg::Chip c; c.label = L"Paste"; c.act = sg::Act::PasteClipboard;
        c.why = dst.empty() ? L"Your latest copy, into the window in front" : L"Your latest copy, into where it usually goes";
        it->chips.push_back(c);
        it->confidence = (float)std::max(bp, 0.5);
        cands.push_back({ it, 0.8 });
    }

    // ---- play: what is playing now
    if (curTrack_.empty()) why.push_back(L"nothing is playing");
    else {
        auto it = fresh(sg::Kind::Play, "forced:play");
        it->title = L"Play it again?";
        it->subtitle = L"Forced \u00B7 " + cutW(curLabel_, 50);
        sg::Chip c; c.label = L"Play"; c.act = sg::Act::PlayAgain; c.why = L"This is what's playing now";
        it->chips.push_back(c);
        it->confidence = 0.5f;
        cands.push_back({ it, 0.1 });
    }

    // ---- reply: the last message that arrived, answered from memory with the confidence floor lowered
    if (lastIn_.text.empty() || now - lastIn_.steady > 1800.0) why.push_back(L"no recent message to answer");
    else {
        std::wstring w;
        auto r = testReply(fromUtf8(lastIn_.contact), fromUtf8(lastIn_.text), ctx, w);
        if (r.empty()) why.push_back(w);
        else cands.push_back({ r[0], 1.0 + r[0]->confidence });
    }

    std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) { return a.score > b.score; });
    std::vector<std::shared_ptr<sg::Item>> out;
    for (const auto& c : cands) { if ((int)out.size() >= sg::MAX_ROWS) break; out.push_back(c.it); }
    if (out.empty()) {
        whyNone.clear();
        for (size_t i = 0; i < why.size(); ++i) { if (i) whyNone += L" \u00B7 "; whyNone += why[i]; }
    }
    return out;
}

// ====================================================================== engine: tick (foreground, clipboard, downloads)
void SuggestEngine::tick(const SuggestContext& ctx, std::vector<SuggestDecision>& out) {
    if (!enabled_) return;
    const double now = ctx.now;

    if (now >= nextFgPoll_) { nextFgPoll_ = now + 0.25; pollForeground(ctx, out); }
    if (now >= nextBuildScan_) { nextBuildScan_ = now + 4.0; scanBuild(ctx, out); }
    if (now >= nextRunScan_) { nextRunScan_ = now + 5.0; scanRunning(ctx); }
    if (now >= nextBusyScan_) { nextBusyScan_ = now + 2.0; scanBusy(ctx); }
    if (now >= nextSnap_) { takeSnapshot(ctx); }
    if (now >= nextAppCheck_) { nextAppCheck_ = now + 15.0; checkAppHabits(ctx, out); }
    if (now >= nextExtraScan_) { nextExtraScan_ = now + 5.0; scanExtras(ctx); }
    if (now >= nextSeqCheck_) { nextSeqCheck_ = now + 15.0; if (out.empty()) checkSequence(ctx, out); }

    // The clipboard's change counter is free to read; its contents are not touched here. A change we caused ourselves is skipped.
    const DWORD seq = GetClipboardSequenceNumber();
    if (seq != clipSeq_) {
        clipSeq_ = seq;
        if (seq != ignoreClipSeq_) {
            clipSrcApp_ = fgExe_; clipAt_ = now; clipPasteCounted_ = false;
            {   // remember what was copied (text only, memory only); anything else or anything sensitive wipes the history
                std::wstring txt;
                if (openClipboardRetry()) {
                    if (!clipboardIsSensitive() && IsClipboardFormatAvailable(CF_UNICODETEXT))
                        if (HANDLE hd = GetClipboardData(CF_UNICODETEXT))
                            if (auto* t = (const wchar_t*)GlobalLock(hd)) { txt = t; GlobalUnlock(hd); }
                    CloseClipboard();
                }
                if (txt.empty() || txt.size() > 2000 || clipSrcApp_.empty()) clipHist_.clear();
                else {
                    clipHist_.push_back({ txt, clipSrcApp_, now, seq });
                    if (clipHist_.size() > 8) clipHist_.erase(clipHist_.begin());
                }
            }
            if (!clipSrcApp_.empty()) {
                brain_.paste.observeCopy(clipSrcApp_, unixNow()); dirty_ = true;
                pushEvent("copy:" + clipSrcApp_, now);
                onCopy(ctx, out);
            }
        }
    }

    if (pasteAfterFocus_ && now >= pasteAt_) {          // we raised the chat window for an accepted reply: now insert
        pasteAfterFocus_ = false;
        HWND fg = GetForegroundWindow();
        if (fg && NotificationMonitor::windowBelongsTo(fg, pasteApp_)) {
            if (pasteIsClip_) sendCtrlV(); else insertText(pasteText_, ctx);
        }
        if (pasteSend_ && autoSend_ && fg && NotificationMonitor::windowBelongsTo(fg, pasteApp_)) { enterPending_ = true; enterAt_ = now + 0.15; enterApp_ = pasteApp_; }
        pasteIsClip_ = false;
    }
    if (enterPending_ && now >= enterAt_) {             // auto-send: the pasted reply goes out; learn it as sent right here
        enterPending_ = false;
        HWND fg = GetForegroundWindow();
        if (fg && NotificationMonitor::windowBelongsTo(fg, enterApp_)) {
            if (accepted_.until > now_seconds() && !lastIn_.answered) {
                brain_.replies.learn(accepted_.contact, accepted_.incoming, accepted_.reply, unixNow(), 1.0f);
                lastIn_.answered = true; dirty_ = true;
            }
            accepted_ = Accepted{};
            typed_.clear(); typedDirty_ = false;
            sendEnter();
        }
    }
    if (restorePending_ && now >= restoreAt_) {         // give the user's clipboard back
        restorePending_ = false;
        if (GetClipboardSequenceNumber() == restoreSeq_) {
            if (!prevClip_.empty() && setClipboardText(prevClip_)) ignoreClipSeq_ = GetClipboardSequenceNumber();
        }
        prevClip_.clear();
    }

    DownloadEvent de;
    while (downloads_.pop(de)) onDownload(de, ctx, out);

    expire(now);
    if (dirty_ && now - lastSaveSteady_ > SUGGEST_SAVE_SECONDS) { lastSaveSteady_ = now; save(); }
}

void SuggestEngine::pollForeground(const SuggestContext& ctx, std::vector<SuggestDecision>& out) {
    HWND fg = GetForegroundWindow();
    if (!fg) { chatActive_ = false; return; }
    const bool hwndChanged = fg != fgHwnd_;
    std::string prevExe = fgExe_;
    if (hwndChanged) { fgHwnd_ = fg; fgExe_ = exeOf(fg); fullscreen_ = isFullscreenWindow(fg); }
    else if (((long long)(ctx.now * 4)) % 8 == 0) fullscreen_ = isFullscreenWindow(fg);   // a game can go fullscreen without changing window
    fgTitle_ = windowTitle(fg);
    if (toUtf8(fgTitle_) != lastLoggedTitle_) {                       // every window title, masked: the raw material for later patterns
        lastLoggedTitle_ = toUtf8(fgTitle_);
        std::string ex = fgExe_, tl = toUtf8(lowerW(fgTitle_));
        std::transform(ex.begin(), ex.end(), ex.begin(), [](unsigned char c) { return (char)std::tolower(c); });
        if (!brain::Redactor::isSecretApp(ex) && !brain::Redactor::isPrivateTitle(tl)) { log_.add(unixNow(), "title", "title", lastLoggedTitle_, fgExe_); logDirty_ = true; }
    }
    if (hwndChanged && !prevExe.empty() && prevExe != fgExe_ && !fgExe_.empty()) {
        prevFgExe_ = prevExe;
        recentFg_.erase(std::remove(recentFg_.begin(), recentFg_.end(), prevExe), recentFg_.end());
        recentFg_.insert(recentFg_.begin(), prevExe);
        if (recentFg_.size() > 3) recentFg_.pop_back();
        track("fg:" + fgExe_, false, ctx.now);
        nextAppCheck_ = std::min(nextAppCheck_, ctx.now + 3.0);
    }
    if (isBrowserExe(fgExe_)) {
        fgTab_ = tabEntity(fgTitle_);
        if (!fgTab_.empty()) {
            if (tabSeen_.find(fgTab_) == tabSeen_.end() || ctx.now - tabSeen_[fgTab_] > 60.0) track("tab:" + fgTab_, false, ctx.now);
            tabSeen_[fgTab_] = ctx.now; lastTab_[fgExe_] = fgTab_;
        }
    } else fgTab_.clear();

    // Is the window in front the one where the last message is being answered?
    chatActive_ = false;
    titleHasContact_ = false;
    if (learning_ && !lastIn_.answered && ctx.now - lastIn_.steady < 900.0 && NotificationMonitor::windowBelongsTo(fg, lastIn_.appName)) {
        const std::wstring t = lowerW(fgTitle_), who = lowerW(fromUtf8(lastIn_.contact));
        titleHasContact_ = !who.empty() && t.find(who) != std::wstring::npos;
        if (!lastIn_.browser) chatActive_ = true;
        else {   // a browser hosts everything: only count it when the tab is clearly a chat
            bool chatSite = titleHasContact_;
            for (const wchar_t* s : { L"whatsapp", L"discord", L"messenger", L"telegram", L"slack", L"instagram", L"signal", L"teams" })
                if (t.find(s) != std::wstring::npos) { chatSite = true; break; }
            chatActive_ = chatSite;
        }
    }
    if (!chatActive_) { typed_.clear(); typedDirty_ = false; }

    if (hwndChanged && !prevExe.empty() && prevExe != fgExe_ && !fgExe_.empty()) onAppSwitch(fgExe_, ctx, out);
    trackApp(fg, ctx);
}

static bool isNoiseApp(const std::string& exe) {
    static const char* skip[] = { "explorer.exe", "searchhost.exe", "searchapp.exe", "startmenuexperiencehost.exe", "shellexperiencehost.exe",
                                  "lockapp.exe", "applicationframehost.exe", "textinputhost.exe", "taskmgr.exe", "logonui.exe", "dwm.exe" };
    for (const char* s : skip) if (exe == s) return true;
    wchar_t self[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    std::wstring w = self;
    const size_t sl = w.find_last_of(L"\\/");
    return exe == toUtf8(lowerW(sl == std::wstring::npos ? w : w.substr(sl + 1)));
}

// Learn which apps you use and when: an app counts once you have stayed in it for ~20 s (flicking through windows does not).
void SuggestEngine::trackApp(HWND fg, const SuggestContext& ctx) {
    if (fgExe_.empty()) return;
    appSeen_[fgExe_] = ctx.now;
    if (fgExe_ != dwellExe_) { dwellExe_ = fgExe_; dwellStart_ = ctx.now; dwellRecorded_ = false; dwellPath_ = exePathOf(fg); return; }
    if (dwellRecorded_ || ctx.now - dwellStart_ < 20.0) return;
    dwellRecorded_ = true;
    if (dwellPath_.empty() || isNoiseApp(dwellExe_)) return;
    int hour, wday;
    const double ux = unixNow();
    localHourWday(ux, hour, wday);
    brain_.habits.record("app", dwellExe_, toUtf8(dwellPath_), ux, hour, wday);   // label = the path, so it can be launched later
    lastAppKey_ = dwellExe_;
    dirty_ = true;
}

// The evaluator: builds the context, asks the model about every app you could open, and offers at most one, only when it is
// clearly more likely than usual (lift), well within what you have accepted before, and not while it would disturb you.
void SuggestEngine::checkAppHabits(const SuggestContext& ctx, std::vector<SuggestDecision>& out) {
    if (!enabled_ || fullscreen_ || !runPrimed_) return;
    const auto cx = brain_.ctx.build(ctxInput(ctx.now));
    std::string bestKey;
    brain::ContextModel::Verdict bestV;
    for (const auto& key : brain_.ctx.actionsWithPrefix("open:")) {
        const std::string exe = key.substr(5);
        if (exe == fgExe_ || std::find(running_.begin(), running_.end(), exe) != running_.end()) continue;   // it is already open
        const std::wstring target = fromUtf8(brain_.ctx.target(key));
        if (target.empty()) continue;
        if (target.rfind(L"shell:", 0) != 0 && GetFileAttributesW(target.c_str()) == INVALID_FILE_ATTRIBUTES) continue;
        auto off = appOffered_.find(exe);
        if (off != appOffered_.end() && ctx.now - off->second < (eager_ ? 30.0 : 600.0)) continue;
        const auto v = brain_.ctx.assess(key, cx);
        if (!v.eligible || v.wanted < (eager_ ? 0.02 : 0.3)) continue;
        if (v.wanted > bestV.wanted) { bestV = v; bestKey = key; }
    }
    if (bestKey.empty()) return;
    const std::string exe = bestKey.substr(5);
    appOffered_[exe] = ctx.now;

    // why: the strongest visible reason
    std::wstring why = L"You usually open it around now";
    for (auto e = events_.rbegin(); e != events_.rend(); ++e) {
        if (ctx.now - e->second > 300.0) break;
        if (e->first.rfind("done:", 0) == 0 && e->first.rfind("done:tab:", 0) != 0 && e->first != "done:build") { why = L"You usually open it after " + prettyApp(e->first.substr(5)) + L" finishes"; break; }
        if (e->first == "done:build") { why = L"You usually open it after a build finishes"; break; }
    }
    if (why == L"You usually open it around now" && !running_.empty()) {
        std::string top;
        double bn = -1.0;
        for (const auto& r : running_) { const double n = brain_.ctx.nOf(r); if (n > bn) { bn = n; top = r; } }
        if (!top.empty() && top != exe) why = L"You usually have it open with " + prettyApp(top);
    }
    auto it = std::make_shared<sg::Item>();
    it->id = nextId_++;
    it->kind = sg::Kind::App;
    it->dedupe = "app:" + exe;
    it->learnKey = exe;
    it->title = L"Open " + prettyApp(exe) + L"?";
    it->subtitle = why;
    sg::Chip c; c.label = L"Open"; c.act = sg::Act::OpenFile; c.arg = fromUtf8(brain_.ctx.target(bestKey)); c.why = why;
    it->chips.push_back(c);
    it->confidence = (float)bestV.wanted;
    it->created = ctx.now; it->expires = ctx.now + 45.0;
    SuggestDecision d = decide(it, 0.3f, ctx, true);
    if (d.item) out.push_back(d);
}

// ---------------------------------------------------------------- the unified context: what is open, what just happened
void SuggestEngine::track(const std::string& key, bool isAction, double now, const std::string& detail) {
    std::string exe = fgExe_, title = toUtf8(lowerW(fgTitle_));
    std::transform(exe.begin(), exe.end(), exe.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    if (brain::Redactor::isSecretApp(exe) || brain::Redactor::isPrivateTitle(title)) return;   // password managers / private windows: never recorded
    log_.add(unixNow(), "evt", key, detail, fgExe_);
    logDirty_ = true;
    brain_.seq.observe(now, key, isAction);
    dirty_ = true;
}

// Cheap extra sensors. They only log and feed the miner, so "when I plug in / come back / dock, I open X" is learnable.
void SuggestEngine::scanExtras(const SuggestContext& ctx) {
    LASTINPUTINFO li{ sizeof(li) };
    if (GetLastInputInfo(&li)) {
        const double idle = (GetTickCount() - li.dwTime) / 1000.0;
        if (!idleNow_ && idle > 180.0) { idleNow_ = true; track("idle:start", false, ctx.now); }
        else if (idleNow_ && idle < 10.0) { idleNow_ = false; track("idle:back", false, ctx.now); }
    }
    SYSTEM_POWER_STATUS sp{};
    if (GetSystemPowerStatus(&sp) && sp.ACLineStatus != 255) {
        const int ac = sp.ACLineStatus == 1 ? 1 : 0;
        if (acState_ >= 0 && ac != acState_) track(ac ? "power:ac" : "power:battery", false, ctx.now);
        acState_ = ac;
    }
    const int mon = GetSystemMetrics(SM_CMONITORS);
    if (displays_ >= 0 && mon != displays_) track("display:" + std::to_string(mon), false, ctx.now);
    displays_ = mon;
}

static std::wstring describeSeqKey(const std::string& k) {
    auto after = [&](size_t n) { return k.substr(n); };
    if (k.rfind("copy:", 0) == 0)   return L"you copy something in " + prettyApp(after(5));
    if (k.rfind("fg:", 0) == 0)     return L"you are in " + prettyApp(after(3));
    if (k.rfind("opened:", 0) == 0) return L"you open " + prettyApp(after(7));
    if (k.rfind("closed:", 0) == 0) return L"you close " + prettyApp(after(7));
    if (k.rfind("notif:", 0) == 0)  return L"a message arrives in " + prettyApp(after(6));
    if (k.rfind("done:tab:", 0) == 0) return L"a page finishes loading";
    if (k == "done:build") return L"a build finishes";
    if (k.rfind("done:", 0) == 0)   return prettyApp(after(5)) + L" finishes";
    if (k == "idle:back")      return L"you come back to the PC";
    if (k == "idle:start")     return L"you step away";
    if (k == "power:ac")       return L"you plug in";
    if (k == "power:battery")  return L"you unplug";
    if (k.rfind("display:", 0) == 0) return L"your displays change";
    if (k == "media")          return L"music starts";
    return fromUtf8(k);
}

// The universal path: whatever the miner says usually follows what is happening now, if it is something we can do
// (today: open an app), becomes a card. Context-model suggestions (checkAppHabits) are the specific path; this one needs no per-app code.
void SuggestEngine::checkSequence(const SuggestContext& ctx, std::vector<SuggestDecision>& out) {
    if (!enabled_ || fullscreen_ || !runPrimed_) return;
    const auto preds = eager_ ? brain_.seq.predict(ctx.now, 5, 1.0, 1.0) : brain_.seq.predict(ctx.now, 5);
    for (const auto& pr : preds) {
        if (pr.key.rfind("opened:", 0) != 0) continue;
        const std::string exe = pr.key.substr(7);
        if (exe == fgExe_ || std::find(running_.begin(), running_.end(), exe) != running_.end()) continue;
        const std::wstring target = fromUtf8(brain_.ctx.target("open:" + exe));
        if (target.empty()) continue;
        if (target.rfind(L"shell:", 0) != 0 && GetFileAttributesW(target.c_str()) == INVALID_FILE_ATTRIBUTES) continue;
        auto off = appOffered_.find(exe);
        if (off != appOffered_.end() && ctx.now - off->second < (eager_ ? 30.0 : 600.0)) continue;
        if (!eager_ && pr.p < 0.35) continue;                                  // not sure enough to bother you
        appOffered_[exe] = ctx.now;
        const std::wstring why = L"You usually open it after " + describeSeqKey(pr.because);
        auto it = std::make_shared<sg::Item>();
        it->id = nextId_++;
        it->kind = sg::Kind::App;
        it->dedupe = "app:" + exe;
        it->learnKey = exe;
        it->title = L"Open " + prettyApp(exe) + L"?";
        it->subtitle = why;
        sg::Chip c; c.label = L"Open"; c.act = sg::Act::OpenFile; c.arg = target; c.why = why;
        it->chips.push_back(c);
        it->confidence = (float)std::min(0.95, pr.p);
        it->created = ctx.now; it->expires = ctx.now + 45.0;
        SuggestDecision d = decide(it, 0.3f, ctx, true);
        if (d.item) out.push_back(d);
        return;                                                                 // one card at a time
    }
}

void SuggestEngine::pushEvent(const std::string& key, double now) {
    events_.emplace_back(key, now);
    if (events_.size() > 40) events_.erase(events_.begin());
    track(key, key.rfind("opened:", 0) == 0, now);
    nextAppCheck_ = std::min(nextAppCheck_, now + 0.5);       // something happened: look right away
    nextSnap_ = std::min(nextSnap_, now + 0.2);
}

brain::ContextModel::Input SuggestEngine::ctxInput(double now) const {
    brain::ContextModel::Input in;
    in.running = running_; in.fg = fgExe_; in.prevFg = prevFgExe_; in.tab = fgTab_;
    for (const auto& t : tabSeen_) if (now - t.second < 900.0 && t.first != fgTab_) in.recentTabs.push_back(t.first);
    for (const auto& e : events_) if (now - e.second < 400.0) in.events.emplace_back(e.first, now - e.second);
    localHourWday(unixNow(), in.hour, in.wday);
    return in;
}

void SuggestEngine::takeSnapshot(const SuggestContext& ctx) {
    nextSnap_ = ctx.now + 30.0;
    if (!runPrimed_ || ctx.now - lastSnapAt_ < 4.0) return;
    lastSnapAt_ = ctx.now;
    brain_.ctx.snapshot(ctx.now, brain_.ctx.build(ctxInput(ctx.now)));
    brain_.ctx.resolve(ctx.now);
    dirty_ = true;
}

// Every 5 s: which apps have a real window open. A new one is "you opened X" (the thing the model learns to predict).
void SuggestEngine::scanRunning(const SuggestContext& ctx) {
    if (!enabled_) return;
    RunCtx rc;
    wchar_t self[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    { std::wstring w = self; const size_t sl = w.find_last_of(L"\\/"); rc.self = toUtf8(lowerW(sl == std::wstring::npos ? w : w.substr(sl + 1))); }
    EnumWindows(enumRunningCb, reinterpret_cast<LPARAM>(&rc));
    std::vector<std::string> now;
    for (const auto& p : rc.out) {
        now.push_back(p.first);
        auto t = runTarget_.find(p.first);
        if (t == runTarget_.end()) t = runTarget_.emplace(p.first, launchTargetOf(p.second)).first;
        if (!t->second.empty()) brain_.ctx.setTarget("open:" + p.first, toUtf8(t->second));
    }
    std::sort(now.begin(), now.end());
    if (runPrimed_) {
        for (const auto& e : now)
            if (!std::binary_search(running_.begin(), running_.end(), e)) {
                brain_.ctx.occurred("open:" + e, ctx.now);
                pushEvent("opened:" + e, ctx.now);
                dirty_ = true;
            }
        for (const auto& e : running_)
            if (!std::binary_search(now.begin(), now.end(), e)) pushEvent("closed:" + e, ctx.now);
    }
    running_ = now;
    runPrimed_ = true;
}

// Every 2 s: CPU use of the app you are in (and the last few): busy for a while then quiet = "it finished" (a build, an AI
// answer streaming in, an export, an install...). A generic signal, learned like any other.
void SuggestEngine::scanBusy(const SuggestContext& ctx) {
    if (!enabled_ || fgExe_.empty()) return;
    std::vector<std::string> watch{ fgExe_ };
    for (const auto& e : recentFg_) if (std::find(watch.begin(), watch.end(), e) == watch.end()) watch.push_back(e);
    std::map<std::string, unsigned long long> total;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    PROCESSENTRY32W pe = {};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            const std::string nm = toUtf8(lowerW(pe.szExeFile));
            if (std::find(watch.begin(), watch.end(), nm) == watch.end()) continue;
            HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID);
            if (!h) continue;
            FILETIME cr, ex, kr, us;
            if (GetProcessTimes(h, &cr, &ex, &kr, &us)) {
                ULARGE_INTEGER a, b;
                a.LowPart = kr.dwLowDateTime; a.HighPart = kr.dwHighDateTime;
                b.LowPart = us.dwLowDateTime; b.HighPart = us.dwHighDateTime;
                total[nm] += a.QuadPart + b.QuadPart;
            }
            CloseHandle(h);
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    for (const auto& kv : total) {
        CpuTrack& T = cpu_[kv.first];
        if (!T.primed) { T.primed = true; T.last = kv.second; T.lastT = ctx.now; continue; }
        const double dt = ctx.now - T.lastT;
        if (dt < 1.0) continue;
        const double rate = kv.second >= T.last ? (double)(kv.second - T.last) / 1e7 / dt : 0.0;   // cores busy
        T.last = kv.second; T.lastT = ctx.now;
        if (rate > 0.15) { T.busy += dt; T.idle = 0.0; continue; }
        T.idle += dt;
        if (T.idle >= 5.0 && T.busy >= 6.0) {
            pushEvent("done:" + kv.first, ctx.now);
            auto tb = lastTab_.find(kv.first);
            if (tb != lastTab_.end() && !tb->second.empty()) pushEvent("done:tab:" + tb->second, ctx.now);
            T.busy = 0.0; T.idle = 0.0;
        } else if (T.idle >= 25.0) T.busy = 0.0;
    }
}

// A build tool ran for a while and has now gone: "a build finished". The next app you settle in is learned as what follows a build,
// and once that is a habit the notch offers it right when the build ends.
void SuggestEngine::scanBuild(const SuggestContext& ctx, std::vector<SuggestDecision>& out) {
    if (!enabled_) return;
    static const wchar_t* names[] = { L"msbuild.exe", L"cl.exe", L"link.exe", L"ninja.exe", L"make.exe", L"mingw32-make.exe",
                                      L"rustc.exe", L"javac.exe", L"cmake.exe" };
    bool any = false;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W pe = {};
        pe.dwSize = sizeof(pe);
        if (Process32FirstW(snap, &pe)) {
            do {
                for (const wchar_t* n : names) if (_wcsicmp(pe.szExeFile, n) == 0) { any = true; break; }
            } while (!any && Process32NextW(snap, &pe));
        }
        CloseHandle(snap);
    }
    if (any) { if (!buildActive_) { buildActive_ = true; buildStart_ = ctx.now; } buildGone_ = 0.0; return; }
    if (!buildActive_) return;
    if (buildGone_ == 0.0) { buildGone_ = ctx.now; return; }
    if (ctx.now - buildGone_ < 3.0) return;
    buildActive_ = false; buildGone_ = 0.0;
    if (ctx.now - buildStart_ < 11.0) return;                                   // ran under ~8 s (+3 s grace): a blip, not a build
    buildDoneAt_ = ctx.now;
    pushEvent("done:build", ctx.now);
    dirty_ = true;
    (void)out;
}

// After this song, the one you usually play next (HabitModel transition chain). Opens a Spotify search for it: a player-neutral
// "play this exact song" does not exist, so this only works when Spotify is in use.
void SuggestEngine::offerNextSong(const SuggestContext& ctx, std::vector<SuggestDecision>& out) {
    if (appSeen_.find("spotify.exe") == appSeen_.end() || curTrack_.empty()) return;
    int hour, wday;
    const double ux = unixNow();
    localHourWday(ux, hour, wday);
    for (const auto& r : brain_.habits.rank("song", ux, hour, wday, curTrack_, 3)) {
        const brain::HabitItem& h = *r.item;
        if (h.key == curTrack_ || h.label.empty() || r.trans < 0.4 || r.score < 0.4) continue;
        std::string enc;
        for (unsigned char ch : h.label) {
            if (std::isalnum(ch) || ch == '-' || ch == '_' || ch == '.' || ch == '~') enc += (char)ch;
            else { char b[4]; std::snprintf(b, sizeof(b), "%%%02X", ch); enc += b; }
        }
        auto it = std::make_shared<sg::Item>();
        it->id = nextId_++;
        it->kind = sg::Kind::Play;
        it->dedupe = "next:" + h.key;
        it->learnKey = h.key;
        it->title = L"Play next?";
        it->subtitle = cutW(fromUtf8(h.label), 60);
        sg::Chip c; c.label = L"Find"; c.act = sg::Act::OpenFile; c.arg = L"spotify:search:" + fromUtf8(enc);
        c.why = L"After this song you usually play that one";
        it->chips.push_back(c);
        it->confidence = (float)std::min(0.85, r.score) * 0.9f;
        it->created = ctx.now; it->expires = ctx.now + SUGGEST_TTL_PLAY;
        SuggestDecision d = decide(it, 0.2f, ctx);
        if (d.item) out.push_back(d);
        break;
    }
}

// The feedback loop: accepting strengthens what produced the suggestion, dismissing / ignoring weakens it.
void SuggestEngine::learnFrom(const std::shared_ptr<sg::Item>& item, bool accepted, double strength) {
    if (!item) return;
    const double now = unixNow();
    auto sc = shownCtx_.find(item->id);                          // teach the "good moment" model what happened
    if (sc != shownCtx_.end()) {
        brain_.ctx.outcome(sg::kindName(item->kind), sc->second, accepted, accepted || strength < 0.7 ? 1.0 : 0.35);
        if (!accepted && strength >= 0.7) ignoredAt_.push_back(now_seconds());
        shownCtx_.erase(sc);
    }
    if (item->learnKey.empty()) { dirty_ = true; return; }
    const double nd = accepted ? 0.15 : strength < 0.7 ? -0.5 : -0.12;   // how much this action's own score moves
    switch (item->kind) {
        case sg::Kind::App:   brain_.ctx.nudge("open:" + item->learnKey, nd); break;
        case sg::Kind::Play:  brain_.habits.feedback("song", item->learnKey, accepted, now, strength); break;
        case sg::Kind::Paste: {
            const size_t s = item->learnKey.find('\x1F');
            if (s != std::string::npos) {
                brain_.paste.feedback(item->learnKey.substr(0, s), item->learnKey.substr(s + 1), accepted, now, strength);
                brain_.ctx.nudge("paste:" + item->learnKey.substr(s + 1), nd);
            }
            break;
        }
        default: break;
    }
    dirty_ = true;
}

// Copied in app X a moment ago and you just switched to app Y: if that is what you usually do, offer the paste.
void SuggestEngine::onAppSwitch(const std::string& cur, const SuggestContext& ctx, std::vector<SuggestDecision>& out) {
    if (clipSrcApp_.empty() || ctx.now - clipAt_ > 90.0 || cur == clipSrcApp_) return;
    offerPaste(cur, 0.45, ctx, out);                   // you got there on your own: a weaker habit is enough
}

// Just copied: if the habit says where it goes, offer the paste NOW, one step ahead (still in the source window).
void SuggestEngine::onCopy(const SuggestContext& ctx, std::vector<SuggestDecision>& out) {
    const auto cx = brain_.ctx.build(ctxInput(ctx.now));         // where will this copy most likely go? (the unified model first)
    std::string bd;
    double bw = 0.0;
    for (const auto& key : brain_.ctx.actionsWithPrefix("paste:")) {
        const std::string dst = key.substr(6);
        if (dst == clipSrcApp_) continue;
        const auto v = brain_.ctx.assess(key, cx);
        if (v.eligible && v.wanted > bw) { bw = v.wanted; bd = dst; }
    }
    if (!bd.empty() && bw >= (eager_ ? 0.02 : 0.25)) { offerPaste(bd, 0.0, ctx, out); return; }
    brain::PasteModel::Pred p;
    if (!brain_.paste.predict(clipSrcApp_, unixNow(), p) || p.dst == clipSrcApp_) return;
    offerPaste(p.dst, 0.55, ctx, out);
}

void SuggestEngine::offerPaste(const std::string& cur, double minP, const SuggestContext& ctx, std::vector<SuggestDecision>& out) {
    if (clipHist_.empty()) return;
    // Which of the last few copies is the one you are about to paste here? P(paste here | where it was copied) x recency.
    const double ux = unixNow();
    const ClipEntry* best = nullptr;
    double bestS = 0.0, bestP = 0.0, bestN = 0.0;
    for (size_t i = clipHist_.size(); i-- > 0;) {
        const ClipEntry& e = clipHist_[i];
        if (ctx.now - e.at > 600.0) break;
        if (e.src == cur) continue;
        double p, n;
        if (!brain_.paste.pairProb(e.src, cur, ux, p, n)) continue;
        const double sc = p * std::exp(-(ctx.now - e.at) / 300.0);
        if (sc > bestS) { bestS = sc; best = &e; bestP = p; bestN = n; }
    }
    if (!best) return;
    double wanted = -1.0;
    {   // the unified model, once it has seen enough pastes into this app
        const auto v = brain_.ctx.assess("paste:" + cur, brain_.ctx.build(ctxInput(ctx.now)));
        if (v.eligible) wanted = v.wanted;
    }
    if (wanted >= 0.0) { if (wanted < (eager_ ? 0.02 : 0.25)) return; }
    else if (bestP < (eager_ ? 0.05 : minP) || bestN < (eager_ ? 1.0 : 2.5)) return;
    const bool newest = best == &clipHist_.back();
    const std::string key = std::to_string(best->seq) + ":" + cur;
    if (key == lastPasteKey_) return;
    lastPasteKey_ = key;

    std::wstring preview = best->text;
    for (auto& c : preview) if (c == L'\r' || c == L'\n' || c == L'\t') c = L' ';

    auto it = std::make_shared<sg::Item>();
    it->id = nextId_++;
    it->kind = sg::Kind::Paste;
    it->dedupe = "paste:" + key;
    it->learnKey = best->src + "\x1F" + cur;
    it->title = cutW(preview, 60);
    it->subtitle = newest ? L"Paste into " + prettyApp(cur) + L" \u00B7 copied in " + prettyApp(best->src)
                          : L"Earlier copy from " + prettyApp(best->src) + L" \u00B7 paste into " + prettyApp(cur);
    it->appName = fromUtf8(cur);                       // accepting brings this app forward first
    if (it->appName.size() > 4 && lowerW(it->appName.substr(it->appName.size() - 4)) == L".exe") it->appName.resize(it->appName.size() - 4);
    sg::Chip c; c.label = L"Paste";
    if (newest) c.act = sg::Act::PasteClipboard; else { c.act = sg::Act::PasteText; c.arg = best->text; }
    c.why = L"You usually paste what you copy in " + prettyApp(best->src) + L" into " + prettyApp(cur);
    it->chips.push_back(c);
    it->confidence = wanted >= 0.0 ? (float)wanted : (float)std::min(0.95, bestP) * 0.9f;
    it->created = ctx.now; it->expires = ctx.now + SUGGEST_TTL_PASTE;
    SuggestDecision d = decide(it, 0.4f, ctx, wanted >= 0.0);
    if (d.item) out.push_back(d);
}

void SuggestEngine::onDownload(const DownloadEvent& dl, const SuggestContext& ctx, std::vector<SuggestDecision>& out) {
    const size_t s = dl.path.find_last_of(L"\\/");
    const std::wstring name = s == std::wstring::npos ? dl.path : dl.path.substr(s + 1);
    auto it = std::make_shared<sg::Item>();
    it->id = nextId_++;
    it->kind = sg::Kind::Download;
    it->dedupe = "dl:" + toUtf8(dl.path);
    it->title = name;
    it->subtitle = L"Download finished · " + sizeLabel(dl.size);
    sg::Chip open; open.label = L"Open"; open.act = sg::Act::OpenFile; open.arg = dl.path; open.why = L"Opens the file";
    sg::Chip show; show.label = L"Show"; show.act = sg::Act::ShowFile; show.arg = dl.path; show.why = L"Shows it in Downloads";
    it->chips = { open, show };
    it->confidence = 0.62f;
    it->created = ctx.now; it->expires = ctx.now + SUGGEST_TTL_DOWNLOAD;
    SuggestDecision d = decide(it, 0.3f, ctx);
    if (d.item) out.push_back(d);
}

// ====================================================================== engine: media habits
void SuggestEngine::recordPlay() {
    if (curTrack_.empty()) return;
    int hour, wday;
    const double ux = unixNow();
    localHourWday(ux, hour, wday);
    brain_.habits.record("song", curTrack_, toUtf8(curLabel_), ux, hour, wday);
    recordedThisPlay_ = true;
    dirty_ = true;
}

void SuggestEngine::onMedia(const std::wstring& title, const std::wstring& artist, bool playing, double position, double duration,
                            const SuggestContext& ctx, std::vector<SuggestDecision>& out) {
    if (!enabled_) return;
    const double now = ctx.now;
    const double dt = lastMediaT_ > 0.0 ? std::clamp(now - lastMediaT_, 0.0, 1.0) : 0.0;
    lastMediaT_ = now;

    const std::string key = title.empty() ? std::string() : toUtf8(artist) + "\x1F" + toUtf8(title);
    if (key != curTrack_) {
        if (!key.empty()) pushEvent("media", ctx.now);
        if (!curTrack_.empty() && !recordedThisPlay_ && playedSec_ >= 30.0) recordPlay();   // it counted if you really listened
        curTrack_ = key;
        curLabel_ = artist.empty() ? title : artist + L" – " + title;
        playedSec_ = 0.0; recordedThisPlay_ = false; endedOffered_ = false; notPlayingSince_ = 0.0; lastPos_ = position;
    }
    if (key.empty()) return;

    if (playing) {
        playedSec_ += dt;
        notPlayingSince_ = 0.0;
        if (position + 20.0 < lastPos_ && playedSec_ >= 30.0) {      // it started over (repeat): that was one more play
            if (!recordedThisPlay_) recordPlay();
            playedSec_ = 0.0; recordedThisPlay_ = false; endedOffered_ = false;
        }
        lastPos_ = position;
    } else {
        if (notPlayingSince_ == 0.0) notPlayingSince_ = now;
        // listened to it right through and the player stopped: the moment to ask "again?"
        if (!endedOffered_ && now - notPlayingSince_ >= 4.0 && duration > 30.0 && lastPos_ >= duration - 8.0 && playedSec_ >= duration * 0.5) {
            endedOffered_ = true;
            if (!recordedThisPlay_) recordPlay();
            offerPlayAgain(ctx, out);
            offerNextSong(ctx, out);
        }
    }
}

void SuggestEngine::offerPlayAgain(const SuggestContext& ctx, std::vector<SuggestDecision>& out) {
    const int n7 = brain_.habits.recentCount("song", curTrack_, unixNow(), 7.0);
    if (n7 < 3) return;
    auto it = std::make_shared<sg::Item>();
    it->id = nextId_++;
    it->kind = sg::Kind::Play;
    it->dedupe = "play:" + curTrack_;
    it->learnKey = curTrack_;
    it->title = L"Play it again?";
    it->subtitle = cutW(curLabel_, 60);
    sg::Chip c; c.label = L"Play"; c.act = sg::Act::PlayAgain;
    c.why = L"You've played this " + std::to_wstring(n7) + L" times this week";
    it->chips.push_back(c);
    it->confidence = (float)std::clamp(0.30 + 0.11 * n7, 0.0, 0.92);
    it->created = ctx.now; it->expires = ctx.now + SUGGEST_TTL_PLAY;
    SuggestDecision d = decide(it, 0.2f, ctx);
    if (d.item) out.push_back(d);
}

// ====================================================================== engine: typing capture (hot path)
void SuggestEngine::onKeyDown(DWORD vk, DWORD scan, bool shift, bool ctrl, bool alt) {
    lastKeySteady_ = now_seconds();
    if (!enabled_) return;

    // Ctrl+V anywhere: that is a real paste of whatever was copied, so learn where it goes.
    if (ctrl && !alt && vk == 'V') {
        if (!clipSrcApp_.empty() && !fgExe_.empty() && lastKeySteady_ - clipAt_ < 600.0) {
            brain_.paste.observePaste(clipSrcApp_, fgExe_, unixNow(), !clipPasteCounted_);
            brain_.ctx.occurred("paste:" + fgExe_, now_seconds(), 120.0);
            track("paste:" + fgExe_, true, now_seconds());
            clipPasteCounted_ = true;
            dirty_ = true;
        }
        typedDirty_ = true;
        return;
    }
    if (!learning_ || !chatActive_) return;

    if (ctrl || alt) {
        if (alt && !ctrl) return;                                    // Alt+Tab and friends
        if (vk == VK_BACK) {                                         // delete previous word
            while (!typed_.empty() && typed_.back() == U' ') typed_.pop_back();
            while (!typed_.empty() && typed_.back() != U' ') typed_.pop_back();
        } else if (vk == 'X' || vk == 'A' || vk == 'Z' || vk == 'Y') {
            typedDirty_ = true;
        }
        return;
    }
    switch (vk) {
        case VK_RETURN:
            if (!shift) commitTyped();                               // Shift+Enter is a new line inside the same message
            return;
        case VK_BACK:
            if (!typed_.empty()) typed_.pop_back();
            return;
        case VK_ESCAPE:
            typed_.clear(); typedDirty_ = false;
            return;
        case VK_LEFT: case VK_RIGHT: case VK_UP: case VK_DOWN: case VK_HOME: case VK_END:
        case VK_DELETE: case VK_PRIOR: case VK_NEXT: case VK_TAB:
            typedDirty_ = true;                                      // the caret moved: the buffer no longer matches the box
            return;
        case VK_SHIFT: case VK_LSHIFT: case VK_RSHIFT: case VK_CONTROL: case VK_LCONTROL: case VK_RCONTROL:
        case VK_MENU: case VK_LMENU: case VK_RMENU: case VK_LWIN: case VK_RWIN: case VK_CAPITAL:
            return;
        default: break;
    }
    if (typed_.size() >= 160) { typedDirty_ = true; return; }

    BYTE ks[256] = {};
    ks[VK_SHIFT] = shift ? 0x80 : 0;
    ks[VK_CAPITAL] = (BYTE)(GetKeyState(VK_CAPITAL) & 1);
    HWND fg = GetForegroundWindow();
    HKL hkl = GetKeyboardLayout(fg ? GetWindowThreadProcessId(fg, nullptr) : 0);
    wchar_t buf[8] = {};
    const int n = ToUnicodeEx(vk, scan, ks, buf, 8, 4, hkl);        // flag 4: don't disturb dead-key state
    for (int i = 0; i < n; ++i) {
        const wchar_t c = buf[i];
        if (c < 0x20 || c == 0x7F) continue;
        if (c >= 0xD800 && c <= 0xDBFF && i + 1 < n && buf[i + 1] >= 0xDC00 && buf[i + 1] <= 0xDFFF) {
            typed_.push_back((char32_t)(0x10000 + ((c - 0xD800) << 10) + (buf[i + 1] - 0xDC00)));
            ++i;
        } else typed_.push_back((char32_t)c);
    }
}

// Enter was pressed in the chat that is waiting for an answer: what was typed is how you answered.
void SuggestEngine::commitTyped() {
    const std::string text = brain::encodeUtf8(typed_);
    const bool dirty = typedDirty_;
    typed_.clear(); typedDirty_ = false;
    if (lastIn_.answered || lastIn_.text.empty()) return;
    const double nowS = now_seconds();
    const double ux = unixNow();

    if (text.empty()) {                                              // Enter with nothing typed: an accepted suggestion was sent
        if (accepted_.until > nowS && accepted_.contact == lastIn_.contact) {
            brain_.replies.learn(accepted_.contact, accepted_.incoming, accepted_.reply, ux, 1.0f);
            accepted_ = Accepted{};
            lastIn_.answered = true;
            dirty_ = true;
        }
        return;
    }
    if (dirty) return;                                               // pasted / edited in the middle: can't trust the buffer
    if (brain_.replies.learn(lastIn_.contact, lastIn_.text, text, ux, titleHasContact_ ? 1.0f : 0.6f)) dirty_ = true;
    lastIn_.answered = true;
}

// ====================================================================== engine: actions
void SuggestEngine::insertText(const std::wstring& text, const SuggestContext& ctx) {
    const bool haveClip = openClipboardRetry();
    int kind = 0;
    if (haveClip) { kind = clipboardKind(); CloseClipboard(); }
    if (!haveClip || kind == 2) {                                    // image / files on the clipboard: never overwrite them, type instead
        typeText(text);
        return;
    }
    prevClip_ = kind == 1 ? readClipboardText() : std::wstring();
    if (!setClipboardText(text)) { typeText(text); return; }
    ignoreClipSeq_ = GetClipboardSequenceNumber();
    restoreSeq_ = ignoreClipSeq_;
    restorePending_ = !prevClip_.empty();
    restoreAt_ = ctx.now + 0.8;
    sendCtrlV();
}

SuggestResult SuggestEngine::accept(const std::shared_ptr<sg::Item>& item, size_t chip, const SuggestContext& ctx) {
    if (!item || chip >= item->chips.size()) return SuggestResult::Failed;
    const sg::Chip c = item->chips[chip];
    SuggestResult res = SuggestResult::Failed;

    switch (c.act) {
        case sg::Act::PasteText: {
            // the reply goes into the chat window it belongs to; if that window is not in front, bring it forward first
            HWND fg = GetForegroundWindow();
            const bool inApp = fg && NotificationMonitor::windowBelongsTo(fg, item->appName);
            if (inApp) {
                insertText(c.arg, ctx); res = SuggestResult::Pasted;
                if (autoSend_ && item->kind == sg::Kind::Reply && !item->forced) { enterPending_ = true; enterAt_ = ctx.now + 0.15; enterApp_ = item->appName; }
            }
            else if (NotificationMonitor::focusApp(item->appName)) {
                pasteAfterFocus_ = true; pasteIsClip_ = false; pasteSend_ = item->kind == sg::Kind::Reply && !item->forced; pasteAt_ = ctx.now + 0.30; pasteApp_ = item->appName; pasteText_ = c.arg;
                res = SuggestResult::Pasted;
            } else {                                                 // no window to put it in: leave it on the clipboard
                setClipboardText(c.arg);
                ignoreClipSeq_ = GetClipboardSequenceNumber();
                res = SuggestResult::Copied;
            }
            if (item->kind == sg::Kind::Reply && !item->forced) {
                accepted_.contact = item->contact; accepted_.incoming = toUtf8(item->incoming); accepted_.reply = toUtf8(c.arg);
                accepted_.until = now_seconds() + 120.0;
                brain_.replies.feedback(item->contact, toUtf8(c.arg), true, unixNow());
            }
            break;
        }
        case sg::Act::CopyText:
            if (setClipboardText(c.arg)) { ignoreClipSeq_ = GetClipboardSequenceNumber(); res = SuggestResult::Copied; }
            break;
        case sg::Act::OpenFile:
            res = (INT_PTR)ShellExecuteW(nullptr, L"open", c.arg.c_str(), nullptr, nullptr, SW_SHOWNORMAL) > 32 ? SuggestResult::Opened : SuggestResult::Failed;
            break;
        case sg::Act::ShowFile: {
            const std::wstring args = L"/select,\"" + c.arg + L"\"";
            res = (INT_PTR)ShellExecuteW(nullptr, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL) > 32 ? SuggestResult::Opened : SuggestResult::Failed;
            break;
        }
        case sg::Act::PasteClipboard:
            {   // the clipboard goes into the app it is meant for: bring that window forward first if it is not in front
                HWND fg = GetForegroundWindow();
                if (item->appName.empty() || (fg && NotificationMonitor::windowBelongsTo(fg, item->appName))) sendCtrlV();
                else if (NotificationMonitor::focusApp(item->appName)) {
                    pasteAfterFocus_ = true; pasteIsClip_ = true; pasteSend_ = false; pasteAt_ = ctx.now + 0.30; pasteApp_ = item->appName;
                } else sendCtrlV();
                res = SuggestResult::Pasted;
            }
            break;
        case sg::Act::PlayAgain:
            res = SuggestResult::NeedPlay;                            // the overlay owns the media session
            break;
    }
    if (res != SuggestResult::Failed && !item->resolved) {
        item->resolved = true;
        if (!item->forced) {                                   // a forced test card never teaches the brain
            brain_.gate.feedback(sg::kindName(item->kind), true);
            learnFrom(item, true, 1.0);
            dirty_ = true;
        }
        pending_.erase(std::remove(pending_.begin(), pending_.end(), item), pending_.end());
    }
    return res;
}
