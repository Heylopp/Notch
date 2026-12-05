// standalone.cpp -- entry point of Reminders.exe: the same Reminders code that used to run inside Notch.exe, now its own
// process, so docks / the taskbar show "Reminders" with its own icon instead of grouping it under Notch.
// Notch.exe launches it (Apps tile, and silently at startup so due reminders still notify). Built by the same CMake project.
#include <windows.h>
#include <shellapi.h>
#include <ole2.h>
#include <algorithm>
namespace Gdiplus { using std::min; using std::max; }
#include <gdiplus.h>
#include <thread>

int  reminders_run(HINSTANCE hi);     // reminders/src/main.cpp
void reminders_show();

static const wchar_t* kMutex = L"Local\\RemindersAppMutex";
static const wchar_t* kShowEvt = L"Local\\RemindersShowEvt";

static bool HasArg(const wchar_t* want) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    bool f = false;
    for (int i = 1; i < argc; i++) if (_wcsicmp(argv[i], want) == 0) f = true;
    LocalFree(argv);
    return f;
}

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, LPWSTR, int) {
    const bool background = HasArg(L"--background");

    // one instance; a second launch (pinned icon, Notch's Apps tile) just asks the first one to open its window.
    // NULL DACL so an elevated Notch and a normal launcher can talk to each other.
    SECURITY_DESCRIPTOR sd; InitializeSecurityDescriptor(&sd, SECURITY_DESCRIPTOR_REVISION); SetSecurityDescriptorDacl(&sd, TRUE, nullptr, FALSE);
    SECURITY_ATTRIBUTES sa = { sizeof sa, &sd, FALSE };
    HANDLE mtx = CreateMutexW(&sa, TRUE, kMutex);
    if (!mtx || GetLastError() == ERROR_ALREADY_EXISTS) {
        if (!background) { HANDLE ev = OpenEventW(EVENT_MODIFY_STATE, FALSE, kShowEvt); if (ev) { SetEvent(ev); CloseHandle(ev); } }
        return 0;
    }
    HANDLE showEvt = CreateEventW(&sa, FALSE, FALSE, kShowEvt);

    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    Gdiplus::GdiplusStartupInput gsi; ULONG_PTR gtok = 0;
    Gdiplus::GdiplusStartup(&gtok, &gsi, nullptr);

    std::thread([showEvt, background] {
        if (!background) { Sleep(400); reminders_show(); }          // the window is created hidden by reminders_run
        while (showEvt && WaitForSingleObject(showEvt, INFINITE) == WAIT_OBJECT_0) reminders_show();
    }).detach();

    int ret = reminders_run(hInstance);                             // runs the message loop until Quit
    Gdiplus::GdiplusShutdown(gtok);
    return ret;
}
