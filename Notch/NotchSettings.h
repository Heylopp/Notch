#pragma once
// NotchSettings.h -- the little persisted switches the Settings popup (tile 0) controls.
// Stored in %LOCALAPPDATA%\NotchOverlay\settings.ini. Header-only, plain Win32, so both Notch and Mission Control
// (which share one exe) can include it.
#include <windows.h>
#include <string>

namespace notchsettings {

inline std::wstring iniPath() {
    wchar_t buf[MAX_PATH * 2];
    const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH * 2);
    std::wstring dir = (n > 0 && n < MAX_PATH * 2) ? std::wstring(buf) : std::wstring(L".");
    dir += L"\\NotchOverlay";
    CreateDirectoryW(dir.c_str(), nullptr);             // fine if it already exists
    return dir + L"\\settings.ini";
}

// [missioncontrol] enabled=1|0   (default: on)
inline bool loadMissionControlEnabled() {
    return GetPrivateProfileIntW(L"missioncontrol", L"enabled", 1, iniPath().c_str()) != 0;
}
inline void saveMissionControlEnabled(bool on) {
    WritePrivateProfileStringW(L"missioncontrol", L"enabled", on ? L"1" : L"0", iniPath().c_str());
}

// [missioncontrol] hotkey_mods=<MOD_* bits>  hotkey_vk=<virtual-key code>   (default: Alt+R)
// A hotkey must have at least one modifier; anything else falls back to the default.
constexpr UINT MC_DEFAULT_MODS = MOD_ALT;
constexpr UINT MC_DEFAULT_VK   = 'R';
inline void loadMissionControlHotkey(UINT& mods, UINT& vk) {
    const std::wstring ini = iniPath();
    mods = (UINT)GetPrivateProfileIntW(L"missioncontrol", L"hotkey_mods", (int)MC_DEFAULT_MODS, ini.c_str());
    vk   = (UINT)GetPrivateProfileIntW(L"missioncontrol", L"hotkey_vk",   (int)MC_DEFAULT_VK,   ini.c_str());
    if ((mods & (MOD_ALT | MOD_CONTROL | MOD_SHIFT | MOD_WIN)) == 0 || vk == 0 || vk > 0xFE) { mods = MC_DEFAULT_MODS; vk = MC_DEFAULT_VK; }
}
inline void saveMissionControlHotkey(UINT mods, UINT vk) {
    const std::wstring ini = iniPath();
    WritePrivateProfileStringW(L"missioncontrol", L"hotkey_mods", std::to_wstring(mods).c_str(), ini.c_str());
    WritePrivateProfileStringW(L"missioncontrol", L"hotkey_vk",   std::to_wstring(vk).c_str(),   ini.c_str());
}

// [general] mac_windows=1|0 (master, default OFF)  mac_buttons=1|0 (default on)  mac_squircle=1|0 (default on)
// The "Mac-style windows" skin (WindowChrome.cpp): traffic-light buttons + squircle corners on every window.
inline bool loadGeneralFlag(const wchar_t* key, bool def) {
    return GetPrivateProfileIntW(L"general", key, def ? 1 : 0, iniPath().c_str()) != 0;
}
inline void saveGeneralFlag(const wchar_t* key, bool on) {
    WritePrivateProfileStringW(L"general", key, on ? L"1" : L"0", iniPath().c_str());
}

// [handoff] pinch=1|0 (default on): the whole screen pinches in when an iPhone hands its music over by AirPlay (Settings > Handoff)
inline bool loadHandoffPinch() { return GetPrivateProfileIntW(L"handoff", L"pinch", 1, iniPath().c_str()) != 0; }
inline void saveHandoffPinch(bool on) { WritePrivateProfileStringW(L"handoff", L"pinch", on ? L"1" : L"0", iniPath().c_str()); }


// ---- Notch look (settings.ini) ----------------------------------------------------------------------------------------------
// [notch] width_pct=70..130 (default 100): every notch width is scaled by this much
//         shape=0|1 (default 0): 0 = notch fused to the top edge, 1 = floating Dynamic-Island pill
inline int loadNotchWidthPct() {
    int v = GetPrivateProfileIntW(L"notch", L"width_pct", 100, iniPath().c_str());
    return v < 70 ? 70 : (v > 130 ? 130 : v);
}
inline void saveNotchWidthPct(int v) {
    v = v < 70 ? 70 : (v > 130 ? 130 : v);
    WritePrivateProfileStringW(L"notch", L"width_pct", std::to_wstring(v).c_str(), iniPath().c_str());
}
inline bool loadNotchIsland() { return GetPrivateProfileIntW(L"notch", L"shape", 0, iniPath().c_str()) != 0; }
inline void saveNotchIsland(bool on) { WritePrivateProfileStringW(L"notch", L"shape", on ? L"1" : L"0", iniPath().c_str()); }

// ---- Developer mode (Settings > General > Developer mode, which unlocks Settings > Developer) -----------------------------------
// [developer] enabled=1|0 (default OFF)
// [claude]    enabled=1|0 (default off)   the Claude backend answers what the local assistant doesn't understand
//             linked=1|0                  a claude.ai account has been signed in to in the hidden browser (ClaudeBackend.cpp)
//             remember=1|0 (default on)   keep one claude.ai conversation going instead of a fresh chat per request
inline bool loadDeveloperMode() { return GetPrivateProfileIntW(L"developer", L"enabled", 0, iniPath().c_str()) != 0; }
inline void saveDeveloperMode(bool on) { WritePrivateProfileStringW(L"developer", L"enabled", on ? L"1" : L"0", iniPath().c_str()); }
inline bool loadClaudeEnabled() { return GetPrivateProfileIntW(L"claude", L"enabled", 0, iniPath().c_str()) != 0; }
inline void saveClaudeEnabled(bool on) { WritePrivateProfileStringW(L"claude", L"enabled", on ? L"1" : L"0", iniPath().c_str()); }
inline bool loadClaudeLinked() { return GetPrivateProfileIntW(L"claude", L"linked", 0, iniPath().c_str()) != 0; }
inline void saveClaudeLinked(bool on) { WritePrivateProfileStringW(L"claude", L"linked", on ? L"1" : L"0", iniPath().c_str()); }
inline bool loadClaudeRemember() { return GetPrivateProfileIntW(L"claude", L"remember", 1, iniPath().c_str()) != 0; }
inline void saveClaudeRemember(bool on) { WritePrivateProfileStringW(L"claude", L"remember", on ? L"1" : L"0", iniPath().c_str()); }
// The hidden browser's own data folder: its cookies are the "linked account". Deleting the folder = unlinking.
inline std::wstring claudeProfileDir() {
    std::wstring ini = iniPath();                       // ...\NotchOverlay\settings.ini
    const size_t cut = ini.find_last_of(L"\\/");
    return (cut == std::wstring::npos ? std::wstring(L".") : ini.substr(0, cut)) + L"\\claude-profile";
}

// "Ctrl + Shift + Tab" -- the text shown in the Settings popup and the tray menu.
inline std::wstring keyName(UINT vk) {
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) return std::wstring(1, (wchar_t)vk);
    if (vk >= VK_F1 && vk <= VK_F24) return L"F" + std::to_wstring(vk - VK_F1 + 1);
    switch (vk) {
        case VK_SPACE: return L"Space";      case VK_TAB: return L"Tab";          case VK_RETURN: return L"Enter";
        case VK_BACK: return L"Backspace";   case VK_DELETE: return L"Delete";   case VK_INSERT: return L"Insert";
        case VK_HOME: return L"Home";        case VK_END: return L"End";          case VK_PRIOR: return L"Page Up";
        case VK_NEXT: return L"Page Down";   case VK_LEFT: return L"Left";       case VK_RIGHT: return L"Right";
        case VK_UP: return L"Up";            case VK_DOWN: return L"Down";        case VK_SNAPSHOT: return L"Print Screen";
        default: break;
    }
    const UINT sc = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
    const bool ext = (vk == VK_DIVIDE || vk == VK_NUMLOCK || vk == VK_RCONTROL || vk == VK_RMENU);
    wchar_t buf[40] = {};
    if (sc && GetKeyNameTextW((LONG)((sc << 16) | (ext ? (1u << 24) : 0u)), buf, 40) > 0) return buf;
    return L"Key " + std::to_wstring(vk);
}
inline std::wstring hotkeyText(UINT mods, UINT vk) {
    std::wstring s;
    if (mods & MOD_CONTROL) s += L"Ctrl + ";
    if (mods & MOD_ALT)     s += L"Alt + ";
    if (mods & MOD_SHIFT)   s += L"Shift + ";
    if (mods & MOD_WIN)     s += L"Win + ";
    return s + keyName(vk);
}

// ---- Tray -----------------------------------------------------------------------------------------------------------------
// [tray] hotkey_enabled=1|0  hotkey_mods=<MOD_* bits>  hotkey_vk=<virtual-key>   (default: Alt+T) -- opens / closes the tray.
// (The tray's folder lives in tray.ini, written by Tray::setDir.)
constexpr UINT TRAY_DEFAULT_MODS = MOD_ALT;
constexpr UINT TRAY_DEFAULT_VK   = 'T';
inline bool loadTrayHotkeyEnabled() { return GetPrivateProfileIntW(L"tray", L"hotkey_enabled", 1, iniPath().c_str()) != 0; }
inline void saveTrayHotkeyEnabled(bool on) { WritePrivateProfileStringW(L"tray", L"hotkey_enabled", on ? L"1" : L"0", iniPath().c_str()); }
inline void loadTrayHotkey(UINT& mods, UINT& vk) {
    const std::wstring ini = iniPath();
    mods = (UINT)GetPrivateProfileIntW(L"tray", L"hotkey_mods", (int)TRAY_DEFAULT_MODS, ini.c_str());
    vk   = (UINT)GetPrivateProfileIntW(L"tray", L"hotkey_vk",   (int)TRAY_DEFAULT_VK,   ini.c_str());
    if ((mods & (MOD_ALT | MOD_CONTROL | MOD_SHIFT | MOD_WIN)) == 0 || vk == 0 || vk > 0xFE) { mods = TRAY_DEFAULT_MODS; vk = TRAY_DEFAULT_VK; }
}
inline void saveTrayHotkey(UINT mods, UINT vk) {
    const std::wstring ini = iniPath();
    WritePrivateProfileStringW(L"tray", L"hotkey_mods", std::to_wstring(mods).c_str(), ini.c_str());
    WritePrivateProfileStringW(L"tray", L"hotkey_vk",   std::to_wstring(vk).c_str(),   ini.c_str());
}

// ---- Tray sharing (TraySync.h) ---------------------------------------------------------------------------------------------
// [share] enabled=1|0  code=<6 digits>           this PC shares its tray (the code is what other PCs must type)
// [connect] active=1|0  host=<address>  code=<code>   this PC uses another PC's tray (reconnects at start while active=1)
inline bool loadShareEnabled() { return GetPrivateProfileIntW(L"share", L"enabled", 0, iniPath().c_str()) != 0; }
inline void saveShareEnabled(bool on) { WritePrivateProfileStringW(L"share", L"enabled", on ? L"1" : L"0", iniPath().c_str()); }
inline std::wstring loadShareCode() {
    wchar_t b[32] = {};
    GetPrivateProfileStringW(L"share", L"code", L"", b, 32, iniPath().c_str());
    return b;
}
inline void saveShareCode(const std::wstring& c) { WritePrivateProfileStringW(L"share", L"code", c.c_str(), iniPath().c_str()); }
inline bool loadConnectActive() { return GetPrivateProfileIntW(L"connect", L"active", 0, iniPath().c_str()) != 0; }
inline void saveConnectActive(bool on) { WritePrivateProfileStringW(L"connect", L"active", on ? L"1" : L"0", iniPath().c_str()); }
inline std::wstring loadConnectHost() {
    wchar_t b[128] = {};
    GetPrivateProfileStringW(L"connect", L"host", L"", b, 128, iniPath().c_str());
    return b;
}
inline std::wstring loadConnectCode() {
    wchar_t b[32] = {};
    GetPrivateProfileStringW(L"connect", L"code", L"", b, 32, iniPath().c_str());
    return b;
}
inline void saveConnect(const std::wstring& host, const std::wstring& code) {
    const std::wstring ini = iniPath();
    WritePrivateProfileStringW(L"connect", L"host", host.c_str(), ini.c_str());
    WritePrivateProfileStringW(L"connect", L"code", code.c_str(), ini.c_str());
}

} // namespace notchsettings
