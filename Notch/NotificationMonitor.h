#pragma once
// NotificationMonitor.h -- finds new Windows toast notifications (Discord, WhatsApp, Brave,
// system ... any app) and turns them into NotifEvents for the notch to show.
//
// HOW IT WORKS (and why): Windows keeps every toast it shows in the notification database,
// %LOCALAPPDATA%\Microsoft\Windows\Notifications\wpndatabase.db (the store behind Action
// Center): the app's id, and the full toast XML, including the sender's picture. Reading it
// needs no packaging, no permission prompt, and works for every app the same way. (The
// official UserNotificationListener API is not used: it is unreliable for unpackaged apps
// and cannot tell us the avatar image at all.) A background thread copies the database
// (the OS keeps it open), reads the newest rows, and any row it has not seen before becomes an event.
//
// The database is an undocumented internal format; if a future Windows version changes it
// this feature stops finding notifications but nothing else is affected. Problems are written
// to %TEMP%\notch_notif.log.

#include <windows.h>
#include <atomic>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include "ImageData.h"

struct NotifEvent {
    uint64_t rowId = 0;
    std::wstring title;            // sender / heading
    std::wstring body;             // message, one line
    std::wstring appName;          // "Discord" (may be empty)
    std::wstring aumid;            // app id, validated, or empty
    std::string launchUri;         // safe protocol URI from the toast, or empty
    std::wstring launchArgs;       // the toast's raw `launch` string (handed to packaged apps as launch arguments)
    std::shared_ptr<const ImageData> avatar;   // sender picture, may be null
    std::shared_ptr<const ImageData> appIcon;  // the app's own icon, may be null
    double receivedAt = 0.0;       // steady-clock seconds (now_seconds())
};

// The icon of the app behind an AppUserModelID as reported by the media session: a Start-menu / Store AUMID
// (resolved through shell:AppsFolder), or a classic "Spotify.exe" / "chrome.exe" id (resolved through the
// running process of that name). Null if nothing resolves. Needs COM on the calling thread; a few ms, so
// call it once per app and cache the result.
std::shared_ptr<const ImageData> loadAppIconForAppId(const std::wstring& appId);

class NotificationMonitor {
public:
    bool start();
    void stop();
    bool pop(NotifEvent& out);                  // next unseen notification, if any
    // What a click on a notification does, best effort, in this order:
    //   1. bring the app's existing window to the front (we just received the click, so Windows lets us),
    //   2. open the toast's protocol link (e.g. discord://...) -- the only way to land in a specific chat,
    //   3. packaged (Store) apps: launch-activate them with the toast's launch string,
    //   4. otherwise launch shell:AppsFolder\<AUMID> (covers apps that were closed to the tray).
    // Safe to call from the UI thread; anything that can block runs on a worker thread.
    static void activate(const NotifEvent& ev);
    // Does this top-level window belong to the app called `appName` (by exe name, or by title for UWP frames)?
    static bool windowBelongsTo(HWND w, const std::wstring& appName);
    // Raises that app's main window if it has one on screen. False when there is none.
    static bool focusApp(const std::wstring& appName);

private:
    void threadMain();

    std::atomic<bool> running_{false};
    std::thread thread_;
    std::mutex mutex_;
    std::deque<NotifEvent> queue_;
};
