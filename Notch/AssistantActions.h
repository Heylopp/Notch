#pragma once
#include "DemoCursor.h"   // ghost pointer shown while Claude types / presses keys
// AssistantActions.h -- the Windows half of the assistant: turns an assistant::Intent (see Assistant.h) into one narrow
// operation, and registers the whole thing as a capability::Provider so Capability.h's risk/confirmation rules apply.
//
// Nothing here runs a command built from user text. Every action is a fixed Win32 call, a URL on a short scheme allow-list,
// or a fixed program with integer-only arguments (shutdown.exe /s /t 30, PowerShell brightness). See CAPABILITIES.md.
//
// BUILD NOTE: Win32 + Core Audio only (no C++/WinRT). Not compiled in the authoring environment (no Windows toolchain there);
// the language layer it sits on is covered by test_assistant.cpp.

#include "Assistant.h"
#include "Capability.h"

#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <knownfolders.h>
#include <shlguid.h>
#include <tlhelp32.h>
#include <dwmapi.h>
#include <endpointvolume.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "uuid.lib")

namespace assistant {

using capability::Result;
using capability::Status;

// ---------------------------------------------------------------------------------------------------------------------
//  what the assistant needs from the rest of the program (set by Overlay)
// ---------------------------------------------------------------------------------------------------------------------
struct Host {
    // Reminders window (reminders/src/main.cpp). Returns false when it isn't running.
    std::function<bool(const std::wstring& title, const std::wstring& list, bool hasDue, int y, int m, int d, bool hasTime, int hh, int mm)> addReminder;
    std::function<void()> showReminders;
    std::function<bool(const std::wstring& name)> openBuiltin;   // "mission control"
    // now-playing (MediaMonitor)
    std::function<void()> mediaToggle, mediaNext, mediaPrev;
    std::function<bool()> mediaPlaying;
    std::function<std::wstring()> nowPlaying;
};
inline Host& host() { static Host h; return h; }

inline LocalTime nowLocal() {
    SYSTEMTIME st;
    GetLocalTime(&st);
    LocalTime t;
    t.y = st.wYear; t.m = st.wMonth; t.d = st.wDay; t.hh = st.wHour; t.mm = st.wMinute; t.ss = st.wSecond;
    return t;
}

// ---------------------------------------------------------------------------------------------------------------------
//  small Win32 helpers
// ---------------------------------------------------------------------------------------------------------------------
inline std::string toUtf8(const std::wstring& s) {
    if (s.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    std::string out((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), out.data(), n, nullptr, nullptr);
    return out;
}
inline std::wstring fromUtf8(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring out((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), out.data(), n);
    return out;
}
inline Result okR(const std::wstring& m) { return { Status::Completed, m }; }
inline Result failR(const std::wstring& m) { return { Status::Failed, m }; }

inline bool isExtendedKey(WORD vk) {
    return vk == VK_LEFT || vk == VK_RIGHT || vk == VK_UP || vk == VK_DOWN || vk == VK_RWIN || vk == VK_SNAPSHOT || vk == VK_DELETE || vk == VK_INSERT ||
           vk == VK_HOME || vk == VK_END || vk == VK_PRIOR || vk == VK_NEXT;
}
inline void sendKeys(std::initializer_list<WORD> vks) {
    std::vector<INPUT> in;
    for (WORD vk : vks) {
        INPUT i = {}; i.type = INPUT_KEYBOARD; i.ki.wVk = vk; i.ki.dwFlags = isExtendedKey(vk) ? KEYEVENTF_EXTENDEDKEY : 0;
        in.push_back(i);
    }
    for (auto it = vks.end(); it != vks.begin();) {
        --it;
        INPUT i = {}; i.type = INPUT_KEYBOARD; i.ki.wVk = *it; i.ki.dwFlags = KEYEVENTF_KEYUP | (isExtendedKey(*it) ? KEYEVENTF_EXTENDEDKEY : 0);
        in.push_back(i);
    }
    SendInput((UINT)in.size(), in.data(), sizeof(INPUT));
}

inline bool copyToClipboard(const std::wstring& text) {
    const SIZE_T bytes = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!mem) return false;
    auto* dst = static_cast<wchar_t*>(GlobalLock(mem));
    if (!dst) { GlobalFree(mem); return false; }
    std::copy(text.c_str(), text.c_str() + text.size() + 1, dst);
    GlobalUnlock(mem);
    if (!OpenClipboard(nullptr)) { GlobalFree(mem); return false; }
    EmptyClipboard();
    const bool ok = SetClipboardData(CF_UNICODETEXT, mem) != nullptr;
    if (!ok) GlobalFree(mem);
    CloseClipboard();
    return ok;
}
inline std::wstring readClipboard() {
    std::wstring out;
    if (!OpenClipboard(nullptr)) return out;
    if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
        if (auto* p = static_cast<const wchar_t*>(GlobalLock(h))) { out = p; GlobalUnlock(h); }
    }
    CloseClipboard();
    return out;
}

inline std::wstring knownFolder(const KNOWNFOLDERID& id) {
    PWSTR p = nullptr;
    std::wstring out;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p)) && p) out = p;
    if (p) CoTaskMemFree(p);
    return out;
}

// Opens a URL/URI, but only on a short list of schemes.
inline bool uriAllowed(const std::wstring& uri) {
    const std::wstring l = lowerStr(uri);
    for (const wchar_t* s : { L"https://", L"http://", L"mailto:", L"spotify:", L"ms-settings:", L"ms-clock:", L"ms-windows-store:", L"ms-screenclip:", L"microsoft.windows.camera:", L"shell:" })
        if (startsWith(l, s)) return true;
    return false;
}
inline bool openUri(const std::wstring& uri) {
    if (!uriAllowed(uri)) return false;
    INT_PTR r;
    if (startsWith(lowerStr(uri), L"shell:")) r = reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", L"explorer.exe", uri.c_str(), nullptr, SW_SHOWNORMAL));
    else r = reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", uri.c_str(), nullptr, nullptr, SW_SHOWNORMAL));
    return r > 32;
}

inline bool runHidden(const std::wstring& exeAndArgs, bool wait, DWORD waitMs = 0) {
    STARTUPINFOW si = {}; si.cb = sizeof si; si.dwFlags = STARTF_USESHOWWINDOW; si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi = {};
    std::wstring cmd = exeAndArgs;
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) return false;
    if (wait) WaitForSingleObject(pi.hProcess, waitMs);
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    return true;
}
inline std::wstring system32(const wchar_t* exe) {
    wchar_t dir[MAX_PATH] = {};
    GetSystemDirectoryW(dir, MAX_PATH);
    return L"\"" + std::wstring(dir) + L"\\" + exe + L"\"";   // quoted: it goes into a command line
}

// ---------------------------------------------------------------------------------------------------------------------
//  Reminders.exe is its own process: new reminders reach it with WM_COPYDATA (parsed by ParseAddReq in reminders/src/main.cpp)
// ---------------------------------------------------------------------------------------------------------------------
inline bool remindersAddRemote(const std::wstring& title, const std::wstring& list, bool hasDue, int y, int m, int d, bool hasTime, int hh, int mm) {
    HWND w = FindWindowW(L"RemindersCloneWnd", nullptr);
    if (!w) {   // not running: start it hidden next to Notch.exe, then wait a moment for its window
        wchar_t me[MAX_PATH] = {};
        GetModuleFileNameW(nullptr, me, MAX_PATH);
        std::wstring dir = me;
        const size_t slash = dir.find_last_of(L"\\/");
        if (slash == std::wstring::npos) return false;
        dir.resize(slash);
        const std::wstring exe = dir + L"\\Reminders.exe";
        if (GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES) return false;
        if (reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", exe.c_str(), L"--background", dir.c_str(), SW_HIDE)) <= 32) return false;
        for (int i = 0; i < 40 && !w; ++i) { Sleep(100); w = FindWindowW(L"RemindersCloneWnd", nullptr); }
        if (!w) return false;
        Sleep(150);   // let it finish loading its list
    }
    std::wstring payload = title;
    for (auto& c : payload) if (c == L'\x1f') c = L' ';
    std::wstring l2 = list;
    for (auto& c : l2) if (c == L'\x1f') c = L' ';
    payload += L'\x1f'; payload += l2;
    for (int v : { hasDue ? 1 : 0, y, m, d, hasTime ? 1 : 0, hh, mm }) { payload += L'\x1f'; payload += itow(v); }
    COPYDATASTRUCT cds = {};
    cds.dwData = 0x4E52414D;   // 'NRAM'
    cds.cbData = (DWORD)(payload.size() * sizeof(wchar_t));
    cds.lpData = payload.data();
    DWORD_PTR res = 0;
    if (!SendMessageTimeoutW(w, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&cds), SMTO_ABORTIFHUNG, 2500, &res)) return false;
    return res != 0;
}

// ---------------------------------------------------------------------------------------------------------------------
//  timers and alarms (survive a restart)
// ---------------------------------------------------------------------------------------------------------------------
struct Alarm { bool timer = true; long long fireAt = 0; std::wstring label; };

class Scheduler {
public:
    void add(bool timer, long long fireAt, const std::wstring& label) { items_.push_back({ timer, fireAt, label }); save(); }
    size_t clear() { const size_t n = items_.size(); items_.clear(); save(); return n; }
    const std::vector<Alarm>& items() const { return items_; }
    // everything that has gone off (title, body)
    std::vector<std::pair<std::wstring, std::wstring>> popDue() {
        std::vector<std::pair<std::wstring, std::wstring>> out;
        if (items_.empty()) return out;
        const long long now = toSecs(nowLocal());
        bool changed = false;
        for (size_t i = 0; i < items_.size();) {
            if (items_[i].fireAt <= now) {
                const Alarm a = items_[i];
                out.emplace_back(a.timer ? L"Timer" : L"Alarm", a.label.empty() ? (a.timer ? L"Time's up." : L"Wake up.") : a.label);
                items_.erase(items_.begin() + (long long)i);
                changed = true;
            } else ++i;
        }
        if (changed) save();
        return out;
    }
    void load() {
        items_.clear();
        const std::wstring path = file();
        HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f == INVALID_HANDLE_VALUE) return;
        char buf[8192]; DWORD got = 0;
        std::string data;
        while (ReadFile(f, buf, sizeof buf, &got, nullptr) && got) { data.append(buf, got); if (data.size() > 1 << 20) break; }
        CloseHandle(f);
        const std::wstring w = fromUtf8(data);
        size_t pos = 0;
        while (pos < w.size()) {
            size_t e = w.find(L'\n', pos);
            if (e == std::wstring::npos) e = w.size();
            const std::wstring line = w.substr(pos, e - pos);
            pos = e + 1;
            const size_t t1 = line.find(L'\t'), t2 = t1 == std::wstring::npos ? t1 : line.find(L'\t', t1 + 1);
            if (t1 == std::wstring::npos || t2 == std::wstring::npos) continue;
            Alarm a; a.timer = line.substr(0, t1) == L"T"; a.fireAt = std::wcstoll(line.substr(t1 + 1, t2 - t1 - 1).c_str(), nullptr, 10);
            a.label = trimStr(line.substr(t2 + 1));
            if (a.fireAt > 0) items_.push_back(a);
        }
    }
private:
    std::vector<Alarm> items_;
    static std::wstring file() {
        wchar_t base[MAX_PATH] = {};
        const DWORD n = GetEnvironmentVariableW(L"APPDATA", base, MAX_PATH);
        std::wstring dir = (n && n < MAX_PATH ? std::wstring(base) : std::wstring(L".")) + L"\\Notch";
        CreateDirectoryW(dir.c_str(), nullptr);
        return dir + L"\\assistant_alarms.txt";
    }
    void save() const {
        std::wstring w;
        for (const auto& a : items_) {
            std::wstring label = a.label;
            for (auto& c : label) if (c == L'\t' || c == L'\n' || c == L'\r') c = L' ';
            w += std::wstring(a.timer ? L"T" : L"A") + L"\t" + itow(a.fireAt) + L"\t" + label + L"\n";
        }
        const std::string u = toUtf8(w);
        HANDLE f = CreateFileW(file().c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f == INVALID_HANDLE_VALUE) return;
        DWORD wrote = 0;
        if (!u.empty()) WriteFile(f, u.data(), (DWORD)u.size(), &wrote, nullptr);
        CloseHandle(f);
    }
};
inline Scheduler& scheduler() { static Scheduler s; return s; }

// ---------------------------------------------------------------------------------------------------------------------
//  volume (Core Audio)
// ---------------------------------------------------------------------------------------------------------------------
inline bool endpointVolume(Microsoft::WRL::ComPtr<IAudioEndpointVolume>& ep) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);   // S_FALSE / RPC_E_CHANGED_MODE are fine: COM is already up on this thread
    Microsoft::WRL::ComPtr<IMMDeviceEnumerator> en;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en)))) return false;
    Microsoft::WRL::ComPtr<IMMDevice> dev;
    if (FAILED(en->GetDefaultAudioEndpoint(eRender, eMultimedia, &dev))) return false;
    return SUCCEEDED(dev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(ep.GetAddressOf())));
}

// ---------------------------------------------------------------------------------------------------------------------
//  windows
// ---------------------------------------------------------------------------------------------------------------------
struct WinInfo { HWND hwnd; std::wstring title, exe; DWORD pid; bool iconic; };

inline std::wstring exeNameOf(DWORD pid) {
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return {};
    wchar_t buf[MAX_PATH]; DWORD n = MAX_PATH;
    std::wstring out;
    if (QueryFullProcessImageNameW(h, 0, buf, &n)) { out = buf; const size_t s = out.find_last_of(L"\\/"); if (s != std::wstring::npos) out = out.substr(s + 1); }
    CloseHandle(h);
    return lowerStr(out);
}
inline std::vector<WinInfo> listWindows() {
    struct Ctx { std::vector<WinInfo>* v; } ctx;
    std::vector<WinInfo> out;
    ctx.v = &out;
    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        auto* v = reinterpret_cast<Ctx*>(lp)->v;
        if (!IsWindowVisible(h) || GetWindow(h, GW_OWNER)) return TRUE;
        if (GetWindowLongW(h, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) return TRUE;
        int cloaked = 0;
        DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof cloaked);
        if (cloaked) return TRUE;
        wchar_t title[256] = {};
        GetWindowTextW(h, title, 256);
        if (!title[0]) return TRUE;
        wchar_t cls[64] = {};
        GetClassNameW(h, cls, 64);
        if (!wcscmp(cls, L"Progman") || !wcscmp(cls, L"WorkerW") || !wcscmp(cls, L"Shell_TrayWnd") || !wcscmp(cls, L"NotchOverlayWndClass")) return TRUE;
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        if (pid == GetCurrentProcessId()) return TRUE;
        v->push_back({ h, title, exeNameOf(pid), pid, IsIconic(h) != FALSE });
        return TRUE;
    }, reinterpret_cast<LPARAM>(&ctx));
    return out;   // front-to-back order
}
inline std::wstring squash(std::wstring s) {
    s = lowerStr(s);
    s.erase(std::remove_if(s.begin(), s.end(), [](wchar_t c) { return !std::iswalnum((wint_t)c); }), s.end());
    return s;
}
inline std::wstring exeStem(const std::wstring& exe) { return endsWith(exe, L".exe") ? exe.substr(0, exe.size() - 4) : exe; }
inline std::vector<WinInfo> windowsMatching(const std::wstring& name, bool exeOnly = false) {
    const std::wstring want = squash(name);
    std::vector<WinInfo> byExe, byTitle;
    if (want.size() < 2) return byExe;
    for (const auto& w : listWindows()) {
        const std::wstring stem = squash(exeStem(w.exe));
        if (stem == want || (want.size() >= 3 && stem.find(want) != std::wstring::npos)) byExe.push_back(w);
        else if (!exeOnly && squash(w.title).find(want) != std::wstring::npos) byTitle.push_back(w);
    }
    byExe.insert(byExe.end(), byTitle.begin(), byTitle.end());   // the program itself beats a browser tab that mentions it
    return byExe;
}
inline void bringToFront(HWND h) {
    if (!h) return;
    if (IsIconic(h)) ShowWindow(h, SW_RESTORE); else ShowWindow(h, SW_SHOW);
    // Windows only lets the foreground thread hand focus over, so join its input queue for a moment.
    const HWND fg = GetForegroundWindow();
    const DWORD fgThread = fg ? GetWindowThreadProcessId(fg, nullptr) : 0;
    const DWORD me = GetCurrentThreadId();
    const DWORD target = GetWindowThreadProcessId(h, nullptr);
    bool a1 = false, a2 = false;
    if (fgThread && fgThread != me) a1 = AttachThreadInput(me, fgThread, TRUE) != FALSE;
    if (target && target != me && target != fgThread) a2 = AttachThreadInput(me, target, TRUE) != FALSE;
    keybd_event(VK_MENU, 0, 0, 0);                    // an Alt tap also lets the call through
    keybd_event(VK_MENU, 0, KEYEVENTF_KEYUP, 0);
    SetWindowPos(h, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);       // pop to the top ...
    SetWindowPos(h, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);     // ... without staying pinned there
    BringWindowToTop(h);
    SetForegroundWindow(h);
    SetFocus(h);
    if (a2) AttachThreadInput(me, target, FALSE);
    if (a1) AttachThreadInput(me, fgThread, FALSE);
    if (GetForegroundWindow() != h) SwitchToThisWindow(h, TRUE);
}
inline HWND frontUserWindow(bool wantIconic) {
    for (const auto& w : listWindows()) if (w.iconic == wantIconic) return w.hwnd;
    return nullptr;
}

// ---------------------------------------------------------------------------------------------------------------------
//  file search (bounded, read-only)
// ---------------------------------------------------------------------------------------------------------------------
struct FileHit { std::wstring path, name; ULONGLONG mtime = 0; bool dir = false; };

inline bool skipDirName(const std::wstring& n) {
    static const wchar_t* skip[] = { L"node_modules", L".git", L".venv", L"venv", L"__pycache__", L"appdata", L"$recycle.bin", L".cache", L"site-packages", L".vs", L"obj", L".gradle", L"windows" };
    const std::wstring l = lowerStr(n);
    for (const wchar_t* s : skip) if (l == s) return true;
    return false;
}
inline std::vector<FileHit> searchFiles(const Intent& in, DWORD budgetMs = 2500) {
    std::vector<std::wstring> roots;
    const std::wstring rootName = in.get(L"root");
    struct R { const wchar_t* name; const KNOWNFOLDERID* id; };
    const R known[] = { { L"desktop", &FOLDERID_Desktop }, { L"documents", &FOLDERID_Documents }, { L"downloads", &FOLDERID_Downloads },
                        { L"pictures", &FOLDERID_Pictures }, { L"music", &FOLDERID_Music }, { L"videos", &FOLDERID_Videos } };
    for (const auto& r : known)
        if (rootName.empty() || rootName == r.name) { const std::wstring p = knownFolder(*r.id); if (!p.empty()) roots.push_back(p); }

    std::vector<std::wstring> tokens, exts;
    auto split = [](const std::wstring& s, wchar_t sep, std::vector<std::wstring>& v) {
        size_t pos = 0;
        while (pos <= s.size()) { size_t e = s.find(sep, pos); if (e == std::wstring::npos) e = s.size(); if (e > pos) v.push_back(s.substr(pos, e - pos)); pos = e + 1; }
    };
    split(in.get(L"q"), L' ', tokens);
    split(in.get(L"exts"), L',', exts);
    const bool newest = in.num(L"newest") != 0, dirsOnly = in.num(L"dirs") != 0;
    const long long since = in.num(L"since", -1);
    ULONGLONG cutoff = 0;
    if (since >= 0) {
        LocalTime n = nowLocal(); n.hh = n.mm = n.ss = 0;
        cutoff = (ULONGLONG)(toSecs(n) - since * 86400LL + 11644473600LL) * 10000000ULL;
    }
    std::vector<FileHit> hits;
    const ULONGLONG t0 = GetTickCount64();
    size_t seen = 0;
    std::vector<std::wstring> stack(roots.rbegin(), roots.rend());
    while (!stack.empty() && hits.size() < 3000) {
        const std::wstring dir = stack.back(); stack.pop_back();
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileExW((dir + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
        if (h == INVALID_HANDLE_VALUE) continue;
        do {
            if (fd.cFileName[0] == L'.' && (!fd.cFileName[1] || (fd.cFileName[1] == L'.' && !fd.cFileName[2]))) continue;
            ++seen;
            const bool isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            const std::wstring name = fd.cFileName;
            if (isDir && ((fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) || skipDirName(name))) continue;
            if (isDir) stack.push_back(dir + L"\\" + name);
            if (isDir != dirsOnly) continue;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN) continue;
            std::wstring low = lowerStr(name);
            if (!exts.empty()) {
                const size_t dot = low.rfind(L'.');
                const std::wstring ext = dot == std::wstring::npos ? L"" : low.substr(dot + 1);
                if (std::find(exts.begin(), exts.end(), ext) == exts.end()) continue;
            }
            std::wstring norm = low;
            for (auto& ch : norm) if (ch == L'_' || ch == L'-' || ch == L'.') ch = L' ';
            bool all = true;
            for (const auto& t : tokens) if (low.find(t) == std::wstring::npos && norm.find(t) == std::wstring::npos) { all = false; break; }
            if (!all) continue;
            FILETIME local;
            FileTimeToLocalFileTime(&fd.ftLastWriteTime, &local);
            const ULONGLONG mt = ((ULONGLONG)local.dwHighDateTime << 32) | local.dwLowDateTime;
            if (since >= 0 && mt < cutoff) continue;
            hits.push_back({ dir + L"\\" + name, name, mt, isDir });
        } while (FindNextFileW(h, &fd));
        FindClose(h);
        if (GetTickCount64() - t0 > budgetMs || seen > 400000) break;
    }
    const bool byTime = newest || tokens.empty();
    std::sort(hits.begin(), hits.end(), [&](const FileHit& a, const FileHit& b) {
        if (!byTime && !tokens.empty()) {
            const bool pa = lowerStr(a.name).rfind(tokens[0], 0) == 0, pb = lowerStr(b.name).rfind(tokens[0], 0) == 0;
            if (pa != pb) return pa;
            if (a.name.size() != b.name.size() && std::abs((long long)a.name.size() - (long long)b.name.size()) > 8) return a.name.size() < b.name.size();
        }
        return a.mtime > b.mtime;
    });
    return hits;
}
inline bool isRiskyExtension(const std::wstring& name) {
    const std::wstring l = lowerStr(name);
    for (const wchar_t* e : { L".exe", L".bat", L".cmd", L".ps1", L".psm1", L".vbs", L".vbe", L".js", L".jse", L".wsf", L".hta", L".msi", L".reg", L".scr", L".com", L".jar", L".lnk", L".cpl", L".msc", L".pif" })
        if (endsWith(l, e)) return true;
    return false;
}
inline void revealInExplorer(const std::wstring& path) {
    const std::wstring args = L"/select,\"" + path + L"\"";
    ShellExecuteW(nullptr, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
}

inline Result doFileFind(const Intent& in) {
    const std::vector<FileHit> hits = searchFiles(in);
    std::wstring what = in.get(L"q");
    if (what.empty()) what = in.get(L"exts").empty() ? L"that" : L"those";
    if (hits.empty()) return failR(L"I couldn't find any file matching \"" + (in.get(L"q").empty() ? in.get(L"exts") : in.get(L"q")) + L"\" in your Desktop, Documents, Downloads, Pictures, Music or Videos.");
    const FileHit& top = hits.front();
    const bool open = in.get(L"mode") == L"open";
    std::wstring msg;
    if (open && !top.dir && !isRiskyExtension(top.name)) {
        if (reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", top.path.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) > 32) msg = L"Opening " + top.name + L".";
        else { revealInExplorer(top.path); msg = L"I couldn't open it directly, so I showed " + top.name + L" in Explorer."; }
    } else {
        revealInExplorer(top.path);
        msg = L"Showing " + top.name + L" in Explorer.";
    }
    if (hits.size() > 1) {
        msg += L" (" + itow((long long)hits.size()) + (hits.size() >= 3000 ? L"+ matches" : L" matches") + L"; next: " + hits[1].name;
        if (hits.size() > 2) msg += L", " + hits[2].name;
        msg += L")";
    }
    return okR(msg);
}

// ---------------------------------------------------------------------------------------------------------------------
//  the actions
// ---------------------------------------------------------------------------------------------------------------------
inline std::wstring pct(float v) { return itow((long long)std::lround(v * 100.0f)) + L"%"; }

inline Result doVolume(const Intent& in) {
    Microsoft::WRL::ComPtr<IAudioEndpointVolume> ep;
    const bool have = endpointVolume(ep);
    const std::wstring k = in.kind;
    const int amount = (int)in.num(L"amount", 10);
    if (!have) {
        // fall back to the volume keys (each press is about 2%)
        if (k == L"volume.mute" || k == L"volume.unmute") { sendKeys({ VK_VOLUME_MUTE }); return okR(k == L"volume.mute" ? L"Toggled mute." : L"Toggled mute."); }
        if (k == L"volume.up" || k == L"volume.down") {
            for (int i = 0; i < std::max(1, amount / 2); ++i) sendKeys({ (WORD)(k == L"volume.up" ? VK_VOLUME_UP : VK_VOLUME_DOWN) });
            return okR(k == L"volume.up" ? L"Volume up." : L"Volume down.");
        }
        return failR(L"I couldn't reach the audio device.");
    }
    float cur = 0; BOOL muted = FALSE;
    ep->GetMasterVolumeLevelScalar(&cur);
    ep->GetMute(&muted);
    if (k == L"volume.get") return okR(muted ? L"Volume is " + pct(cur) + L" (muted)." : L"Volume is " + pct(cur) + L".");
    if (k == L"volume.mute") { ep->SetMute(TRUE, nullptr); return okR(L"Muted."); }
    if (k == L"volume.unmute") { ep->SetMute(FALSE, nullptr); return okR(L"Unmuted. Volume is " + pct(cur) + L"."); }
    float target = cur;
    if (k == L"volume.set") target = (float)std::clamp<long long>(in.num(L"level"), 0, 100) / 100.0f;
    else if (k == L"volume.up") target = std::min(1.0f, cur + amount / 100.0f);
    else if (k == L"volume.down") target = std::max(0.0f, cur - amount / 100.0f);
    ep->SetMasterVolumeLevelScalar(target, nullptr);
    if (muted && target > 0) ep->SetMute(FALSE, nullptr);
    return okR(L"Volume " + pct(target) + L".");
}

inline Result doBrightness(const Intent& in) {
    // Laptop panels only (WMI). Integer-only parameters; PowerShell is started hidden and not waited for.
    std::wstring body;
    const std::wstring pre = L"$m=(Get-CimInstance -Namespace root/WMI -ClassName WmiMonitorBrightnessMethods);";
    if (in.kind == L"brightness.set") {
        const long long lv = std::clamp<long long>(in.num(L"level"), 0, 100);
        body = pre + L"$m.WmiSetBrightness(1," + itow(lv) + L")";
    } else {
        const long long amt = std::clamp<long long>(in.num(L"amount", 20), 1, 100) * (in.kind == L"brightness.up" ? 1 : -1);
        body = L"$b=(Get-CimInstance -Namespace root/WMI -ClassName WmiMonitorBrightness).CurrentBrightness;$n=[Math]::Max(0,[Math]::Min(100,$b+(" + itow(amt) + L")));" + pre + L"$m.WmiSetBrightness(1,$n)";
    }
    const std::wstring cmd = system32(L"WindowsPowerShell\\v1.0\\powershell.exe") + L" -NoProfile -NonInteractive -WindowStyle Hidden -Command \"" + body + L"\"";
    if (!runHidden(cmd, false)) return failR(L"I couldn't start the brightness change.");
    return okR(L"Adjusting brightness. (This works on laptop screens; most desktop monitors don't allow it.)");
}

inline Result doPower(const Intent& in) {
    const std::wstring k = in.kind;
    if (k == L"power.lock") { LockWorkStation(); return okR(L"Locking."); }
    if (k == L"power.sleep") {
        // powrprof.dll is loaded on demand so no extra import library is needed in the link line
        using SetSuspendStateFn = BOOLEAN(WINAPI*)(BOOLEAN, BOOLEAN, BOOLEAN);
        HMODULE m = LoadLibraryW(L"powrprof.dll");
        auto fn = m ? reinterpret_cast<SetSuspendStateFn>(reinterpret_cast<void*>(GetProcAddress(m, "SetSuspendState"))) : nullptr;
        if (!fn) return failR(L"I couldn't put the PC to sleep.");
        fn(FALSE, FALSE, FALSE);
        return okR(L"Going to sleep.");
    }
    const std::wstring sd = system32(L"shutdown.exe");
    if (k == L"power.shutdown") return runHidden(sd + L" /s /t 30", false) ? okR(L"Shutting down in 30 seconds. Say \"cancel shutdown\" to stop it.") : failR(L"I couldn't start the shutdown.");
    if (k == L"power.restart") return runHidden(sd + L" /r /t 30", false) ? okR(L"Restarting in 30 seconds. Say \"cancel shutdown\" to stop it.") : failR(L"I couldn't start the restart.");
    if (k == L"power.signout") return runHidden(sd + L" /l", false) ? okR(L"Signing out.") : failR(L"I couldn't sign out.");
    if (k == L"power.cancel") { runHidden(sd + L" /a", true, 2000); return okR(L"Cancelled, if one was pending."); }
    return failR(L"Unknown power action.");
}

inline Result doTheme(const Intent& in) {
    HKEY key;
    const wchar_t* path = L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize";
    if (RegOpenKeyExW(HKEY_CURRENT_USER, path, 0, KEY_READ | KEY_WRITE, &key) != ERROR_SUCCESS) return failR(L"I couldn't open the theme settings.");
    DWORD cur = 1, sz = sizeof cur;
    RegQueryValueExW(key, L"AppsUseLightTheme", nullptr, nullptr, reinterpret_cast<BYTE*>(&cur), &sz);
    DWORD light = in.kind == L"theme.light" ? 1 : in.kind == L"theme.dark" ? 0 : (cur ? 0 : 1);
    RegSetValueExW(key, L"AppsUseLightTheme", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&light), sizeof light);
    RegSetValueExW(key, L"SystemUsesLightTheme", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&light), sizeof light);
    RegCloseKey(key);
    DWORD_PTR res = 0;
    SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0, reinterpret_cast<LPARAM>(L"ImmersiveColorSet"), SMTO_ABORTIFHUNG, 200, &res);
    return okR(light ? L"Light mode." : L"Dark mode.");
}

inline std::wstring musicUrl(const std::wstring& service, const std::wstring& q, bool& isSpotify) {
    isSpotify = false;
    const std::wstring e = urlEncode(q);
    if (service == L"spotify") { isSpotify = true; return L"spotify:search:" + replaceAll(e, L"+", L"%20"); }
    if (service == L"youtube music") return L"https://music.youtube.com/search?q=" + e;
    if (service == L"soundcloud") return L"https://soundcloud.com/search?q=" + e;
    if (service == L"apple music") return L"https://music.apple.com/search?term=" + e;
    if (service == L"deezer") return L"https://www.deezer.com/search/" + e;
    if (service == L"tidal") return L"https://tidal.com/search?q=" + e;
    if (service == L"amazon music") return L"https://music.amazon.com/search/" + e;
    if (service == L"pandora") return L"https://www.pandora.com/search/" + e;
    return L"https://www.youtube.com/results?search_query=" + e;
}
// ---------------------------------------------------------------------------------------------------------------------
//  installed apps: everything in the Start menu "All apps" list, Store/MSIX apps included (the Claude desktop app, ...)
// ---------------------------------------------------------------------------------------------------------------------
struct AppEntry { std::wstring name, id; };
inline std::vector<AppEntry> installedApps(bool refresh = false) {
    static std::vector<AppEntry> cache;
    static ULONGLONG at = 0;
    if (!refresh && !cache.empty() && GetTickCount64() - at < 120000) return cache;
    std::vector<AppEntry> out;
    const HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    PIDLIST_ABSOLUTE pidl = nullptr;
    if (SUCCEEDED(SHGetKnownFolderIDList(FOLDERID_AppsFolder, 0, nullptr, &pidl)) && pidl) {
        Microsoft::WRL::ComPtr<IShellItem> folder;
        if (SUCCEEDED(SHCreateItemFromIDList(pidl, IID_PPV_ARGS(folder.GetAddressOf())))) {
            Microsoft::WRL::ComPtr<IEnumShellItems> en;
            if (SUCCEEDED(folder->BindToHandler(nullptr, BHID_EnumItems, IID_PPV_ARGS(en.GetAddressOf())))) {
                for (;;) {
                    Microsoft::WRL::ComPtr<IShellItem> it;
                    ULONG got = 0;
                    if (en->Next(1, it.GetAddressOf(), &got) != S_OK || got != 1) break;
                    PWSTR nm = nullptr, id = nullptr;
                    if (SUCCEEDED(it->GetDisplayName(SIGDN_NORMALDISPLAY, &nm)) && SUCCEEDED(it->GetDisplayName(SIGDN_PARENTRELATIVEPARSING, &id)) && nm && id) {
                        const std::wstring n = nm;
                        if (lowerStr(n).find(L"uninstall") == std::wstring::npos) out.push_back({ n, id });
                    }
                    if (nm) CoTaskMemFree(nm);
                    if (id) CoTaskMemFree(id);
                }
            }
        }
        CoTaskMemFree(pidl);
    }
    if (SUCCEEDED(co)) CoUninitialize();
    if (!out.empty()) { cache = out; at = GetTickCount64(); }
    return cache;
}
// best installed app for a spoken name, or nullptr
inline const AppEntry* findInstalledApp(const std::wstring& spoken, const std::vector<AppEntry>& apps, int* scoreOut = nullptr) {
    const std::wstring q = squash(spoken);
    if (q.size() < 2) return nullptr;
    const AppEntry* best = nullptr; int bestScore = 0;
    for (const auto& a : apps) {
        const std::wstring n = squash(a.name);
        if (n.empty()) continue;
        int sc = 0;
        if (n == q) sc = 100;
        else if (n.compare(0, q.size(), q) == 0) sc = 80 - (int)std::min<size_t>(20, n.size() - q.size());
        else if (q.size() >= 3 && n.find(q) != std::wstring::npos) sc = 60 - (int)std::min<size_t>(20, n.size() - q.size());
        else if (n.size() >= 4 && q.find(n) != std::wstring::npos) sc = 50;
        else if (q.size() >= 5 && editDistance(q, n) <= (q.size() >= 8 ? 2 : 1)) sc = 45;
        if (sc > bestScore) { bestScore = sc; best = &a; }
    }
    if (bestScore < 45) return nullptr;
    if (scoreOut) *scoreOut = bestScore;
    return best;
}
inline bool launchInstalledApp(const AppEntry& a) {
    const std::wstring target = L"shell:AppsFolder\\" + a.id;
    return reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", target.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) > 32;
}

inline bool spotifyInstalled() {
    HKEY k;
    if (RegOpenKeyExW(HKEY_CLASSES_ROOT, L"spotify", 0, KEY_READ, &k) == ERROR_SUCCESS) { RegCloseKey(k); return true; }
    return false;
}

inline bool schemeInstalled(const std::wstring& uri) {
    const size_t c = uri.find(L':');
    if (c == std::wstring::npos || c < 2) return false;
    const std::wstring scheme = uri.substr(0, c);
    if (scheme == L"http" || scheme == L"https") return true;
    HKEY k;
    if (RegOpenKeyExW(HKEY_CLASSES_ROOT, scheme.c_str(), 0, KEY_READ, &k) == ERROR_SUCCESS) { RegCloseKey(k); return true; }
    return false;
}
// wait (politely) for a program we just started to show a window, so the next step of "open X and ..." has something to act on
inline bool waitForWindow(const std::wstring& name, DWORD maxMs) {
    const ULONGLONG t0 = GetTickCount64();
    for (;;) {
        if (!windowsMatching(name).empty()) { Sleep(250); return true; }
        if (GetTickCount64() - t0 > maxMs) return false;
        Sleep(200);
    }
}

inline Result doOpenAny(const Intent& in) {
    const std::wstring name = in.get(L"name");
    const std::wstring nameL = lowerStr(name);
    const bool preferWindow = in.get(L"prefer") == L"window";
    auto tryWindow = [&]() -> bool {
        const auto ws = windowsMatching(name);
        if (ws.empty()) return false;
        bringToFront(ws.front().hwnd);
        return true;
    };
    if (preferWindow && tryWindow()) return okR(L"Switched to " + name + L".");
    // a few names that are programs rather than Start Menu shortcuts
    static const struct { const wchar_t* n; const wchar_t* exe; } alias[] = {
        { L"calculator", L"calc.exe" }, { L"calc", L"calc.exe" }, { L"task manager", L"taskmgr.exe" }, { L"notepad", L"notepad.exe" }, { L"paint", L"mspaint.exe" },
        { L"file explorer", L"explorer.exe" }, { L"explorer", L"explorer.exe" }, { L"files", L"explorer.exe" }, { L"command prompt", L"cmd.exe" }, { L"cmd", L"cmd.exe" },
        { L"powershell", L"powershell.exe" }, { L"terminal", L"wt.exe" }, { L"windows terminal", L"wt.exe" }, { L"word", L"winword.exe" }, { L"excel", L"excel.exe" },
        { L"powerpoint", L"powerpnt.exe" }, { L"outlook app", L"outlook.exe" }, { L"edge", L"msedge.exe" }, { L"microsoft edge", L"msedge.exe" }, { L"chrome", L"chrome.exe" },
        { L"google chrome", L"chrome.exe" }, { L"firefox", L"firefox.exe" }, { L"brave", L"brave.exe" }, { L"vscode", L"code.exe" }, { L"vs code", L"code.exe" },
        { L"visual studio code", L"code.exe" }, { L"snipping tool", L"snippingtool.exe" }, { L"character map", L"charmap.exe" }, { L"registry editor", L"regedit.exe" },
        { L"device manager", L"devmgmt.msc" }, { L"disk management", L"diskmgmt.msc" }, { L"services", L"services.msc" }, { L"resource monitor", L"resmon.exe" },
    };
    for (const auto& a : alias)
        if (nameL == a.n && reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", a.exe, nullptr, nullptr, SW_SHOWNORMAL)) > 32) return okR(L"Opening " + name + L".");
    {   // an installed app (Start menu list, Store apps included). If it's already running, bring it forward instead of starting a second copy.
        const auto apps = installedApps();
        if (const AppEntry* a = findInstalledApp(name, apps)) {
            const auto running = windowsMatching(a->name, true);
            const auto running2 = running.empty() ? windowsMatching(name, true) : running;
            if (!running2.empty()) { bringToFront(running2.front().hwnd); return okR(L"Brought " + a->name + L" to the front."); }
            if (launchInstalledApp(*a)) return okR(L"Opening " + a->name + L".");
        }
    }
    {
        const std::wstring target = capability::Registry::resolveApp(name);
        if (!target.empty() && reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", target.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) > 32) return okR(L"Opening " + name + L".");
    }
    if (in.get(L"appFirst") == L"1") {            // wanted the program, but it isn't installed: say so, then fall back to the website
        if (in.has(L"url") && openUri(in.get(L"url"))) return okR(L"I couldn't find a " + name + L" app on this PC, so I opened the website.");
    }
    if (in.has(L"url") && openUri(in.get(L"url"))) return okR(L"Opening " + name + L" in your browser.");
    if (!preferWindow && tryWindow()) return okR(L"Switched to " + name + L".");
    // last resort: maybe it's a file or folder
    Intent f = mk(L"file.find");
    FileQuery q = parseFileQuery(nameL);
    f.a[L"q"] = joinList(q.tokens, L" "); f.a[L"exts"] = joinList(q.exts, L","); f.a[L"newest"] = q.newest ? L"1" : L"0";
    f.a[L"since"] = itow(q.sinceDays); f.a[L"root"] = q.root; f.a[L"dirs"] = L"0"; f.a[L"mode"] = L"open";
    if (!q.tokens.empty()) {
        const auto hits = searchFiles(f, 1500);
        if (!hits.empty()) return doFileFind(f);
    }
    return failR(L"I couldn't find an app, window or file called \"" + name + L"\".");
}

// ---------------------------------------------------------------------------------------------------------------------
//  keystrokes (go to the window you were last using, not to the assistant's own window)
// ---------------------------------------------------------------------------------------------------------------------
inline WORD vkForToken(const std::wstring& t) {
    static const struct { const wchar_t* n; WORD vk; } tbl[] = {
        { L"ctrl", VK_CONTROL }, { L"alt", VK_MENU }, { L"shift", VK_SHIFT }, { L"win", VK_LWIN }, { L"up", VK_UP }, { L"down", VK_DOWN }, { L"left", VK_LEFT }, { L"right", VK_RIGHT },
        { L"enter", VK_RETURN }, { L"esc", VK_ESCAPE }, { L"tab", VK_TAB }, { L"space", VK_SPACE }, { L"backspace", VK_BACK }, { L"delete", VK_DELETE }, { L"home", VK_HOME },
        { L"end", VK_END }, { L"pageup", VK_PRIOR }, { L"pagedown", VK_NEXT }, { L"insert", VK_INSERT }, { L"printscreen", VK_SNAPSHOT } };
    for (const auto& e : tbl) if (t == e.n) return e.vk;
    if (t.size() == 1) { const wchar_t ch = t[0]; return (WORD)((ch >= L'a' && ch <= L'z') ? (ch - L'a' + 'A') : ch); }
    if (t.size() >= 2 && t[0] == L'f') return (WORD)(VK_F1 + std::stoi(t.substr(1)) - 1);
    return 0;
}
inline HWND resolveTarget(const Intent& in) {            // the window an earlier step opened ("name"), else the front user window
    const std::wstring nm = in.get(L"name");
    if (!nm.empty()) { const auto ws = windowsMatching(nm); if (!ws.empty()) return ws.front().hwnd; }
    return frontUserWindow(false);
}
inline bool isForeground(HWND w) {
    const HWND fg = GetForegroundWindow();
    return fg && (fg == w || GetAncestor(fg, GA_ROOTOWNER) == GetAncestor(w, GA_ROOTOWNER));
}
// Brings `w` to the front and WAITS until it really is the foreground window and answers messages (a window that was just
// launched is visible long before it takes input). false = could not get focus in time: the caller must not type.
inline bool focusWindow(HWND w, DWORD maxMs) {
    if (!w || !IsWindow(w)) return false;
    const ULONGLONG t0 = GetTickCount64();
    for (;;) {
        DWORD_PTR r = 0;
        if (SendMessageTimeoutW(w, WM_NULL, 0, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, 300, &r)) {
            if (!isForeground(w)) { bringToFront(w); Sleep(80); }
            if (isForeground(w)) return true;
        }
        if (GetTickCount64() - t0 > maxMs) return false;
        Sleep(100);
    }
}
inline Result doKeys(const Intent& in) {
    const std::wstring combo = in.get(L"combo");
    std::vector<WORD> vks;
    size_t pos = 0;
    while (pos <= combo.size()) {
        size_t e = combo.find(L'+', pos);
        if (e == std::wstring::npos) e = combo.size();
        const WORD vk = vkForToken(combo.substr(pos, e - pos));
        if (!vk) return failR(L"I don't know that key.");
        vks.push_back(vk);
        pos = e + 1;
    }
    if (vks.empty()) return failR(L"Which keys?");
    if (HWND w = resolveTarget(in)) {
        democursor::ghostGlide(w, 900);
        if (!focusWindow(w, 2500)) { democursor::ghostRelease(0); return failR(L"I couldn't bring that window to the front, so I didn't press anything."); }
        Sleep(120);
    }
    std::vector<INPUT> ev;
    for (WORD vk : vks) { INPUT i = {}; i.type = INPUT_KEYBOARD; i.ki.wVk = vk; i.ki.dwFlags = isExtendedKey(vk) ? KEYEVENTF_EXTENDEDKEY : 0; ev.push_back(i); }
    for (size_t n = vks.size(); n-- > 0;) { INPUT i = {}; i.type = INPUT_KEYBOARD; i.ki.wVk = vks[n]; i.ki.dwFlags = KEYEVENTF_KEYUP | (isExtendedKey(vks[n]) ? KEYEVENTF_EXTENDEDKEY : 0); ev.push_back(i); }
    SendInput((UINT)ev.size(), ev.data(), sizeof(INPUT));
    democursor::ghostRelease(700);
    return okR(in.get(L"msg").empty() ? L"Pressed " + combo + L"." : in.get(L"msg"));
}
// One character at a time (a 300-character burst is dropped by Windows 11 Notepad and other XAML / Chromium inputs); focus is
// re-checked every 16 characters. Returns how many characters went out.
inline size_t typePaced(HWND target, const std::wstring& text) {
    size_t sent = 0;
    for (size_t i = 0; i < text.size(); ++i) {
        if (i % 16 == 0 && !isForeground(target) && !focusWindow(target, 1500)) return sent;
        wchar_t ch = text[i];
        if (ch == L'\r') { if (i + 1 < text.size() && text[i + 1] == L'\n') ++i; ch = L'\n'; }
        INPUT in[2] = {};
        in[0].type = INPUT_KEYBOARD;
        if (ch == L'\n' || ch == L'\t') { in[0].ki.wVk = ch == L'\n' ? VK_RETURN : VK_TAB; in[0].ki.wScan = (WORD)MapVirtualKeyW(in[0].ki.wVk, MAPVK_VK_TO_VSC); }
        else { in[0].ki.wScan = ch; in[0].ki.dwFlags = KEYEVENTF_UNICODE; }
        in[1] = in[0];
        in[1].ki.dwFlags |= KEYEVENTF_KEYUP;
        if (SendInput(2, in, sizeof(INPUT)) != 2) return sent;       // blocked (for example by an elevated window)
        ++sent;
        Sleep(6);
    }
    return sent;
}
inline Result doType(const Intent& in) {
    std::wstring text = in.get(L"text");
    if (text.empty()) return failR(L"Type what?");
    if (text.size() > 300) text.resize(300);
    HWND w = resolveTarget(in);
    if (!w) return failR(L"I couldn't find a window to type into.");
    democursor::ghostGlide(w, 900);
    if (!focusWindow(w, 3000)) { democursor::ghostRelease(0); return failR(L"I couldn't bring that window to the front, so I didn't type anything."); }
    Sleep(250);                                                       // let the edit control take the keyboard focus
    const size_t n = typePaced(w, text);
    democursor::ghostRelease(700);
    if (n == 0) return failR(L"Windows wouldn't let me type there (is it running as administrator?).");
    if (n < text.size()) return failR(L"Only typed " + std::to_wstring(n) + L" of " + std::to_wstring(text.size()) + L" characters: the window lost focus.");
    return okR(L"Typed it.");
}

inline Result doWindowOp(const Intent& in) {
    const std::wstring k = in.kind;
    const std::wstring nm = in.get(L"name");
    HWND w = nullptr;
    if (!nm.empty()) {
        auto ws = windowsMatching(nm);
        if (ws.empty()) {                                    // "word" -> Microsoft Word, "vs code" -> Visual Studio Code ...
            const auto apps = installedApps();
            int score = 0;
            if (const AppEntry* a = findInstalledApp(nm, apps, &score); a && score >= 60) ws = windowsMatching(a->name, true);
        }
        if (ws.empty()) return failR(L"I couldn't find an open window for \"" + nm + L"\". Is it running?");
        w = ws.front().hwnd;
    } else {
        w = frontUserWindow(k == L"window.restore");
    }
    if (!w) return failR(k == L"window.restore" ? L"There's no minimized window to restore." : L"I couldn't find a window to work on.");
    if (k == L"window.minimize") { ShowWindow(w, SW_MINIMIZE); return okR(L"Minimized."); }
    if (k == L"window.maximize") { ShowWindow(w, SW_MAXIMIZE); return okR(L"Maximized."); }
    if (k == L"window.restore") { bringToFront(w); return okR(L"Restored."); }
    if (k == L"window.close") { PostMessageW(w, WM_CLOSE, 0, 0); return okR(L"Closing the window."); }
    if (k == L"window.snap") {
        bringToFront(w);
        Sleep(60);
        sendKeys({ VK_LWIN, in.get(L"side") == L"left" ? (WORD)VK_LEFT : (WORD)VK_RIGHT });
        return okR(L"Snapped " + in.get(L"side") + L".");
    }
    return failR(L"Unknown window action.");
}

inline Result doAppClose(const Intent& in) {
    const auto ws = windowsMatching(in.get(L"name"));
    if (ws.empty()) return failR(L"I don't see \"" + in.get(L"name") + L"\" running.");
    for (const auto& w : ws) PostMessageW(w.hwnd, WM_CLOSE, 0, 0);   // polite: the app can still ask to save
    return okR(L"Asked " + in.get(L"name") + L" to close.");
}
inline Result doAppKill(const Intent& in) {
    const std::wstring want = squash(in.get(L"name"));
    if (want.size() < 3) return failR(L"Tell me which app, for example \"force quit notepad\".");
    static const wchar_t* never[] = { L"system", L"csrss", L"winlogon", L"services", L"lsass", L"svchost", L"smss", L"wininit", L"explorer", L"dwm", L"fontdrvhost", L"registry" };
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return failR(L"I couldn't list running programs.");
    PROCESSENTRY32W pe; pe.dwSize = sizeof pe;
    int killed = 0;
    if (Process32FirstW(snap, &pe)) do {
        const std::wstring stem = squash(exeStem(lowerStr(pe.szExeFile)));
        if (stem != want && !(want.size() >= 4 && stem.find(want) != std::wstring::npos)) continue;
        bool protectedName = pe.th32ProcessID == GetCurrentProcessId();
        for (const wchar_t* n : never) if (stem == n) protectedName = true;
        if (protectedName) continue;
        if (HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, pe.th32ProcessID)) { if (TerminateProcess(h, 1)) ++killed; CloseHandle(h); }
    } while (Process32NextW(snap, &pe));
    CloseHandle(snap);
    return killed ? okR(L"Force-quit " + in.get(L"name") + L".") : failR(L"I couldn't find (or end) \"" + in.get(L"name") + L"\".");
}

inline std::wstring notesPath() { const std::wstring d = knownFolder(FOLDERID_Documents); return d.empty() ? L"" : d + L"\\Notch Notes.txt"; }

inline Result doInfo(const Intent& in) {
    const std::wstring k = in.kind;
    if (k == L"info.battery") {
        SYSTEM_POWER_STATUS s;
        if (!GetSystemPowerStatus(&s) || s.BatteryFlag == 128) return okR(L"This PC doesn't report a battery.");
        std::wstring m = s.BatteryLifePercent == 255 ? L"Battery level unknown" : L"Battery is at " + itow(s.BatteryLifePercent) + L"%";
        if (s.ACLineStatus == 1) m += (s.BatteryFlag & 8) ? L" and charging." : L" and plugged in.";
        else { m += L"."; if (s.BatteryLifeTime != (DWORD)-1) m += L" About " + formatDuration(s.BatteryLifeTime) + L" left."; }
        return okR(m);
    }
    if (k == L"info.disk") {
        wchar_t drive[8] = L"C:\\";
        wchar_t sd[MAX_PATH] = {};
        if (GetEnvironmentVariableW(L"SystemDrive", sd, MAX_PATH) && sd[0] && sd[1] == L':') { drive[0] = sd[0]; }
        ULARGE_INTEGER freeB, totalB, totalFree;
        if (!GetDiskFreeSpaceExW(drive, &freeB, &totalB, &totalFree)) return failR(L"I couldn't read the disk.");
        auto gb = [](ULONGLONG b) { wchar_t buf[32]; std::swprintf(buf, 32, L"%.1f GB", b / 1073741824.0); return std::wstring(buf); };
        return okR(std::wstring(1, drive[0]) + L": has " + gb(freeB.QuadPart) + L" free of " + gb(totalB.QuadPart) + L".");
    }
    if (k == L"info.memory") {
        MEMORYSTATUSEX m; m.dwLength = sizeof m;
        if (!GlobalMemoryStatusEx(&m)) return failR(L"I couldn't read memory usage.");
        wchar_t buf[96];
        std::swprintf(buf, 96, L"%.1f GB of %.1f GB in use (%lu%%).", (m.ullTotalPhys - m.ullAvailPhys) / 1073741824.0, m.ullTotalPhys / 1073741824.0, (unsigned long)m.dwMemoryLoad);
        return okR(buf);
    }
    if (k == L"info.uptime") return okR(L"Your PC has been on for " + formatDuration((long long)(GetTickCount64() / 1000)) + L".");
    if (k == L"info.user") {
        wchar_t u[256] = {}, c[256] = {}; DWORD un = 256, cn = 256;
        GetUserNameW(u, &un); GetComputerNameW(c, &cn);
        return okR(L"You're " + std::wstring(u) + L" on " + c + L".");
    }
    return failR(L"Unknown info request.");
}

inline Result runSeq(const Intent& in);
inline Result run(const Intent& in) {
    const std::wstring k = in.kind;
    if (k == L"say") return okR(in.get(L"msg"));

    // ---- reminders, timers, alarms, notes, clipboard
    if (k == L"reminder.show") { if (host().showReminders) host().showReminders(); return okR(L"Opening Reminders."); }
    if (k == L"reminder.add") {
        if (!host().addReminder) return failR(L"Reminders isn't available.");
        const bool due = in.has(L"hasDue");
        if (!host().addReminder(in.get(L"text"), in.get(L"list"), due, (int)in.num(L"y"), (int)in.num(L"m"), (int)in.num(L"d"), in.num(L"hasTime") != 0, (int)in.num(L"hh"), (int)in.num(L"mm")))
            return failR(L"I couldn't reach the Reminders app.");
        std::wstring txt = in.get(L"text");
        if (txt.size() > 1 && std::iswupper((wint_t)txt[0]) && !std::iswupper((wint_t)txt[1])) txt[0] = (wchar_t)std::towlower((wint_t)txt[0]);
        std::wstring m = L"Okay, I'll remind you to " + txt;
        if (!in.get(L"list").empty()) m = L"Added \"" + in.get(L"text") + L"\" to your " + in.get(L"list") + L" list";
        if (due) m += L" " + in.get(L"when");
        return okR(m + L".");
    }
    if (k == L"timer.set") {
        const long long secs = in.num(L"secs");
        scheduler().add(true, toSecs(nowLocal()) + secs, in.get(L"label"));
        return okR(L"Timer set for " + in.get(L"desc") + (in.get(L"label").empty() ? L"." : L" (" + in.get(L"label") + L")."));
    }
    if (k == L"alarm.set") {
        scheduler().add(false, in.num(L"epoch"), in.get(L"label"));
        return okR(L"Alarm set for " + in.get(L"when") + L".");
    }
    if (k == L"timer.cancel") { const size_t n = scheduler().clear(); return okR(n ? L"Cancelled " + itow((long long)n) + (n == 1 ? L" timer/alarm." : L" timers/alarms.") : L"You have no timers or alarms."); }
    if (k == L"timer.show") {
        const auto& items = scheduler().items();
        if (items.empty()) return okR(L"You have no timers or alarms.");
        const long long now = toSecs(nowLocal());
        std::wstring m;
        for (const auto& a : items) {
            if (!m.empty()) m += L"  ";
            m += a.timer ? L"Timer: " + formatDuration(a.fireAt - now) + L" left." : L"Alarm: " + fmtDate(fromSecs(a.fireAt), nowLocal()) + L" at " + fmtClock(fromSecs(a.fireAt).hh, fromSecs(a.fireAt).mm) + L".";
        }
        return okR(m);
    }
    if (k == L"note.add") {
        const std::wstring path = notesPath();
        if (path.empty()) return failR(L"I couldn't find your Documents folder.");
        const LocalTime n = nowLocal();
        wchar_t stamp[40];
        std::swprintf(stamp, 40, L"[%04d-%02d-%02d %02d:%02d] ", n.y, n.m, n.d, n.hh, n.mm);
        std::string line = toUtf8(std::wstring(stamp) + in.get(L"text") + L"\r\n");
        const bool fresh = GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES;
        HANDLE f = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f == INVALID_HANDLE_VALUE) return failR(L"I couldn't write the note.");
        DWORD w = 0;
        if (fresh) { const char bom[] = "\xEF\xBB\xBF"; WriteFile(f, bom, 3, &w, nullptr); }
        WriteFile(f, line.data(), (DWORD)line.size(), &w, nullptr);
        CloseHandle(f);
        return okR(L"Noted. (Saved in Documents\\Notch Notes.txt)");
    }
    if (k == L"note.show") {
        const std::wstring path = notesPath();
        if (path.empty() || GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) return okR(L"You haven't saved any notes yet. Try \"take a note buy milk\".");
        ShellExecuteW(nullptr, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return okR(L"Opening your notes.");
    }
    if (k == L"clipboard.copy") return copyToClipboard(in.get(L"text")) ? okR(L"Copied to the clipboard.") : failR(L"I couldn't use the clipboard.");
    if (k == L"clipboard.clear") return copyToClipboard(L"") ? okR(L"Clipboard cleared.") : failR(L"I couldn't use the clipboard.");
    if (k == L"clipboard.read") {
        std::wstring c = readClipboard();
        if (c.empty()) return okR(L"The clipboard has no text.");
        if (c.size() > 160) c = c.substr(0, 157) + L"...";
        for (auto& ch : c) if (ch == L'\r' || ch == L'\n' || ch == L'\t') ch = L' ';
        return okR(L"Clipboard: " + c);
    }

    // ---- media and sound
    if (k == L"media.play") {
        if (host().mediaPlaying && host().mediaPlaying()) return okR(L"It's already playing.");
        if (host().mediaToggle) host().mediaToggle(); else sendKeys({ VK_MEDIA_PLAY_PAUSE });
        return okR(L"Playing.");
    }
    if (k == L"media.pause") {
        if (host().mediaPlaying && !host().mediaPlaying()) return okR(L"Nothing is playing right now.");
        if (host().mediaToggle) host().mediaToggle(); else sendKeys({ VK_MEDIA_PLAY_PAUSE });
        return okR(L"Paused.");
    }
    if (k == L"media.toggle") { if (host().mediaToggle) host().mediaToggle(); else sendKeys({ VK_MEDIA_PLAY_PAUSE }); return okR(L"Done."); }
    if (k == L"media.next") { if (host().mediaNext) host().mediaNext(); else sendKeys({ VK_MEDIA_NEXT_TRACK }); return okR(L"Next track."); }
    if (k == L"media.prev") { if (host().mediaPrev) host().mediaPrev(); else sendKeys({ VK_MEDIA_PREV_TRACK }); return okR(L"Previous track."); }
    if (k == L"media.nowplaying") {
        const std::wstring np = host().nowPlaying ? host().nowPlaying() : L"";
        return okR(np.empty() ? L"Nothing is playing right now." : L"Now playing: " + np);
    }
    if (k == L"music.play") {
        std::wstring service = in.get(L"service");
        if (service.empty()) service = spotifyInstalled() ? L"spotify" : L"youtube";
        if (service == L"yt") service = L"youtube";
        bool sp = false;
        const std::wstring uri = musicUrl(service, in.get(L"query"), sp);
        if (!openUri(uri)) return failR(L"I couldn't open " + service + L".");
        return okR(L"Searching " + service + L" for \"" + in.get(L"query") + L"\". (I can open the results; you press play.)");
    }
    if (startsWith(k, L"volume.")) return doVolume(in);
    if (startsWith(k, L"brightness.")) return doBrightness(in);

    // ---- computer
    if (startsWith(k, L"power.")) return doPower(in);
    if (k == L"recyclebin.empty") {
        const HRESULT hr = SHEmptyRecycleBinW(nullptr, nullptr, SHERB_NOCONFIRMATION | SHERB_NOPROGRESSUI | SHERB_NOSOUND);
        return (SUCCEEDED(hr) || hr == S_FALSE) ? okR(L"Recycle Bin emptied.") : failR(L"I couldn't empty the Recycle Bin.");
    }
    if (k == L"screenshot") {
        if (in.get(L"mode") == L"region") { sendKeys({ VK_LWIN, VK_SHIFT, 'S' }); return okR(L"Drag to choose the area."); }
        sendKeys({ VK_LWIN, VK_SNAPSHOT });
        return okR(L"Screenshot saved to Pictures > Screenshots.");
    }
    if (k == L"desktop.show") { sendKeys({ VK_LWIN, 'D' }); return okR(L"Showing the desktop."); }
    if (k == L"task.view") { sendKeys({ VK_LWIN, VK_TAB }); return okR(L"Task view."); }
    if (startsWith(k, L"theme.")) return doTheme(in);
    if (startsWith(k, L"info.")) return doInfo(in);
    if (k == L"keys.press") return doKeys(in);
    if (k == L"keys.type") return doType(in);
    if (startsWith(k, L"window.")) return doWindowOp(in);
    if (k == L"app.close") return doAppClose(in);
    if (k == L"app.kill") return doAppKill(in);

    // ---- opening things
    if (k == L"uri.open") {
        if (!openUri(in.get(L"uri"))) return failR(L"I couldn't open that.");
        return okR(in.get(L"msg").empty() ? L"Opening it." : in.get(L"msg"));
    }
    if (k == L"builtin.open") {
        if (host().openBuiltin && host().openBuiltin(in.get(L"name"))) return okR(L"Opening " + in.get(L"name") + L".");
        return failR(L"I couldn't open " + in.get(L"name") + L".");
    }
    if (k == L"open.any") return doOpenAny(in);
    if (k == L"app.goto") {
        std::wstring uri = in.get(L"uri");
        const std::wstring app = in.get(L"name"), label = in.get(L"label");
        bool viaWeb = false;
        if (!schemeInstalled(uri) && !in.get(L"web").empty()) { uri = in.get(L"web"); viaWeb = true; }      // the app isn't installed: the same page on the website
        if (uri.empty() || !openUri(uri)) return failR(L"I couldn't open " + (label.empty() ? std::wstring(L"that") : label) + L".");
        std::wstring msg = L"Opening " + (label.empty() ? std::wstring(L"it") : label);
        if (!app.empty()) msg += viaWeb ? L" on the web (I couldn't find a " + app + L" app)." : L" in " + app + L".";
        else msg += L".";
        return okR(msg);
    }
    if (k == L"seq") return runSeq(in);
    if (k == L"file.find") return doFileFind(in);
    return failR(L"I understood that, but I can't do it yet (" + k + L").");
}


// "open spotify and go to my liked songs": the steps run one after another; a step that launched a program gets a moment to show its
// window before the next one needs it, and a step that fails stops the rest (and says what was and was not done).
inline Result runSeq(const Intent& in) {
    std::wstring done, last;
    const size_t n = in.steps.size();
    for (size_t i = 0; i < n; ++i) {
        const Intent& st = in.steps[i];
        const Result r = run(st);
        const bool ok = r.status == Status::Completed;
        remember(memory().pendingUser, st, r.message, ok);
        if (!ok) return failR((done.empty() ? std::wstring() : L"Did: " + done + L" But then: ") + r.message);
        done += (done.empty() ? L"" : L" ") + r.message;
        last = r.message;
        if (i + 1 < n && (st.kind == L"open.any" || st.kind == L"app.goto")) {
            const Intent& nx = in.steps[i + 1];
            const std::wstring who = st.get(L"name");
            if (!who.empty() && (startsWith(nx.kind, L"window.") || startsWith(nx.kind, L"keys."))) { waitForWindow(who, 8000); if (startsWith(nx.kind, L"keys.")) Sleep(500); }
            else Sleep(300);
        }
    }
    return okR(done);
}

// Nothing matched. A clear app/window name is opened; anything else gets an honest answer. There is no "search the web for whatever
// this was" guess any more (real knowledge questions are searched by the parser, which says so): that turned every misunderstood
// command into a Google tab.
inline std::wstring didntGetIt(const std::wstring& t) {
    const size_t words = wordsOf(t).size();
    if (words <= 2)
        return L"I'm not sure what \"" + t + L"\" means here. Try \"open Spotify\", \"volume 40\", \"press win + up\" or \"remind me to stretch in 10 minutes\", or say \"help\".";
    static const wchar_t* tries[] = {
        L"I couldn't work out what to do with that. Try saying it a different way, or say \"help\" for examples.",
        L"I didn't get that one. Tell me what you want done, for example \"maximize Discord\" or \"pause the music\".",
    };
    return tries[(size_t)randBetween(0, 1)];
}
inline Result fallback(const std::wstring& text) {
    const std::wstring t = trimStr(text);
    Result r;
    if (t.empty()) return failR(L"Type something and I'll try.");
    const size_t words = wordsOf(t).size();
    bool done = false;
    if (words <= 3) {
        const auto apps = installedApps();
        int score = 0;
        if (const AppEntry* a = findInstalledApp(t, apps, &score); a && score >= 80) {      // only a clear name match: never launch on a guess
            const auto running = windowsMatching(a->name, true);
            if (!running.empty()) { bringToFront(running.front().hwnd); r = okR(L"Brought " + a->name + L" to the front."); done = true; }
            else if (launchInstalledApp(*a)) { r = okR(L"Opening " + a->name + L"."); done = true; }
        }
        if (!done) {
            const auto ws = windowsMatching(t);
            if (!ws.empty() && squash(t).size() >= 4) { bringToFront(ws.front().hwnd); r = okR(L"Switched to " + ws.front().title + L"."); done = true; }
        }
    }
    if (!done) r = failR(didntGetIt(t));
    remember(memory().pendingUser.empty() ? t : memory().pendingUser, Intent(), r.message, false);
    return r;
}

// ---------------------------------------------------------------------------------------------------------------------
//  registration
// ---------------------------------------------------------------------------------------------------------------------
inline capability::Provider makeProvider() {
    capability::Provider p;
    p.id = L"assistant.command";
    p.risk = capability::Risk::Reversible;
    p.match = [](const std::wstring& raw, capability::Proposal& out) -> double {
        const Intent& it = parseCached(raw, nowLocal());
        if (!it) return 0.0;
        out.payload = encodeIntent(it);
        out.risk = isConsequential(it.kind) ? capability::Risk::Consequential : capability::Risk::Reversible;
        out.explanation = it.get(L"confirm").empty() ? L"Do that?" : it.get(L"confirm");
        return it.conf;
    };
    p.execute = [](const capability::Proposal& pr) -> Result {
        try {
            const Intent it = decodeIntent(pr.payload);
            const Result r = run(it);
            if (it.kind != L"seq") remember(memory().pendingUser, it, r.message, r.status == Status::Completed);     // so "it" / "again" / "undo" have something to refer to
            return r;
        }
        catch (...) { return failR(L"Something went wrong while doing that."); }
    };
    return p;
}

inline capability::Registry makeRegistry() {
    capability::Registry r = capability::Registry::withBuiltins();
    r.add(makeProvider());
    return r;
}

} // namespace assistant
