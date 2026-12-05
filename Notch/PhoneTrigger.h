#pragma once
// PhoneTrigger.h -- tiny built-in web listener so a phone shortcut can run
// "close blinds" (exactly what typing it into the notch does).
//
//   http://<PC-IP>:PHONE_PORT/?token=...        page with one big button
//   http://<PC-IP>:PHONE_PORT/close?token=...   closes the blinds right away
//                                               (GET or POST; use this one for a
//                                               one-tap home-screen shortcut)
//   http://<PC-IP>:PHONE_PORT/open?token=...    wakes the screens / retracts the blinds
//   http://<PC-IP>:PHONE_PORT/status?token=...  {"closed":true|false}  (used by Homebridge)
//
// The listener thread never touches overlay state. It only posts
// WM_PHONE_CLOSE_BLINDS to the overlay window, whose wndProc then calls
// startBlinds() on the UI thread.

#include <winsock2.h>
#include <windows.h>
#include <atomic>
#include <thread>

// ---- settings --------------------------------------------------------
constexpr int         PHONE_PORT  = 5055;
// Letters and digits only (it goes straight into a URL). Set your own secret by creating
// Notch/PhoneToken.local.h (git-ignored) containing:
//     constexpr const char* PHONE_TOKEN = "yourOwnRandomLettersAndDigits";
#if __has_include("PhoneToken.local.h")
#include "PhoneToken.local.h"
#else
constexpr const char* PHONE_TOKEN = "CHANGE_ME_see_PhoneTrigger_h";   // default placeholder: set your own
#endif
// ----------------------------------------------------------------------

constexpr UINT WM_PHONE_CLOSE_BLINDS = WM_APP + 41;
constexpr UINT WM_PHONE_OPEN_BLINDS  = WM_APP + 42;

class PhoneTrigger {
public:
    ~PhoneTrigger() { stop(); }
    bool start(HWND target);   // false if the port is taken; the app runs fine without it
    void stop();
    void setBlindsClosed(bool c);   // called by Overlay every tick

private:
    void threadMain();

    HWND target_ = nullptr;
    std::thread thread_;
    std::atomic<bool> running_{false};
    SOCKET listen_ = INVALID_SOCKET;
};
