// main.cpp -- single entry point for the combined Notch + Mission Control + Reminders exe.
//
// Notch (Overlay) runs on the main thread, exactly as before.
// Mission Control runs on its own thread (it owns its own window + message loop).
// "Mac-style windows" (Notch/WindowChrome.cpp) runs on its own thread too: traffic-light buttons + squircle corners on every window.
// Reminders is a separate Reminders.exe now; it is opened from the "Apps" tile in Notch's pull-down selector (Notch/Apps.cpp -> reminders_show()).
//
// Process-wide setup that either app needed is done once, here:
//   - admin elevation (Mission Control needs it)
//   - per-monitor-v2 DPI awareness (both)
//   - OleInitialize on the main thread (Notch drag/drop)
//   - GDI+ startup (Mission Control + Reminders) and Winsock startup (Mission Control)

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <ole2.h>
#include <winsock2.h>
#include <string>
#include <thread>
#include <algorithm>
namespace Gdiplus { using std::min; using std::max; }
#include <gdiplus.h>
#include "Overlay.h"   // Notch
#include "WindowChrome.h"   // "Mac-style windows" (Settings > General)

int missioncontrol_run(HINSTANCE hi);   // MissionControl/src/main.cpp
// Reminders is its own program now (Reminders.exe, built next to Notch.exe by the same CMake project) so the taskbar / docks
// show it as "Reminders" with its own icon. Notch just launches it, or asks the running copy to open its window.
static const wchar_t* kShowRemindersEvt = L"Local\\RemindersShowEvt";

static std::wstring RemindersExe() {
    wchar_t exe[MAX_PATH * 2] = {};
    GetModuleFileNameW(nullptr, exe, MAX_PATH * 2);
    std::wstring p = exe;
    size_t k = p.find_last_of(L"\\/");
    return (k == std::wstring::npos ? L"" : p.substr(0, k + 1)) + L"Reminders.exe";
}

void reminders_show() {                       // called by the Apps tile (Notch/Apps.cpp)
    HANDLE ev = OpenEventW(EVENT_MODIFY_STATE, FALSE, kShowRemindersEvt);
    if (ev) { SetEvent(ev); CloseHandle(ev); return; }              // already running: open its window
    std::wstring exe = RemindersExe();
    std::wstring dir = exe.substr(0, exe.find_last_of(L"\\/"));
    if ((INT_PTR)ShellExecuteW(nullptr, L"open", exe.c_str(), nullptr, dir.c_str(), SW_SHOWNORMAL) <= 32)
        MessageBoxW(nullptr, L"Reminders.exe was not found next to Notch.exe.", L"Notch", MB_ICONWARNING);
}
bool reminders_visible() {
    HWND h = FindWindowW(L"RemindersCloneWnd", nullptr);
    return h && IsWindowVisible(h) && !IsIconic(h);
}

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, LPWSTR, int) {
    // Mission Control needs admin: relaunch the whole combined exe elevated.
    if (!IsUserAnAdmin()) {
        int argc = 0;
        LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
        std::wstring args;
        for (int i = 1; i < argc; i++) args += (i > 1 ? L" \"" : L"\"") + std::wstring(argv[i]) + L"\"";
        wchar_t exe[MAX_PATH * 2];
        GetModuleFileNameW(nullptr, exe, MAX_PATH * 2);
        ShellExecuteW(nullptr, L"runas", exe, args.c_str(), nullptr, SW_SHOWNORMAL);
        return 0;
    }

    SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    Gdiplus::GdiplusStartupInput gsi; ULONG_PTR gtok = 0;
    Gdiplus::GdiplusStartup(&gtok, &gsi, nullptr);
    WSADATA wsa; WSAStartup(MAKEWORD(2, 2), &wsa);

    if (FAILED(OleInitialize(nullptr))) {
        MessageBoxW(nullptr,
                    L"OleInitialize failed -- drag and drop into the tray will not work.",
                    L"Notch Overlay", MB_ICONWARNING);
    }

    // Mission Control on its own thread.
    std::thread([hInstance] { missioncontrol_run(hInstance); }).detach();

    // "Mac-style windows" (traffic lights + squircle corners on every window) on its own thread: it owns its overlay
    // windows and its WinEvent hooks. Idle (no hooks, no timer) until switched on in Settings > General.
    std::thread([hInstance] { windowchrome_run(hInstance); }).detach();

    // Start Reminders.exe hidden in the background so due reminders still notify (it does nothing if already running).
    { std::wstring exe = RemindersExe();
      std::wstring dir = exe.substr(0, exe.find_last_of(L"\\/"));
      ShellExecuteW(nullptr, L"open", exe.c_str(), L"--background", dir.c_str(), SW_HIDE); }

    // Notch on the main thread.
    Overlay overlay;
    int ret = 1;
    if (overlay.create(hInstance)) {
        ret = overlay.run();
    } else {
        MessageBoxW(nullptr, L"Failed to create the overlay window.",
                    L"Notch Overlay", MB_ICONERROR);
    }

    windowchrome_shutdown();   // every window gets its own corners and buttons back before we go
    OleUninitialize();
    return ret;
}
