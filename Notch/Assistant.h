#pragma once
// Assistant.h -- the language layer of Notch's "talk to your computer" assistant. Portable C++ (no Windows headers),
// so the whole understanding step is unit-tested off-Windows by test_assistant.cpp.
//
//   parse(text, now)  ->  Intent { kind, args, confidence }
//
// An Intent is a small, structured request ("reminder.add", "volume.set", "file.find", "uri.open" ...). It never contains
// a command line. AssistantActions.h turns an Intent into one narrow Windows operation and Capability.h gates the risky
// ones behind confirmation. When no rule matches, an optional planner hook (a local language model, see setPlanner())
// may propose an Intent in the same format; it passes through exactly the same gate.

#include "AssistantCalc.h"
#include "AssistantTime.h"

#include <chrono>
#include <cwctype>
#include <deque>
#include <functional>
#include <map>
#include <random>
#include <initializer_list>
#include <regex>
#include <tuple>

namespace assistant {

// ---------------------------------------------------------------------------------------------------------------------
//  Intent
// ---------------------------------------------------------------------------------------------------------------------
struct Intent {
    std::wstring kind;                           // empty = nothing understood
    std::map<std::wstring, std::wstring> a;      // arguments
    double conf = 0.9;
    std::vector<Intent> steps;                   // kind == "seq": several things to do, one after another
    std::wstring get(const std::wstring& k, const std::wstring& def = L"") const { auto it = a.find(k); return it == a.end() ? def : it->second; }
    bool has(const std::wstring& k) const { return a.find(k) != a.end(); }
    long long num(const std::wstring& k, long long def = 0) const { auto it = a.find(k); return it == a.end() ? def : std::wcstoll(it->second.c_str(), nullptr, 10); }
    explicit operator bool() const { return !kind.empty(); }
};

inline Intent mk(const wchar_t* kind, double conf = 0.9) { Intent i; i.kind = kind; i.conf = conf; return i; }
inline Intent say(const std::wstring& msg, double conf = 0.95) { Intent i = mk(L"say", conf); i.a[L"msg"] = msg; return i; }

// Serialised into capability::Proposal::payload.
inline std::wstring encodeIntent(const Intent& i);
inline std::wstring escSep(std::wstring s) { for (auto& c : s) { if (c == L'\x1f') c = L'\x03'; else if (c == L'\x1e') c = L'\x04'; } return s; }
inline std::wstring unescSep(std::wstring s) { for (auto& c : s) { if (c == L'\x03') c = L'\x1f'; else if (c == L'\x04') c = L'\x1e'; } return s; }
inline std::wstring encodeIntent(const Intent& i) {
    std::wstring s = i.kind;
    for (const auto& kv : i.a) { s += L'\x1f'; s += kv.first; s += L'\x1e'; s += kv.second; }
    for (const auto& st : i.steps) { s += L'\x1f'; s += L"step"; s += L'\x1e'; s += escSep(encodeIntent(st)); }
    return s;
}
inline Intent decodeIntent(const std::wstring& s) {
    Intent i;
    size_t p = s.find(L'\x1f');
    i.kind = s.substr(0, p);
    while (p != std::wstring::npos) {
        const size_t next = s.find(L'\x1f', p + 1);
        const std::wstring item = s.substr(p + 1, next == std::wstring::npos ? std::wstring::npos : next - p - 1);
        const size_t sep = item.find(L'\x1e');
        if (sep != std::wstring::npos) {
            const std::wstring key = item.substr(0, sep), val = item.substr(sep + 1);
            if (key == L"step") i.steps.push_back(decodeIntent(unescSep(val)));
            else i.a[key] = val;
        }
        p = next;
    }
    return i;
}

// Kinds that change something hard to undo are Consequential: the registry will not run them without a "yes".
inline bool isConsequential(const std::wstring& kind) {
    return kind == L"power.shutdown" || kind == L"power.restart" || kind == L"power.signout" || kind == L"recyclebin.empty" || kind == L"app.kill";
}

// ---------------------------------------------------------------------------------------------------------------------
//  pluggable planner (optional local language model). Return true and fill `out` to propose an Intent.
// ---------------------------------------------------------------------------------------------------------------------
using PlannerFn = std::function<bool(const std::wstring& text, const LocalTime& now, Intent& out)>;
inline PlannerFn& plannerHook() { static PlannerFn f; return f; }
inline void setPlanner(PlannerFn f) { plannerHook() = std::move(f); }

// ---------------------------------------------------------------------------------------------------------------------
//  text preparation
// ---------------------------------------------------------------------------------------------------------------------
struct Text {
    std::wstring o, l;      // original (user's casing) and lowercase; always the same length
    bool question = false;
};

inline bool stripPrefix(Text& t, const std::wstring& p) {
    if (t.l.size() < p.size() || t.l.compare(0, p.size(), p) != 0) return false;
    if (t.l.size() > p.size()) {
        const wchar_t c = t.l[p.size()];
        if (c != L' ' && c != L',' && c != L':') return false;
    }
    size_t cut = p.size();
    while (cut < t.l.size() && (t.l[cut] == L' ' || t.l[cut] == L',' || t.l[cut] == L':')) ++cut;
    if (cut >= t.l.size()) return false;   // never strip down to nothing
    t.o.erase(0, cut); t.l.erase(0, cut);
    return true;
}
inline bool stripSuffix(Text& t, const std::wstring& p) {
    if (t.l.size() <= p.size() || !endsWith(t.l, p)) return false;
    if (t.l[t.l.size() - p.size() - 1] != L' ' && t.l[t.l.size() - p.size() - 1] != L',') return false;
    size_t cut = t.l.size() - p.size();
    while (cut > 0 && (t.l[cut - 1] == L' ' || t.l[cut - 1] == L',')) --cut;
    t.o.resize(cut); t.l.resize(cut);
    return true;
}

inline Text prepare(const std::wstring& raw) {
    Text t;
    std::wstring s = collapseSpaces(raw);
    if (s.size() > 300) s.resize(300);
    t.question = !s.empty() && s.back() == L'?';
    while (!s.empty() && (s.back() == L'.' || s.back() == L'!' || s.back() == L'?' || s.back() == L',' || s.back() == L';' || s.back() == L' ')) s.pop_back();
    for (auto& c : s) if (c == L'\u2019' || c == L'\u2018') c = L'\'';      // curly apostrophes
    t.o = s;
    t.l = lowerStr(s);
    static const wchar_t* lead[] = { L"hey notch", L"ok notch", L"okay notch", L"hi notch", L"hello notch", L"yo notch", L"notch", L"hey siri", L"ok google",
        L"hey google", L"hey assistant", L"can you please", L"could you please", L"would you please", L"will you please", L"can you", L"could you", L"would you", L"will you",
        L"can u", L"could u", L"i want you to", L"i would like you to", L"i'd like you to", L"i want to", L"i would like to", L"i'd like to", L"i wanna", L"i need you to",
        L"go ahead and", L"please", L"pls", L"plz", L"kindly", L"just", L"lets", L"let's", L"hey", L"yo", L"ok", L"okay", L"can u please", L"could u please", L"uh", L"um", L"also" };
    for (int pass = 0; pass < 3; ++pass) {
        bool any = false;
        for (const wchar_t* p : lead) if (stripPrefix(t, p)) { any = true; break; }
        if (!any) break;
    }
    static const wchar_t* tail[] = { L"please", L"pls", L"plz", L"for me", L"thanks", L"thank you", L"thx", L"right now", L"real quick", L"quickly", L"asap", L"now" };
    // words that only address someone or add colour: "mf maximize discord", "pause bro", "bit more mate"
    static const wchar_t* voc[] = { L"mf", L"bro", L"bruh", L"bruv", L"dude", L"mate", L"fam", L"bud", L"buddy", L"man", L"lol", L"lmao", L"mf'er" };
    for (int pass = 0; pass < 4; ++pass) {
        bool any = false;
        for (const wchar_t* p : tail) if (!(std::wstring(p) == L"now" && startsWith(t.l, L"now ")) && stripSuffix(t, p)) { any = true; break; }
        if (!any) {
            const size_t sp = t.l.find_last_of(L' ');
            const std::wstring prev = sp == std::wstring::npos ? std::wstring() : t.l.substr(0, sp);
            const std::wstring pw = prev.empty() ? std::wstring() : prev.substr(prev.find_last_of(L' ') == std::wstring::npos ? 0 : prev.find_last_of(L' ') + 1);
            const bool objectOfSomething = pw == L"my" || pw == L"your" || pw == L"the" || pw == L"a" || pw == L"to" || pw == L"for" || pw == L"with" || pw == L"our" || pw == L"his" || pw == L"her" || pw == L"their" || pw == L"of" || pw == L"and" || pw == L"call" || pw == L"text";
            if (!objectOfSomething) for (const wchar_t* v : voc) if (stripSuffix(t, v)) { any = true; break; }
        }
        if (!any) for (const wchar_t* v : voc) if (std::wstring(v) != L"man" && std::wstring(v) != L"lol" && std::wstring(v) != L"lmao" && stripPrefix(t, v)) { any = true; break; }
        if (!any) break;
    }
    return t;
}

// ---------------------------------------------------------------------------------------------------------------------
//  tolerant spelling: second chance for the command words only ("opn spotify", "remnd me", "tomorow")
// ---------------------------------------------------------------------------------------------------------------------
inline int editDistance(const std::wstring& a, const std::wstring& b) {   // optimal string alignment
    const size_t n = a.size(), m = b.size();
    std::vector<std::vector<int>> d(n + 1, std::vector<int>(m + 1));
    for (size_t i = 0; i <= n; ++i) d[i][0] = (int)i;
    for (size_t j = 0; j <= m; ++j) d[0][j] = (int)j;
    for (size_t i = 1; i <= n; ++i)
        for (size_t j = 1; j <= m; ++j) {
            int c = a[i - 1] == b[j - 1] ? 0 : 1;
            d[i][j] = std::min({ d[i - 1][j] + 1, d[i][j - 1] + 1, d[i - 1][j - 1] + c });
            if (i > 1 && j > 1 && a[i - 1] == b[j - 2] && a[i - 2] == b[j - 1]) d[i][j] = std::min(d[i][j], d[i - 2][j - 2] + 1);
        }
    return d[n][m];
}
inline Text fixTypos(const Text& in) {
    static const wchar_t* verbs[] = { L"open", L"launch", L"play", L"pause", L"resume", L"remind", L"search", L"google", L"find", L"show", L"mute", L"unmute", L"volume",
        L"lock", L"restart", L"reboot", L"shutdown", L"screenshot", L"translate", L"convert", L"calculate", L"timer", L"alarm", L"minimize", L"maximize", L"close",
        L"copy", L"flip", L"roll", L"weather", L"directions", L"navigate", L"switch", L"brightness", L"battery", L"skip", L"next", L"previous", L"louder", L"quieter" };
    static const wchar_t* words[] = { L"minutes", L"minute", L"hours", L"tomorrow", L"tonight", L"reminder", L"reminders", L"volume", L"brightness", L"screenshot", L"clipboard",
        L"battery", L"settings", L"downloads", L"documents", L"desktop", L"music", L"timer", L"alarm", L"morning", L"evening", L"afternoon", L"friday", L"saturday",
        L"sunday", L"monday", L"tuesday", L"wednesday", L"thursday" };
    Text out = in;
    size_t i = 0, idx = 0;
    std::vector<std::tuple<size_t, size_t, std::wstring>> repl;
    while (i < in.l.size()) {
        while (i < in.l.size() && in.l[i] == L' ') ++i;
        size_t b = i;
        while (i < in.l.size() && in.l[i] != L' ') ++i;
        if (i == b) break;
        const std::wstring w = in.l.substr(b, i - b);
        bool alpha = w.size() >= (idx == 0 ? 3u : 4u);
        for (wchar_t c : w) if (!std::iswalpha((wint_t)c)) alpha = false;
        if (alpha) {
            const wchar_t* best = nullptr; int bestD = 99; bool tie = false;
            auto consider = [&](const wchar_t* cand) {
                const int d = editDistance(w, cand);
                if (d == 0) { bestD = 0; best = nullptr; tie = true; return; }
                if (bestD == 0) return;
                const int lim = w.size() >= 8 ? 2 : 1;
                if (d <= lim) { if (d < bestD) { bestD = d; best = cand; tie = false; } else if (d == bestD) tie = true; }
            };
            if (idx == 0) for (const wchar_t* v : verbs) consider(v);
            if (bestD != 0 && (idx > 0 || !best)) for (const wchar_t* v : words) if (w.size() >= 5) consider(v);
            if (bestD != 0 && best && !tie) repl.emplace_back(b, i - b, best);
        }
        ++idx;
    }
    for (size_t k = repl.size(); k-- > 0;) {
        const auto& [b, len, r] = repl[k];
        out.l.replace(b, len, r);
        out.o.replace(b, len, r);
    }
    return out;
}

// ---------------------------------------------------------------------------------------------------------------------
//  URLs
// ---------------------------------------------------------------------------------------------------------------------
inline std::wstring urlEncode(const std::wstring& s) {
    std::string utf8;
    for (size_t i = 0; i < s.size(); ++i) {
        unsigned long c = (unsigned long)s[i];
        if (sizeof(wchar_t) == 2 && c >= 0xD800 && c <= 0xDBFF && i + 1 < s.size()) {
            const unsigned long lo = (unsigned long)s[i + 1];
            c = 0x10000 + ((c - 0xD800) << 10) + (lo - 0xDC00);
            ++i;
        }
        if (c < 0x80) utf8 += (char)c;
        else if (c < 0x800) { utf8 += (char)(0xC0 | (c >> 6)); utf8 += (char)(0x80 | (c & 0x3F)); }
        else if (c < 0x10000) { utf8 += (char)(0xE0 | (c >> 12)); utf8 += (char)(0x80 | ((c >> 6) & 0x3F)); utf8 += (char)(0x80 | (c & 0x3F)); }
        else { utf8 += (char)(0xF0 | (c >> 18)); utf8 += (char)(0x80 | ((c >> 12) & 0x3F)); utf8 += (char)(0x80 | ((c >> 6) & 0x3F)); utf8 += (char)(0x80 | (c & 0x3F)); }
    }
    std::wstring out;
    for (unsigned char ch : utf8) {
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' || ch == '.' || ch == '~') out += (wchar_t)ch;
        else if (ch == ' ') out += L'+';
        else { wchar_t b[8]; std::swprintf(b, 8, L"%%%02X", ch); out += b; }
    }
    return out;
}

// "github.com", "https://x.org/a?b=1", "www.nytimes.com/section" -> https URL ; "" when it is not a web address
inline std::wstring asWebAddress(const std::wstring& s) {
    std::wstring l = lowerStr(trimStr(s));
    if (l.size() < 4 || l.size() > 300 || l.find(L' ') != std::wstring::npos) return L"";
    for (wchar_t c : l) if (c < 33 || c == L'"' || c == L'<' || c == L'>' || c == L'\\' || c == L'^' || c == L'`' || c == L'{' || c == L'|' || c == L'}') return L"";
    std::wstring rest = l;
    bool hadScheme = false;
    if (startsWith(rest, L"https://")) { rest = rest.substr(8); hadScheme = true; }
    else if (startsWith(rest, L"http://")) { rest = rest.substr(7); hadScheme = true; }
    size_t hostEnd = rest.find_first_of(L"/?#:");
    std::wstring host = rest.substr(0, hostEnd);
    if (host.empty()) return L"";
    const size_t dot = host.rfind(L'.');
    if (dot == std::wstring::npos || dot == 0 || dot + 1 >= host.size()) return L"";
    const std::wstring tld = host.substr(dot + 1);
    static const wchar_t* tlds[] = { L"com", L"net", L"org", L"io", L"co", L"ai", L"dev", L"app", L"gov", L"edu", L"info", L"me", L"tv", L"gg", L"xyz", L"us", L"uk", L"de",
        L"fr", L"il", L"ru", L"jp", L"cn", L"in", L"br", L"ca", L"au", L"nl", L"es", L"it", L"ch", L"se", L"no", L"pl", L"eu", L"biz", L"online", L"site", L"tech", L"cloud", L"fm", L"ly", L"to", L"so", L"sh", L"cc" };
    bool ok = hadScheme;
    for (const wchar_t* t : tlds) if (tld == t) ok = true;
    if (!ok) return L"";
    for (wchar_t c : host) if (!(std::iswalnum((wint_t)c) || c == L'-' || c == L'.')) return L"";
    return (hadScheme ? L"" : L"https://") + trimStr(s);
}

// ---------------------------------------------------------------------------------------------------------------------
//  tables: websites, special places, settings pages, languages
// ---------------------------------------------------------------------------------------------------------------------
struct SiteDef { const wchar_t* names; const wchar_t* url; bool appFirst; };
inline const std::vector<SiteDef>& siteTable() {
    static const std::vector<SiteDef> t = {
        { L"youtube|yt", L"https://www.youtube.com", false }, { L"google", L"https://www.google.com", false }, { L"gmail|google mail", L"https://mail.google.com", false },
        { L"google maps|maps", L"https://www.google.com/maps", false }, { L"google drive|drive", L"https://drive.google.com", false },
        { L"google docs|docs", L"https://docs.google.com", false }, { L"google sheets|sheets", L"https://sheets.google.com", false },
        { L"google slides|slides", L"https://slides.google.com", false }, { L"google calendar|calendar", L"https://calendar.google.com", false },
        { L"google photos", L"https://photos.google.com", false }, { L"github|git hub", L"https://github.com", false }, { L"gitlab", L"https://gitlab.com", false },
        { L"reddit", L"https://www.reddit.com", false }, { L"twitter|x|x.com", L"https://x.com", false }, { L"facebook|fb", L"https://www.facebook.com", false },
        { L"instagram|insta", L"https://www.instagram.com", false }, { L"linkedin", L"https://www.linkedin.com", false }, { L"tiktok", L"https://www.tiktok.com", false },
        { L"netflix", L"https://www.netflix.com", false }, { L"amazon", L"https://www.amazon.com", false }, { L"ebay", L"https://www.ebay.com", false },
        { L"wikipedia|wiki", L"https://www.wikipedia.org", false }, { L"chatgpt|chat gpt", L"https://chatgpt.com", true }, { L"claude|claude ai|claude.ai|claude desktop", L"https://claude.ai", true },
        { L"gemini", L"https://gemini.google.com", false }, { L"bing", L"https://www.bing.com", false }, { L"duckduckgo|duck duck go", L"https://duckduckgo.com", false },
        { L"stackoverflow|stack overflow", L"https://stackoverflow.com", false }, { L"imdb", L"https://www.imdb.com", false }, { L"twitch", L"https://www.twitch.tv", false },
        { L"pinterest", L"https://www.pinterest.com", false }, { L"outlook|outlook mail", L"https://outlook.live.com", false }, { L"onedrive web", L"https://onedrive.live.com", false },
        { L"hacker news|hackernews", L"https://news.ycombinator.com", false }, { L"google translate|translate", L"https://translate.google.com", false },
        { L"spotify", L"https://open.spotify.com", true }, { L"discord", L"https://discord.com/app", true }, { L"whatsapp|whats app|whatsapp web", L"https://web.whatsapp.com", true },
        { L"telegram", L"https://web.telegram.org", true }, { L"slack", L"https://app.slack.com", true }, { L"notion", L"https://www.notion.so", true },
        { L"figma", L"https://www.figma.com", true }, { L"zoom", L"https://zoom.us", true }, { L"teams|microsoft teams", L"https://teams.microsoft.com", true },
    };
    return t;
}
inline bool listHas(const wchar_t* names, const std::wstring& name) {
    const std::wstring n = names;
    size_t pos = 0;
    while (pos <= n.size()) {
        size_t e = n.find(L'|', pos);
        if (e == std::wstring::npos) e = n.size();
        if (e - pos == name.size() && n.compare(pos, e - pos, name) == 0) return true;
        pos = e + 1;
    }
    return false;
}
inline const SiteDef* findSite(const std::wstring& name) {
    for (const auto& s : siteTable()) if (listHas(s.names, name)) return &s;
    return nullptr;
}

struct PlaceDef { const wchar_t* names; const wchar_t* uri; const wchar_t* label; };
inline const std::vector<PlaceDef>& placeTable() {
    static const std::vector<PlaceDef> t = {
        // folders
        { L"downloads|download|my downloads", L"shell:Downloads", L"Downloads" }, { L"documents|my documents|docs folder", L"shell:Personal", L"Documents" },
        { L"desktop|my desktop", L"shell:Desktop", L"Desktop" }, { L"pictures|photos|my pictures|my photos|images", L"shell:My Pictures", L"Pictures" },
        { L"music folder|my music|music library", L"shell:My Music", L"Music" }, { L"videos|movies|my videos", L"shell:My Video", L"Videos" },
        { L"screenshots|screenshots folder", L"shell:Screenshots", L"Screenshots" }, { L"home|home folder|user folder|my folder|profile|user profile", L"shell:Profile", L"your user folder" },
        { L"appdata|app data", L"shell:AppData", L"AppData" }, { L"recycle bin|trash|bin|recycling bin|the bin", L"shell:RecycleBinFolder", L"the Recycle Bin" },
        { L"this pc|my computer|computer|my pc", L"shell:MyComputerFolder", L"This PC" }, { L"onedrive", L"shell:OneDrive", L"OneDrive" },
        { L"startup folder|startup", L"shell:Startup", L"the Startup folder" }, { L"control panel", L"shell:ControlPanelFolder", L"Control Panel" },
        // Windows settings pages
        { L"settings|windows settings|system settings|pc settings", L"ms-settings:", L"Settings" },
        { L"wifi|wi-fi|wi fi|wireless|wifi settings|internet settings", L"ms-settings:network-wifi", L"Wi-Fi settings" }, { L"bluetooth|bluetooth settings", L"ms-settings:bluetooth", L"Bluetooth settings" },
        { L"display|display settings|screen settings|resolution|screen resolution|monitor settings", L"ms-settings:display", L"Display settings" },
        { L"sound|sound settings|audio settings|sounds|audio devices|output device|speakers", L"ms-settings:sound", L"Sound settings" },
        { L"volume mixer|app volume|app volumes", L"ms-settings:apps-volume", L"the volume mixer" }, { L"network|network settings|network and internet", L"ms-settings:network", L"Network settings" },
        { L"vpn|vpn settings", L"ms-settings:network-vpn", L"VPN settings" }, { L"airplane mode|flight mode|airplane mode settings", L"ms-settings:network-airplanemode", L"Airplane mode settings" },
        { L"battery|battery settings|battery saver|power mode", L"ms-settings:batterysaver", L"Battery settings" }, { L"power|power and sleep|power settings|sleep settings", L"ms-settings:powersleep", L"Power & sleep settings" },
        { L"storage|storage settings|storage sense", L"ms-settings:storagesense", L"Storage settings" }, { L"apps|installed apps|apps and features|uninstall apps|programs", L"ms-settings:appsfeatures", L"Installed apps" },
        { L"default apps|default programs|default browser", L"ms-settings:defaultapps", L"Default apps" }, { L"notifications|notification settings", L"ms-settings:notifications", L"Notification settings" },
        { L"focus|focus assist|do not disturb|dnd|quiet hours|focus settings", L"ms-settings:quiethours", L"Focus settings" }, { L"night light|night mode|blue light", L"ms-settings:nightlight", L"Night light settings" },
        { L"personalization|personalisation|personalize", L"ms-settings:personalization", L"Personalization" }, { L"background|wallpaper|desktop background", L"ms-settings:personalization-background", L"Background settings" },
        { L"themes|theme settings", L"ms-settings:themes", L"Theme settings" }, { L"colors|colours|accent color|accent colour", L"ms-settings:colors", L"Color settings" },
        { L"lock screen|lockscreen", L"ms-settings:lockscreen", L"Lock screen settings" }, { L"taskbar|taskbar settings", L"ms-settings:taskbar", L"Taskbar settings" },
        { L"start menu|start settings", L"ms-settings:personalization-start", L"Start settings" }, { L"privacy|privacy settings", L"ms-settings:privacy", L"Privacy settings" },
        { L"windows update|updates|update|update settings|check for updates", L"ms-settings:windowsupdate", L"Windows Update" }, { L"accounts|account|account settings|my account", L"ms-settings:yourinfo", L"Account settings" },
        { L"date and time|time and date|date settings|time settings|timezone|time zone", L"ms-settings:dateandtime", L"Date & time settings" }, { L"language|region|language settings|regional settings", L"ms-settings:regionlanguage", L"Language & region" },
        { L"keyboard|keyboard settings", L"ms-settings:easeofaccess-keyboard", L"Keyboard settings" }, { L"mouse|mouse settings|cursor settings", L"ms-settings:mousetouchpad", L"Mouse settings" },
        { L"touchpad|trackpad|touchpad settings", L"ms-settings:devices-touchpad", L"Touchpad settings" }, { L"printers|printer|printers and scanners|printer settings", L"ms-settings:printers", L"Printers & scanners" },
        { L"camera settings|webcam settings|camera privacy", L"ms-settings:privacy-webcam", L"Camera settings" }, { L"microphone settings|mic settings|microphone privacy", L"ms-settings:privacy-microphone", L"Microphone settings" },
        { L"about|about this pc|pc info|system info|system information|specs|pc specs", L"ms-settings:about", L"About this PC" }, { L"startup apps|startup programs", L"ms-settings:startupapps", L"Startup apps" },
        { L"accessibility|ease of access", L"ms-settings:easeofaccess", L"Accessibility settings" }, { L"hotspot|mobile hotspot", L"ms-settings:network-mobilehotspot", L"Hotspot settings" },
        // other built-in Windows places
        { L"stopwatch|clock|world clock|alarms and clock", L"ms-clock:", L"the Clock app" }, { L"microsoft store|store|app store", L"ms-windows-store:", L"the Microsoft Store" },
        { L"snipping tool|snip tool|screen snip|snipping", L"ms-screenclip:", L"the Snipping Tool" }, { L"camera|webcam", L"microsoft.windows.camera:", L"the Camera" },
    };
    return t;
}
inline const PlaceDef* findPlace(std::wstring name) {
    name = trimStr(name);
    for (const auto& p : placeTable()) if (listHas(p.names, name)) return &p;
    // "<x> settings" / "<x> folder"
    for (const wchar_t* suf : { L" settings", L" folder", L" directory", L" page", L" app" }) {
        if (endsWith(name, suf)) {
            const std::wstring base = trimStr(name.substr(0, name.size() - wcslen(suf)));
            for (const auto& p : placeTable()) if (listHas(p.names, base)) return &p;
        }
    }
    return nullptr;
}

inline const wchar_t* languageCode(const std::wstring& n) {
    static const struct { const wchar_t* n; const wchar_t* c; } t[] = { { L"english", L"en" }, { L"spanish", L"es" }, { L"french", L"fr" }, { L"german", L"de" }, { L"italian", L"it" },
        { L"portuguese", L"pt" }, { L"russian", L"ru" }, { L"japanese", L"ja" }, { L"chinese", L"zh-CN" }, { L"mandarin", L"zh-CN" }, { L"korean", L"ko" }, { L"arabic", L"ar" },
        { L"hebrew", L"iw" }, { L"hindi", L"hi" }, { L"turkish", L"tr" }, { L"dutch", L"nl" }, { L"polish", L"pl" }, { L"ukrainian", L"uk" }, { L"greek", L"el" },
        { L"swedish", L"sv" }, { L"thai", L"th" }, { L"vietnamese", L"vi" }, { L"indonesian", L"id" }, { L"czech", L"cs" }, { L"romanian", L"ro" }, { L"hungarian", L"hu" },
        { L"persian", L"fa" }, { L"farsi", L"fa" }, { L"latin", L"la" }, { L"danish", L"da" }, { L"finnish", L"fi" }, { L"norwegian", L"no" } };
    for (const auto& e : t) if (n == e.n) return e.c;
    return nullptr;
}

// ---------------------------------------------------------------------------------------------------------------------
//  helpers for slot extraction
// ---------------------------------------------------------------------------------------------------------------------
#define ASSIST_RX(var, pat) static const std::wregex var(pat, std::wregex::ECMAScript)

struct Ctx {
    const Text& t;
    const LocalTime& now;
    std::wstring g(const std::wsmatch& m, size_t i) const { return (i < m.size() && m[i].matched) ? t.o.substr((size_t)m.position(i), (size_t)m.length(i)) : std::wstring(); }
    std::wstring gl(const std::wsmatch& m, size_t i) const { return (i < m.size() && m[i].matched) ? t.l.substr((size_t)m.position(i), (size_t)m.length(i)) : std::wstring(); }
};

inline std::wstring cleanTitle(std::wstring s) {
    s = collapseSpaces(s);
    static const wchar_t* joiners[] = { L"to", L"that", L"about", L"of", L"at", L"on", L"in", L"for", L"and", L"by", L"then", L"me", L"remind", L"is", L"please" };
    auto stripChars = [](std::wstring& x) {
        size_t a = 0, b = x.size();
        while (a < b && (x[a] == L' ' || x[a] == L':' || x[a] == L',' || x[a] == L';' || x[a] == L'-' || x[a] == L'.')) ++a;
        while (b > a && (x[b - 1] == L' ' || x[b - 1] == L':' || x[b - 1] == L',' || x[b - 1] == L';' || x[b - 1] == L'-')) --b;
        x = x.substr(a, b - a);
    };
    for (int pass = 0; pass < 6; ++pass) {
        stripChars(s);
        bool any = false;
        const std::wstring low = lowerStr(s);
        for (const wchar_t* j : joiners) {
            const std::wstring w = j;
            if (low == w) { s.clear(); any = true; break; }
            if (low.size() > w.size() && low.compare(0, w.size(), w) == 0 && low[w.size()] == L' ') { s.erase(0, w.size() + 1); any = true; break; }
            if (low.size() > w.size() && endsWith(low, w) && low[low.size() - w.size() - 1] == L' ' && w != L"me") { s.resize(s.size() - w.size() - 1); any = true; break; }
        }
        if (!any) break;
    }
    stripChars(s);
    if (!s.empty()) s[0] = (wchar_t)std::towupper((wint_t)s[0]);
    return s;
}

inline void putWhen(Intent& in, const When& w, const LocalTime& now) {
    if (!w.found) return;
    in.a[L"hasDue"] = L"1";
    in.a[L"y"] = itow(w.t.y); in.a[L"m"] = itow(w.t.m); in.a[L"d"] = itow(w.t.d);
    in.a[L"hasTime"] = w.hasTime ? L"1" : L"0";
    in.a[L"hh"] = itow(w.t.hh); in.a[L"mm"] = itow(w.t.mm);
    in.a[L"when"] = describeWhen(w, now);
    in.a[L"epoch"] = itow(toSecs(w.t));
}

// ---------------------------------------------------------------------------------------------------------------------
//  file queries ("my latest pdf about taxes in downloads")
// ---------------------------------------------------------------------------------------------------------------------
struct FileQuery {
    std::vector<std::wstring> tokens;   // every token must appear in the file name
    std::vector<std::wstring> exts;     // allowed extensions (empty = any)
    bool newest = false;
    int sinceDays = -1;                 // only files modified within N days (0 = today)
    std::wstring root;                  // "downloads", "documents", ... (empty = all the usual places)
    bool dirsOnly = false;
};
inline FileQuery parseFileQuery(const std::wstring& low) {
    FileQuery q;
    static const std::vector<std::wstring> stop = { L"my", L"the", L"a", L"an", L"file", L"files", L"named", L"called", L"about", L"with", L"name", L"titled", L"that", L"i", L"was",
        L"working", L"on", L"from", L"for", L"of", L"please", L"me", L"latest", L"newest", L"most", L"recent", L"recently", L"last", L"modified", L"created", L"saved", L"downloaded",
        L"new", L"newly", L"today", L"yesterday", L"week", L"month", L"this", L"past", L"all", L"any", L"some", L"in", L"is", L"it", L"where", L"find", L"has", L"have", L"got",
        L"days", L"day", L"made", L"edited", L"opened", L"just", L"one", L"and", L"to", L"at", L"up", L"pull", L"show", L"open", L"get", L"folder", L"folders", L"directory" };
    struct T { const wchar_t* w; const wchar_t* exts; };
    static const T types[] = { { L"pdf", L"pdf" }, { L"pdfs", L"pdf" }, { L"word", L"doc,docx,rtf,odt" }, { L"doc", L"doc,docx,rtf,odt" }, { L"docs", L"doc,docx,rtf,odt" }, { L"docx", L"docx" },
        { L"document", L"doc,docx,pdf,rtf,odt,txt" }, { L"documents", L"doc,docx,pdf,rtf,odt,txt" }, { L"spreadsheet", L"xls,xlsx,csv,ods" }, { L"spreadsheets", L"xls,xlsx,csv,ods" },
        { L"excel", L"xls,xlsx,csv" }, { L"xlsx", L"xlsx" }, { L"csv", L"csv" }, { L"sheet", L"xls,xlsx,csv,ods" }, { L"presentation", L"ppt,pptx,key,odp" }, { L"presentations", L"ppt,pptx,key,odp" },
        { L"powerpoint", L"ppt,pptx" }, { L"ppt", L"ppt,pptx" }, { L"pptx", L"pptx" }, { L"slides", L"ppt,pptx,key,odp" }, { L"deck", L"ppt,pptx,key,odp" },
        { L"image", L"png,jpg,jpeg,gif,webp,bmp,heic" }, { L"images", L"png,jpg,jpeg,gif,webp,bmp,heic" }, { L"picture", L"png,jpg,jpeg,gif,webp,bmp,heic" },
        { L"pictures", L"png,jpg,jpeg,gif,webp,bmp,heic" }, { L"photo", L"png,jpg,jpeg,gif,webp,bmp,heic" }, { L"photos", L"png,jpg,jpeg,gif,webp,bmp,heic" },
        { L"pic", L"png,jpg,jpeg,gif,webp,bmp,heic" }, { L"pics", L"png,jpg,jpeg,gif,webp,bmp,heic" }, { L"png", L"png" }, { L"jpg", L"jpg,jpeg" }, { L"jpeg", L"jpg,jpeg" },
        { L"gif", L"gif" }, { L"video", L"mp4,mov,mkv,avi,webm,wmv" }, { L"videos", L"mp4,mov,mkv,avi,webm,wmv" }, { L"movie", L"mp4,mov,mkv,avi,webm,wmv" },
        { L"movies", L"mp4,mov,mkv,avi,webm,wmv" }, { L"clip", L"mp4,mov,mkv,avi,webm,wmv" }, { L"mp4", L"mp4" }, { L"song", L"mp3,wav,flac,m4a,aac,ogg" }, { L"songs", L"mp3,wav,flac,m4a,aac,ogg" },
        { L"music", L"mp3,wav,flac,m4a,aac,ogg" }, { L"audio", L"mp3,wav,flac,m4a,aac,ogg,wma" }, { L"mp3", L"mp3" }, { L"recording", L"mp3,wav,m4a,mp4" }, { L"text", L"txt,md" },
        { L"txt", L"txt" }, { L"notes", L"txt,md,docx" }, { L"zip", L"zip,rar,7z" }, { L"archive", L"zip,rar,7z,tar,gz" }, { L"installer", L"exe,msi" },
        { L"code", L"py,js,ts,cpp,c,h,java,cs,go,rs,html,css" }, { L"script", L"py,js,ps1,sh" }, { L"python", L"py" }, { L"screenshot", L"png,jpg,jpeg" }, { L"screenshots", L"png,jpg,jpeg" } };
    auto addExts = [&](const std::wstring& list) {
        size_t pos = 0;
        while (pos <= list.size()) {
            size_t e = list.find(L',', pos);
            if (e == std::wstring::npos) e = list.size();
            const std::wstring x = list.substr(pos, e - pos);
            if (!x.empty() && std::find(q.exts.begin(), q.exts.end(), x) == q.exts.end()) q.exts.push_back(x);
            pos = e + 1;
        }
    };
    std::vector<Tok> toks = tokenize(low);
    for (size_t i = 0; i < toks.size(); ++i) {
        const std::wstring& w = toks[i].s;
        const std::wstring prev = i ? toks[i - 1].s : L"";
        if (w == L"latest" || w == L"newest" || w == L"recent" || w == L"recently" || w == L"last" || w == L"newly") q.newest = true;
        if (w == L"today") q.sinceDays = 0;
        else if (w == L"yesterday") q.sinceDays = 1;
        else if ((w == L"week") && (prev == L"this" || prev == L"past" || prev == L"last")) q.sinceDays = 7;
        else if ((w == L"month") && (prev == L"this" || prev == L"past" || prev == L"last")) q.sinceDays = 30;
        else if (w == L"days" && isDigitsOnly(prev)) q.sinceDays = std::stoi(prev);
        if ((w == L"folder" || w == L"folders" || w == L"directory") && prev != L"in" && prev != L"the" && prev != L"my") q.dirsOnly = true;
        if ((w == L"downloads" || w == L"documents" || w == L"desktop" || w == L"pictures" || w == L"music" || w == L"videos") && (prev == L"in" || prev == L"from" || prev == L"on" || prev == L"under")) { q.root = w; continue; }
        bool isType = false;
        for (const auto& ty : types) if (w == ty.w) { addExts(ty.exts); isType = true; if (w == L"screenshot" || w == L"screenshots") q.tokens.push_back(L"screenshot"); break; }
        if (isType) continue;
        if (std::find(stop.begin(), stop.end(), w) != stop.end()) continue;
        if (isDigitsOnly(w) && !prev.empty() && (prev == L"last" || prev == L"past")) continue;
        q.tokens.push_back(w);
    }
    return q;
}
inline std::wstring joinList(const std::vector<std::wstring>& v, const wchar_t* sep) {
    std::wstring s;
    for (size_t i = 0; i < v.size(); ++i) { if (i) s += sep; s += v[i]; }
    return s;
}

// ---------------------------------------------------------------------------------------------------------------------
//  the handlers. Each returns true when it recognised the request (and filled `out`).
// ---------------------------------------------------------------------------------------------------------------------
inline bool anyWord(const std::wstring& l, std::initializer_list<const wchar_t*> ws) {
    const std::vector<Tok> t = tokenize(l);
    for (const auto& k : t) for (const wchar_t* w : ws) if (k.s == w) return true;
    return false;
}

// ---------------------------------------------------------------------------------------------------------------------
//  conversation memory: the last 10 exchanges, so "it", "again", "a bit more", "undo" have something to refer to
// ---------------------------------------------------------------------------------------------------------------------
struct Turn { std::wstring user, kind, subject, reply; };
struct Memory {
    std::deque<Turn> turns;
    std::wstring pendingUser;          // the request being handled right now (set by beginRequest)
    Intent lastAction;                 // the last thing actually done that can sensibly be repeated
    void push(const Turn& t) { turns.push_back(t); while (turns.size() > 10) turns.pop_front(); }
    void clear() { turns.clear(); lastAction = Intent(); pendingUser.clear(); }
    std::wstring subject() const {     // the app / window talked about most recently
        for (auto it = turns.rbegin(); it != turns.rend(); ++it) if (!it->subject.empty()) return it->subject;
        return std::wstring();
    }
    std::wstring topic() const {       // what the conversation was last about
        const std::wstring& k = lastAction.kind;
        if (startsWith(k, L"media.") || k == L"music.play") return L"media";
        if (startsWith(k, L"volume.")) return L"volume";
        if (startsWith(k, L"brightness.")) return L"brightness";
        if (startsWith(k, L"window.") || k == L"open.any" || k == L"app.close" || k == L"app.goto") return L"window";
        return std::wstring();
    }
};
inline Memory& memory() { static Memory m; return m; }
inline bool isRepeatable(const std::wstring& kind) {
    return !kind.empty() && kind != L"say" && !isConsequential(kind) && !startsWith(kind, L"power.") && kind != L"keys.type" && kind != L"reminder.add";
}
inline void remember(const std::wstring& user, const Intent& it, const std::wstring& reply, bool done = true) {
    Memory& m = memory();
    Turn t{ user, it.kind, std::wstring(), reply };
    if (done && (startsWith(it.kind, L"window.") || startsWith(it.kind, L"app.") || it.kind == L"open.any")) t.subject = it.get(L"name");
    m.push(t);
    if (done && isRepeatable(it.kind)) m.lastAction = it;
}

inline std::vector<std::wstring> wordsOf(const std::wstring& l) {
    std::vector<std::wstring> v; std::wstring cur;
    for (wchar_t ch : l) {
        if (std::iswalnum((wint_t)ch) || ch == L'\'') cur += ch;
        else { if (!cur.empty()) v.push_back(cur); cur.clear(); }
    }
    if (!cur.empty()) v.push_back(cur);
    return v;
}
inline bool hasAny(const std::vector<std::wstring>& w, std::initializer_list<const wchar_t*> set) {
    for (const auto& x : w) for (const wchar_t* s : set) if (x == s) return true;
    return false;
}


// "pull up discord", "size it up", "fire up spotify": here "up" is part of the verb, not "louder". Dropped only for the volume/brightness reading.
inline std::wstring dropPhrasalUp(const std::wstring& l) {
    for (const wchar_t* guard : { L"volume", L"sound", L"audio", L"brightness", L"loudness", L"speakers" })
        if (l.find(guard) != std::wstring::npos) return l;
    static const std::wregex rx1(LR"rx(\b(pull|bring|fire|boot|pop|call|look|show|open|set|line|log|hook|wake|spin|start|pick|cue|queue|link|size|blow|scale|zoom)\s+up\b)rx", std::wregex::ECMAScript);
    static const std::wregex rx2(LR"rx(\b(size|blow|scale|zoom|fire|boot|pull|pop|wake|start)\s+(it|that|this|them|\w+)\s+up\b)rx", std::wregex::ECMAScript);
    std::wstring r = std::regex_replace(l, rx1, L"$1");
    r = std::regex_replace(r, rx2, L"$1 $2");
    return r;
}
// reactions that may open a sentence that is really a request: "nice, now pause"
inline const std::vector<const wchar_t*>& softLeads() {
    static const std::vector<const wchar_t*> v = { L"nice", L"great", L"cool", L"awesome", L"perfect", L"sweet", L"wow", L"ugh", L"holy", L"sorry", L"oops", L"wait", L"hold on", L"hmm",
        L"anyway", L"anyways", L"actually", L"well", L"so", L"now", L"thanks", L"thank you", L"thx", L"finally", L"ok so", L"okay so", L"ok now", L"okay now", L"right", L"damn", L"dang", L"lol", L"then" };
    return v;
}
inline bool isFillerWord(const std::wstring& x) {
    static const wchar_t* f[] = { L"mf", L"bro", L"bruh", L"dude", L"mate", L"fam", L"wow", L"nice", L"great", L"cool", L"damn", L"ugh", L"yo", L"hey", L"so", L"now", L"then", L"also", L"actually",
        L"just", L"really", L"pls", L"plz", L"lol", L"hmm", L"ok", L"okay", L"well", L"can", L"you", L"could", L"would", L"will", L"u", L"please", L"holy", L"finally" };
    for (const wchar_t* s : f) if (x == s) return true;
    return false;
}

inline bool inList(const std::wstring& x, std::initializer_list<const wchar_t*> set) { for (const wchar_t* s : set) if (x == s) return true; return false; }
inline std::mt19937& rng() { static std::mt19937 g{ std::random_device{}() }; return g; }
inline int randBetween(int a, int b) { if (a > b) std::swap(a, b); return std::uniform_int_distribution<int>(a, b)(rng()); }

inline bool h_chatter(const Ctx& c, Intent& out) {
    const std::wstring& l = c.t.l;
    ASSIST_RX(greet, LR"rx((?:hi|hello|hey|hiya|howdy|yo|sup|good (?:morning|afternoon|evening|night)|what's up|whats up)(?: there| notch| friend)?)rx");
    ASSIST_RX(thanks, LR"rx((?:thanks|thank you|thx|ty|cheers|much appreciated|great|perfect|awesome|nice|cool)(?: a lot| so much| notch)?)rx");
    ASSIST_RX(never, LR"rx((?:never ?mind|forget it|cancel that|ignore that|scratch that|stop it|nothing))rx");
    ASSIST_RX(how, LR"rx(how are you(?: doing| today)?|how('s| is) it going|how do you do)rx");
    ASSIST_RX(who, LR"rx((?:who|what) are you|what'?s your name|who made you|what is your name|are you (?:siri|alexa|chatgpt|a robot|real))rx");
    ASSIST_RX(help, LR"rx((?:help|help me|what can you do|what do you do|commands|what can i (?:say|ask|do)|how do you work|capabilities|features|what are you able to do|show commands|list commands|what else can you do|examples))rx");
    ASSIST_RX(joke, LR"rx((?:tell me |say |give me |got |know )?(?:a |another |one )?(?:joke|funny|something funny|pun)(?: please)?)rx");
    ASSIST_RX(coin, LR"rx((?:flip|toss|throw)(?: me)?(?: a| the)? (?:coin|quarter)|heads or tails|coin (?:flip|toss))rx");
    ASSIST_RX(dice, LR"rx((?:roll|throw)\s+(?:a\s+|an\s+|some\s+|the\s+)?(?:(\d+)\s+)?(?:d(\d+)|(?:(\d+)[ -]sided\s+)?(?:dice|die)|d))rx");
    ASSIST_RX(rnum, LR"rx((?:pick|choose|give me|generate|get|say|tell me|random|think of)\s*(?:me\s+)?(?:a\s+)?(?:random\s+)?number\s*(?:between|from)?\s*(-?\d+)\s*(?:and|to|-|through)\s*(-?\d+))rx");
    ASSIST_RX(rnum2, LR"rx(random number(?: generator)?)rx");
    ASSIST_RX(choose, LR"rx((?:pick|choose|decide|select)\s+(?:one\s+)?(?:of|between|from|for me)?\s*(.+?(?:,|\bor\b).+))rx");
    ASSIST_RX(yes, LR"rx((?:yes|yeah|yep|yup|sure|ok|okay|confirm|do it|go ahead|no|nope|nah|cancel))rx");
    std::wsmatch m;
    if (std::regex_match(l, m, greet)) {
        const wchar_t* part = c.now.hh < 5 ? L"Hey, night owl." : c.now.hh < 12 ? L"Good morning!" : c.now.hh < 18 ? L"Hi!" : L"Good evening!";
        out = say(std::wstring(part) + L" What can I do for you?"); return true;
    }
    if (std::regex_match(l, m, thanks)) { out = say(L"Anytime."); return true; }
    if (std::regex_match(l, m, never)) { out = say(L"No problem."); return true; }
    if (std::regex_match(l, m, how)) { out = say(L"Doing great. What do you need?"); return true; }
    if (std::regex_match(l, m, who)) { out = say(L"I'm Notch's built-in assistant. I run on your PC and only go online when you ask me to search."); return true; }
    if (std::regex_match(l, m, help)) {
        out = say(L"Try: \"remind me to stretch in 30 minutes\", \"timer 10 min\", \"alarm at 7:30\", \"pause\", \"volume 40\", \"open Spotify\", \"find my latest pdf\", \"what's 15% of 80\", \"5 miles in km\", \"search for ...\", \"take a note ...\", \"lock\", \"dark mode\", \"battery\".");
        return true;
    }
    if (std::regex_match(l, m, joke)) {
        static const wchar_t* jokes[] = {
            L"I told my computer I needed a break. It said: no problem, I'll go to sleep.",
            L"Why do programmers prefer dark mode? Because light attracts bugs.",
            L"There are 10 kinds of people: those who understand binary and those who don't.",
            L"My keyboard has a Shift key, an Alt key and a Delete key. Seems like a good plan for Monday.",
            L"I'd tell you a UDP joke, but you might not get it.",
            L"A SQL query walks into a bar, walks up to two tables and asks: can I join you?",
            L"To understand recursion, you must first understand recursion.",
        };
        out = say(jokes[randBetween(0, (int)(sizeof(jokes) / sizeof(jokes[0])) - 1)]); return true;
    }
    if (std::regex_match(l, m, coin)) { out = say(randBetween(0, 1) ? L"Heads." : L"Tails."); return true; }
    if (std::regex_match(l, m, dice)) {
        int n = c.gl(m, 1).empty() ? 1 : std::stoi(c.gl(m, 1));
        int sides = !c.gl(m, 2).empty() ? std::stoi(c.gl(m, 2)) : !c.gl(m, 3).empty() ? std::stoi(c.gl(m, 3)) : 6;
        n = std::clamp(n, 1, 20); sides = std::clamp(sides, 2, 1000);
        int total = 0; std::wstring parts;
        for (int i = 0; i < n; ++i) { int r = randBetween(1, sides); total += r; if (i) parts += L", "; parts += itow(r); }
        out = say(n == 1 ? L"You rolled a " + itow(total) + L"." : L"You rolled " + parts + L" (total " + itow(total) + L")."); return true;
    }
    if (std::regex_match(l, m, rnum)) { out = say(itow(randBetween(std::stoi(c.gl(m, 1)), std::stoi(c.gl(m, 2))))); return true; }
    if (std::regex_match(l, m, rnum2)) { out = say(itow(randBetween(1, 100)) + L" (1-100)."); return true; }
    if (std::regex_match(l, m, choose)) {
        std::vector<std::wstring> opts;
        std::wstring s = c.g(m, 1);
        std::wstring cur;
        std::wstring ls = lowerStr(s);
        for (size_t i = 0; i < s.size();) {
            if (s[i] == L',') { opts.push_back(cur); cur.clear(); ++i; continue; }
            if (ls.compare(i, 4, L" or ") == 0) { opts.push_back(cur); cur.clear(); i += 4; continue; }
            if (i == 0 && ls.compare(0, 3, L"or ") == 0) { i += 3; continue; }
            cur += s[i++];
        }
        opts.push_back(cur);
        std::vector<std::wstring> clean;
        for (auto& o : opts) { std::wstring x = trimStr(o); if (startsWith(lowerStr(x), L"or ")) x = trimStr(x.substr(3)); if (!x.empty()) clean.push_back(x); }
        if (clean.size() >= 2) { out = say(L"I pick: " + clean[(size_t)randBetween(0, (int)clean.size() - 1)] + L"."); return true; }
    }
    if (std::regex_match(l, m, yes)) { out = say(L"There's nothing waiting for me to confirm."); return true; }
    return false;
}

inline bool h_math(const Ctx& c, Intent& out) {
    std::wstring ans;
    if (tryCalc(c.t.l, ans)) { out = say(ans); out.a[L"copy"] = ans; return true; }
    if (tryConvertUnits(c.t.l, ans)) { out = say(ans); return true; }
    // currency needs live rates: hand it to a web search
    ASSIST_RX(cur, LR"rx((?:convert\s+|how much is\s+|what(?:'s| is)\s+)?[$)rx" L"\u20ac\u00a3\u20aa" LR"rx(]?\s*(\d[\d,.]*)\s*(usd|eur|gbp|ils|nis|jpy|cad|aud|chf|cny|inr|dollars?|euros?|pounds?|shekels?|yen|bucks)\s+(?:to|in|into|is how much in)\s+(usd|eur|gbp|ils|nis|jpy|cad|aud|chf|cny|inr|dollars?|euros?|pounds?|shekels?|yen))rx");
    std::wsmatch m;
    if (std::regex_match(c.t.l, m, cur)) {
        out = mk(L"uri.open");
        out.a[L"uri"] = L"https://www.google.com/search?q=" + urlEncode(c.gl(m, 1) + L" " + c.gl(m, 2) + L" to " + c.gl(m, 3));
        out.a[L"msg"] = L"Live exchange rates need the internet, so I opened the conversion in your browser.";
        return true;
    }
    return false;
}

inline bool h_info(const Ctx& c, Intent& out) {
    const std::wstring& l = c.t.l;
    ASSIST_RX(timeQ, LR"rx((?:what(?:'s| is)?\s+(?:the\s+)?(?:current\s+)?time(?:\s+is\s+it)?(?:\s+now)?(?:\s+right now)?|what time is it(?:\s+now)?|time|current time|tell me the time|do you have the time|got the time|what's the time))rx");
    ASSIST_RX(timeIn, LR"rx((?:what(?:'s| is)\s+(?:the\s+)?(?:current\s+)?time|what time is it)\s+in\s+(.+))rx");
    ASSIST_RX(dateQ, LR"rx((?:what(?:'s| is)?\s+(?:the\s+|today's\s+)?(?:date|day)(?:\s+is\s+it)?(?:\s+today)?|what day is (?:it|today)|what(?:'s| is) today|today'?s date|date|what is today's date|what is the date today|what'?s the date today|which day is it|today))rx");
    ASSIST_RX(dayOf, LR"rx((?:what day(?: of the week)?|which day|which weekday)\s+(?:is|was|will be|does|do)\s+(.+?)(?:\s+fall on|\s+land on)?)rx");
    ASSIST_RX(until, LR"rx((?:how (?:many days|long|much time)(?: is it| are there| do i have| until)?\s*(?:until|till|to|before|left until|left till|left before)|(?:days|countdown|time)\s+(?:until|till|to))\s+(.+))rx");
    ASSIST_RX(bat, LR"rx((?:what(?:'s| is)\s+)?(?:how(?:'s| is)\s+)?(?:how much\s+)?(?:is\s+)?(?:my\s+|the\s+)?(?:battery|charge)(?:\s+(?:level|status|life|percentage|percent|left|remaining|is at))?(?:\s+(?:at|left|remaining|now|do i have))?(?:\s+now)?)rx");
    ASSIST_RX(disk, LR"rx(.*\b(?:disk space|storage space|free space|hard drive|hard disk|drive space|space left|storage left|how much storage|c drive|disk)\b.*)rx");
    ASSIST_RX(mem, LR"rx(.*\b(?:ram|memory)\b.*\b(?:usage|used|free|available|left|do i have|is in use)\b.*|.*\bhow much (?:ram|memory)\b.*)rx");
    ASSIST_RX(up, LR"rx(.*\b(?:uptime|how long (?:has|have) (?:my|the|this|it)? ?(?:computer|pc|laptop|machine|system)? ?been (?:on|running|up|awake))\b.*)rx");
    ASSIST_RX(user, LR"rx((?:who am i|what(?:'s| is) my (?:user ?name|computer name|pc name)|who is logged in))rx");
    std::wsmatch m;
    if (std::regex_match(l, m, timeIn)) {
        out = mk(L"uri.open"); out.a[L"uri"] = L"https://www.google.com/search?q=" + urlEncode(L"time in " + c.g(m, 1));
        out.a[L"msg"] = L"Opening the time in " + c.g(m, 1) + L"."; return true;
    }
    if (std::regex_match(l, m, timeQ)) { out = say(L"It's " + fmtClock(c.now.hh, c.now.mm) + L"."); return true; }
    if (std::regex_match(l, m, dateQ)) {
        out = say(L"Today is " + std::wstring(weekdayName(weekdayOf(c.now.y, c.now.m, c.now.d))) + L", " + monthName(c.now.m) + L" " + itow(c.now.d) + L", " + itow(c.now.y) + L".");
        return true;
    }
    if (std::regex_match(l, m, dayOf)) {
        const When w = findWhen(c.gl(m, 1), c.now);
        if (w.found) {
            const bool past = toSecs(w.t) < toSecs(LocalTime{ c.now.y, c.now.m, c.now.d, 0, 0, 0 });
            out = say(std::wstring(monthName(w.t.m)) + L" " + itow(w.t.d) + L", " + itow(w.t.y) + (past ? L" was a " : L" is a ") + weekdayName(weekdayOf(w.t.y, w.t.m, w.t.d)) + L".");
            return true;
        }
    }
    if (std::regex_match(l, m, until)) {
        const When w = findWhen(c.gl(m, 1), c.now);
        if (w.found) {
            const long long dd = daysFromCivil(w.t.y, w.t.m, w.t.d) - daysFromCivil(c.now.y, c.now.m, c.now.d);
            std::wstring when = fmtDate(w.t, c.now);
            if (dd == 0) out = say(L"That's today.");
            else if (dd < 0) out = say(L"That was " + itow(-dd) + (dd == -1 ? L" day ago." : L" days ago."));
            else out = say(itow(dd) + (dd == 1 ? L" day" : L" days") + L" until " + when + L".");
            return true;
        }
    }
    (void)bat;
    if (anyWord(l, { L"battery" }) && !anyWord(l, { L"settings", L"saver", L"mode", L"setting" })) { out = mk(L"info.battery"); return true; }
    if (std::regex_match(l, m, up)) { out = mk(L"info.uptime"); return true; }
    if (std::regex_match(l, m, mem)) { out = mk(L"info.memory"); return true; }
    if (std::regex_match(l, m, disk) && anyWord(l, { L"how", L"much", L"left", L"free", L"space", L"check", L"show", L"what", L"what's", L"whats", L"available" })) { out = mk(L"info.disk"); return true; }
    if (std::regex_match(l, m, user)) { out = mk(L"info.user"); return true; }
    return false;
}

inline bool h_timer_alarm(const Ctx& c, Intent& out) {
    const std::wstring& l = c.t.l;
    const bool hasTimer = anyWord(l, { L"timer", L"timers", L"countdown", L"stopwatch" });
    const bool hasAlarm = anyWord(l, { L"alarm", L"alarms" });
    ASSIST_RX(cancel, LR"rx((?:cancel|stop|clear|delete|remove|dismiss|kill|turn off|end|silence|snooze off)\s+(?:the\s+|my\s+|all\s+|every\s+|that\s+|this\s+)*(?:\w+\s+)?(?:timers?|alarms?|countdown))rx");
    ASSIST_RX(show, LR"rx((?:show|list|check|view|see|what(?:'s| is| are)|whats)\s+(?:me\s+)?(?:my\s+|the\s+|all\s+|any\s+|active\s+)*(?:timers?|alarms?)(?:\s+(?:do i have|are set|are running|left))?|how (?:much )?(?:time|long)(?: is)?\s+(?:left|remaining)(?:\s+on\s+(?:the\s+|my\s+)?timer)?|time (?:left|remaining)|do i have any (?:timers?|alarms?)(?: set| running)?)rx");
    std::wsmatch m;
    if (std::regex_match(l, m, cancel) && (hasTimer || hasAlarm)) { out = mk(L"timer.cancel"); return true; }
    if (std::regex_match(l, m, show)) { out = mk(L"timer.show"); return true; }
    if (l == L"stopwatch" || (anyWord(l, { L"stopwatch" }) && anyWord(l, { L"start", L"open", L"set", L"run" }))) {
        out = mk(L"uri.open"); out.a[L"uri"] = L"ms-clock:"; out.a[L"msg"] = L"Opening the Clock app. Its stopwatch is on the second tab."; return true;
    }
    if (hasTimer) {
        const std::vector<Tok> t = tokenize(l);
        for (size_t i = 0; i < t.size(); ++i) {
            const DurHit d = durationAt(t, i, false);
            if (d.found && d.secs > 0) {
                out = mk(L"timer.set");
                out.a[L"secs"] = itow((long long)std::llround(d.secs));
                out.a[L"desc"] = formatDuration((long long)std::llround(d.secs));
                // a label: "timer for pasta 10 minutes" / "10 minute timer for the oven"
                std::wstring rest = cleanTitle(eraseSpans(c.t.o, { { t[d.first].b, t[d.next - 1].e } }));
                rest = lowerStr(rest);
                for (const wchar_t* w : { L"set a timer", L"set timer", L"start a timer", L"start timer", L"timer", L"a timer", L"set an", L"set a", L"countdown", L"start a", L"set" }) {
                    const size_t p = rest.find(w);
                    if (p != std::wstring::npos) rest.erase(p, wcslen(w));
                }
                rest = cleanTitle(rest);
                if (!rest.empty() && rest.size() < 40 && !anyWord(lowerStr(rest), { L"timer" })) out.a[L"label"] = rest;
                return true;
            }
        }
        out = say(L"For how long? Try \"timer for 10 minutes\".");
        return true;
    }
    ASSIST_RX(wake, LR"rx(wake me(?: up)?(?:\s+.*)?)rx");
    if (hasAlarm || std::regex_match(l, m, wake)) {
        WhenOptions o; o.durationNeedsLead = true; o.preferAm = true;
        When w = findWhen(l, c.now, o);
        if (!w.found) { out = say(L"What time? Try \"alarm at 7:30\" or \"wake me up in 8 hours\"."); return true; }
        if (!w.hasTime) { w.t.hh = 7; w.t.mm = 0; w.hasTime = true; }
        out = mk(L"alarm.set");
        out.a[L"epoch"] = itow(toSecs(w.t));
        out.a[L"when"] = describeWhen(w, c.now);
        std::wstring rest = lowerStr(cleanTitle(eraseSpans(c.t.o, w.spans)));
        for (const wchar_t* x : { L"set an alarm", L"set alarm", L"set a alarm", L"alarm", L"wake me up", L"wake me", L"set", L"for", L"called", L"named" }) {
            const size_t p = rest.find(x);
            if (p != std::wstring::npos) rest.erase(p, wcslen(x));
        }
        rest = cleanTitle(rest);
        if (!rest.empty() && rest.size() < 40) out.a[L"label"] = rest;
        return true;
    }
    return false;
}

inline bool h_reminder(const Ctx& c, Intent& out) {
    const std::wstring& l = c.t.l;
    ASSIST_RX(show, LR"rx((?:show|open|view|see|list|display|check|what(?:'s| is| are)|whats|pull up)\s+(?:me\s+)?(?:all\s+)?(?:my\s+|the\s+)?(?:upcoming\s+|current\s+|today's\s+)?reminders?(?:\s+app)?(?:\s+list)?(?:\s+do i have)?(?:\s+today)?)rx");
    ASSIST_RX(a, LR"rx(remind\s+(?:me|us|myself)\s*(?:to|about|that|of|:|,)?\s*(.*))rx");
    ASSIST_RX(b, LR"rx((?:add|set|create|make|put|schedule|new|write|save|log|start|give me)\s+(?:me\s+)?(?:a\s+|an\s+|another\s+|my\s+)?(?:new\s+|quick\s+|simple\s+)?reminders?\b\s*(?:to|for|about|that|of|:|,|called|named|saying)?\s*(.*))rx");
    ASSIST_RX(cc, LR"rx(reminders?\s*(?:to|for|about|that|of|:|,)\s*(.*))rx");
    ASSIST_RX(d, LR"rx((?:don'?t|do not|never let me)\s+(?:let me\s+)?forget\s+(?:to\s+|about\s+)?(.*))rx");
    ASSIST_RX(e, LR"rx((?:add|put)\s+(.+?)\s+(?:to|on|onto|in)\s+(?:my\s+|the\s+)?(.+?)\s+list)rx");
    ASSIST_RX(f, LR"rx((?:add|put)\s+(.+?)\s+(?:to|on|onto|in)\s+(?:my\s+|the\s+)?reminders?(?:\s+list)?(?:\s+app)?)rx");
    std::wsmatch m;
    if (std::regex_match(l, m, show)) { out = mk(L"reminder.show"); return true; }
    std::wstring restO, listName;
    bool matched = false;
    if (std::regex_match(l, m, a) || std::regex_match(l, m, b) || std::regex_match(l, m, cc) || std::regex_match(l, m, d)) { restO = c.g(m, 1); matched = true; }
    else if (std::regex_match(l, m, f)) { restO = c.g(m, 1); matched = true; }
    else if (std::regex_match(l, m, e)) {
        const std::wstring ln = c.gl(m, 2);
        if (ln != L"playlist" && ln.find(L"play") != 0 && ln != L"wish" + std::wstring()) { restO = c.g(m, 1); listName = c.g(m, 2); matched = true; }
    }
    if (!matched) return false;
    const std::wstring restL = lowerStr(restO);
    const When w = findWhen(restL, c.now);
    std::wstring title = cleanTitle(w.found ? eraseSpans(restO, w.spans) : restO);
    if (title.empty()) {
        if (!w.found) { out = say(L"What should I remind you about?"); return true; }
        title = L"Reminder";
    }
    out = mk(L"reminder.add");
    out.a[L"text"] = title;
    if (!listName.empty()) {
        std::wstring ln = cleanTitle(listName);
        out.a[L"list"] = ln;
    }
    putWhen(out, w, c.now);
    return true;
}

inline bool h_notes_clipboard(const Ctx& c, Intent& out) {
    const std::wstring& l = c.t.l;
    ASSIST_RX(show, LR"rx((?:show|open|view|read|pull up|see|display)\s+(?:me\s+)?(?:my\s+|all\s+|the\s+)*notes)rx");
    ASSIST_RX(n1, LR"rx((?:take|make|add|write|jot|save|create|new|start)\s+(?:a\s+|an\s+)?(?:quick\s+)?note\s*(?:to self|that|saying|about|:|,)?\s*(.*))rx");
    ASSIST_RX(n2, LR"rx(note(?: to self)?\s*[:,]\s*(.*))rx");
    ASSIST_RX(n3, LR"rx((?:jot down|write down|note down|make a note of|note that|write this down|note)\s*[:,]?\s*(.+))rx");
    ASSIST_RX(n4, LR"rx(remember\s+(?:that\s+)?(.+))rx");
    ASSIST_RX(cp1, LR"rx(copy\s+(.+?)\s+to\s+(?:the\s+|my\s+)?clipboard)rx");
    ASSIST_RX(cp2, LR"rx((?:put|save|store)\s+(.+?)\s+(?:on|in|to|into)\s+(?:the\s+|my\s+)?clipboard)rx");
    ASSIST_RX(cp3, LR"rx(copy\s*:\s*(.+))rx");
    ASSIST_RX(clr, LR"rx((?:clear|empty|wipe|erase)\s+(?:the\s+|my\s+)?clipboard(?:\s+history)?)rx");
    ASSIST_RX(rd, LR"rx((?:what(?:'s| is)|whats|show(?: me)?|read|check|tell me)(?: what(?:'s| is))?\s*(?:on|in|is on|is in)?\s*(?:my\s+|the\s+)?clipboard)rx");
    std::wsmatch m;
    if (std::regex_match(l, m, show)) { out = mk(L"note.show"); return true; }
    if (std::regex_match(l, m, n1) || std::regex_match(l, m, n2) || std::regex_match(l, m, n3) || std::regex_match(l, m, n4)) {
        const std::wstring txt = trimStr(c.g(m, 1));
        if (txt.empty()) { out = say(L"What should the note say?"); return true; }
        out = mk(L"note.add"); out.a[L"text"] = txt; return true;
    }
    if (std::regex_match(l, m, cp1) || std::regex_match(l, m, cp2) || std::regex_match(l, m, cp3)) { out = mk(L"clipboard.copy"); out.a[L"text"] = trimStr(c.g(m, 1)); return true; }
    if (std::regex_match(l, m, clr)) { out = mk(L"clipboard.clear"); return true; }
    if (std::regex_match(l, m, rd)) { out = mk(L"clipboard.read"); return true; }
    return false;
}

inline bool h_media(const Ctx& c, Intent& out) {
    const std::wstring& l = c.t.l;
    ASSIST_RX(play, LR"rx((?:play|resume|continue|unpause|start|keep playing|play on|hit play|press play)(?:\s+(?:the\s+|my\s+)?(?:music|song|songs|media|video|track|playback|audio|it|this|that|something|anything|again|some music|playing))?)rx");
    ASSIST_RX(pause, LR"rx((?:pause|hold|stop|halt|freeze|hit pause|press pause|stop playing|turn off|kill|shut up|stop the|pause the)(?:\s+(?:the\s+|my\s+)?(?:music|song|songs|media|video|track|playback|audio|it|this|that|playing|everything))?)rx");
    ASSIST_RX(toggle, LR"rx((?:play\s*/\s*pause|play pause|pause/play|toggle (?:play|playback|music|pause)|play or pause))rx");
    ASSIST_RX(next, LR"rx((?:play\s+)?(?:the\s+)?(?:next|skip|forward)(?:\s+(?:this|the|to the next|ahead))?(?:\s+(?:song|track|one|tune))?|skip (?:this|that|the) (?:song|track|one)|go (?:to )?(?:the )?next(?: song| track)?|change (?:the )?(?:song|track)|another (?:song|one|track))rx");
    ASSIST_RX(prev, LR"rx((?:play\s+)?(?:the\s+)?(?:previous|prev|last|back)(?:\s+(?:song|track|one|tune))?|go back(?:\s+(?:a|one)\s+(?:song|track))?|play (?:that|it|this) again|restart (?:this |the |that )?(?:song|track)?|replay (?:this |that |the )?(?:song|track)?|rewind)rx");
    ASSIST_RX(np, LR"rx((?:what(?:'s| is)?(?: song)?(?: is)?\s*(?:this|playing|on|that)(?: song| track)?|what song is (?:this|playing|that)|what(?:'s| is) (?:this song|currently playing|the song|playing right now|this track)|who(?:'s| is) (?:this|singing|playing|the artist)|now playing|current song|what am i listening to|what are we listening to|name this song))rx");
    ASSIST_RX(musicPlay, LR"rx((?:play|put on|queue up|queue|start playing|listen to|hear|i want to hear|i wanna hear|play me)\s+(.+?)(?:\s+(?:on|in|using|with|via|from)\s+(spotify|youtube music|youtube|yt|soundcloud|apple music|deezer|tidal|amazon music|pandora))?)rx");
    std::wsmatch m;
    if (std::regex_match(l, m, toggle)) { out = mk(L"media.toggle"); return true; }
    if (std::regex_match(l, m, np)) { out = mk(L"media.nowplaying"); return true; }
    if (std::regex_match(l, m, next)) { out = mk(L"media.next"); return true; }
    if (std::regex_match(l, m, prev)) { out = mk(L"media.prev"); return true; }
    if (std::regex_match(l, m, play)) { out = mk(L"media.play"); return true; }
    if (std::regex_match(l, m, pause)) { out = mk(L"media.pause"); return true; }
    if (std::regex_match(l, m, musicPlay)) {
        std::wstring q = trimStr(c.g(m, 1));
        std::wstring ql = lowerStr(q);
        if (startsWith(ql, L"another") || startsWith(ql, L"a different") || startsWith(ql, L"something else") || startsWith(ql, L"a new song") || ql == L"different one") { out = mk(L"media.next"); return true; }
        for (const wchar_t* p : { L"me ", L"some ", L"the song ", L"song ", L"the track ", L"track ", L"music by ", L"something by ", L"anything by ", L"songs by ", L"songs from ", L"music from " })
            if (startsWith(ql, p) && ql.size() > wcslen(p)) { const size_t n = wcslen(p); q = q.substr(n); ql = ql.substr(n); }
        if (ql == L"music" || ql == L"something" || ql == L"anything") { out = mk(L"media.play"); return true; }
        out = mk(L"music.play");
        out.a[L"query"] = q;
        out.a[L"service"] = lowerStr(c.g(m, 2));
        return true;
    }
    return false;
}

inline bool h_volume_brightness_impl(const Ctx& c, Intent& out);
inline bool h_volume_brightness(const Ctx& c, Intent& out) {
    const std::wstring d = dropPhrasalUp(c.t.l);
    if (d == c.t.l) return h_volume_brightness_impl(c, out);
    Text t2 = c.t; t2.l = d; t2.o = d;
    const Ctx c2{ t2, c.now };
    return h_volume_brightness_impl(c2, out);
}
inline bool h_volume_brightness_impl(const Ctx& c, Intent& out) {
    const std::wstring& l = c.t.l;
    ASSIST_RX(mute, LR"rx((?:mute|silence|shut up|go silent|be quiet|mute (?:the |my )?(?:sound|volume|audio|computer|pc|everything|it|speakers)|turn (?:the )?(?:sound|volume|audio) off|turn off (?:the )?(?:sound|volume|audio)))rx");
    ASSIST_RX(unmute, LR"rx((?:unmute|un mute|unmute (?:the |my )?(?:sound|volume|audio|computer|pc|it|speakers)|turn (?:the )?(?:sound|volume|audio) (?:back )?on|turn on (?:the )?(?:sound|volume|audio)|restore (?:the )?sound|bring (?:the )?sound back))rx");
    ASSIST_RX(getv, LR"rx((?:what(?:'s| is)|whats|how loud is|check|tell me)\s+(?:the\s+|my\s+|current\s+)*(?:volume|sound level)(?:\s+(?:at|level|now))?)rx");
    ASSIST_RX(setv, LR"rx(.*\b(?:volume|sound|audio)\b(?:\s+(?:level|down|up))?\s*(?:to|at|=|:)?\s*(\d{1,3})\s*(?:%|percent)?)rx");
    ASSIST_RX(setw, LR"rx(.*\b(?:volume|sound|audio)\b\s*(?:level\s*)?(?:to|at)?\s*(max|maximum|full|highest|half|zero|min|minimum|lowest)\b.*)rx");
    ASSIST_RX(setw2, LR"rx((?:max|maximum|full)\s+(?:volume|sound)|(?:volume|sound)\s+(?:max|maximum|full))rx");
    ASSIST_RX(upw, LR"rx(.*\b(?:up|louder|higher|raise|increase|boost|crank|more|bigger|turn it up|pump)\b.*)rx");
    ASSIST_RX(downw, LR"rx(.*\b(?:down|quieter|softer|lower|decrease|reduce|drop|less|quiet|reduce)\b.*)rx");
    std::wsmatch m;
    if (std::regex_match(l, m, unmute)) { out = mk(L"volume.unmute"); return true; }
    if (std::regex_match(l, m, mute)) { out = mk(L"volume.mute"); return true; }
    if (std::regex_match(l, m, getv)) { out = mk(L"volume.get"); return true; }

    const bool volWord = anyWord(l, { L"volume", L"sound", L"audio", L"speaker", L"speakers", L"music", L"loudness" });
    const bool bright = anyWord(l, { L"brightness", L"brighter", L"dimmer", L"dim", L"bright" }) || l.find(L"too bright") != std::wstring::npos || l.find(L"too dark") != std::wstring::npos;
    auto amountOf = [&](int def) {
        std::wsmatch n;
        static const std::wregex num(L"\\b(\\d{1,3})\\b", std::wregex::ECMAScript);
        if (std::regex_search(l, n, num)) return std::clamp(std::stoi(n[1]), 1, 100);
        if (anyWord(l, { L"bit", L"little", L"slightly", L"touch", L"notch" })) return 5;
        if (anyWord(l, { L"lot", L"much", L"way", L"massively", L"way" })) return 25;
        return def;
    };
    if (bright && !volWord) {
        if (std::regex_match(l, m, setv) || std::regex_match(l, m, [&]() -> const std::wregex& { static const std::wregex r(LR"rx(.*\bbrightness\b\s*(?:to|at)?\s*(\d{1,3})\s*(?:%|percent)?)rx", std::wregex::ECMAScript); return r; }())) {
            out = mk(L"brightness.set"); out.a[L"level"] = itow(std::clamp(std::stoi(c.gl(m, 1)), 0, 100)); return true;
        }
        if (anyWord(l, { L"max", L"maximum", L"full" })) { out = mk(L"brightness.set"); out.a[L"level"] = L"100"; return true; }
        if (anyWord(l, { L"min", L"minimum", L"lowest" })) { out = mk(L"brightness.set"); out.a[L"level"] = L"5"; return true; }
        if (anyWord(l, { L"half" })) { out = mk(L"brightness.set"); out.a[L"level"] = L"50"; return true; }
        const bool dn = anyWord(l, { L"dimmer", L"dim", L"down", L"lower", L"decrease", L"reduce", L"less", L"darker" }) || l.find(L"too bright") != std::wstring::npos;
        const bool upb = anyWord(l, { L"brighter", L"up", L"raise", L"increase", L"more", L"higher", L"boost" }) || l.find(L"too dark") != std::wstring::npos;
        if (dn || upb) { out = mk(dn ? L"brightness.down" : L"brightness.up"); out.a[L"amount"] = itow(amountOf(20)); return true; }
        return false;
    }
    if (volWord || anyWord(l, { L"louder", L"quieter", L"softer" }) || l.find(L"too loud") != std::wstring::npos || l.find(L"too quiet") != std::wstring::npos || l.find(L"can't hear") != std::wstring::npos) {
        if (std::regex_match(l, m, setw)) {
            const std::wstring w = c.gl(m, 1);
            out = mk(L"volume.set"); out.a[L"level"] = (w == L"half") ? L"50" : (w == L"zero" || w == L"min" || w == L"minimum" || w == L"lowest") ? L"0" : L"100"; return true;
        }
        if (std::regex_match(l, m, setw2)) { out = mk(L"volume.set"); out.a[L"level"] = L"100"; return true; }
        if (std::regex_match(l, m, setv) && (anyWord(l, { L"set", L"make", L"put", L"change", L"turn", L"adjust", L"volume", L"sound", L"audio", L"to", L"at" }))) {
            const int lv = std::stoi(c.gl(m, 1));
            if (lv <= 100) {
                const bool rel = anyWord(l, { L"up", L"down", L"by", L"raise", L"lower", L"increase", L"decrease", L"louder", L"quieter" }) && !anyWord(l, { L"to", L"at" });
                if (!rel) { out = mk(L"volume.set"); out.a[L"level"] = itow(lv); return true; }
            }
        }
        const bool upv = std::regex_match(l, m, upw) || l.find(L"too quiet") != std::wstring::npos || l.find(L"can't hear") != std::wstring::npos;
        const bool dnv = std::regex_match(l, m, downw) || l.find(L"too loud") != std::wstring::npos;
        const bool short1 = anyWord(l, { L"louder" }) || anyWord(l, { L"quieter", L"softer" });
        if ((upv || dnv) && (volWord || short1 || l.find(L"too ") != std::wstring::npos)) {
            const bool goDown = (anyWord(l, { L"quieter", L"softer", L"lower", L"decrease", L"reduce", L"drop", L"less", L"quiet" }) || l.find(L"too loud") != std::wstring::npos
                                 || (anyWord(l, { L"down" }) && !anyWord(l, { L"louder", L"raise", L"increase" }))) && l.find(L"too quiet") == std::wstring::npos;
            out = mk(goDown ? L"volume.down" : L"volume.up");
            out.a[L"amount"] = itow(amountOf(10));
            return true;
        }
    }
    ASSIST_RX(turnIt, LR"rx((?:turn|crank|bring|pump|put|make)\s+(?:it|this|that|them)\s+(up|down))rx");
    if (std::regex_match(l, m, turnIt)) { out = mk(c.gl(m, 1) == L"up" ? L"volume.up" : L"volume.down"); out.a[L"amount"] = L"10"; return true; }
    return false;
}

inline bool h_system(const Ctx& c, Intent& out) {
    const std::wstring& l = c.t.l;
    const wchar_t* pc = LR"rx((?:\s+(?:the\s+|my\s+)?(?:computer|pc|laptop|windows|machine|system|it|screen|workstation|session))?)rx";
    auto rxs = [&](const std::wstring& body) { return std::wregex(L"(?:" + body + L")" + pc, std::wregex::ECMAScript); };
    static const std::wregex lock = rxs(L"lock(?: up)?|lock screen|lock down");
    static const std::wregex sleep = rxs(L"sleep|go to sleep|put to sleep|suspend|go to standby|hibernate|put (?:the |my )?(?:computer|pc|laptop|it)? ?to sleep|nap");
    static const std::wregex shut = rxs(L"shut ?down|power off|turn off|power down|switch off|shutdown now");
    static const std::wregex restart = rxs(L"restart|reboot|re-?start|reboot now");
    static const std::wregex signout = rxs(L"(?:sign|log) ?(?:out|off)|sign me out|log me out|logout|signout");
    ASSIST_RX(cancelShut, LR"rx((?:cancel|abort|stop)\s+(?:the\s+)?(?:shut ?down|restart|reboot|sign ?out|log ?off)|abort shut ?down)rx");
    ASSIST_RX(recycle, LR"rx((?:empty|clear|clean|purge)\s+(?:out\s+)?(?:the\s+|my\s+)?(?:recycle bin|trash|recycling bin|bin|rubbish|garbage))rx");
    ASSIST_RX(shot, LR"rx((?:take\s+(?:a\s+)?)?(?:screenshot|screen shot|screen capture|capture(?: the| my)? screen|screengrab|print screen|grab (?:the |my )?screen))rx");
    ASSIST_RX(snip, LR"rx((?:take\s+)?(?:a\s+)?(?:snip|snipping tool|screen snip|region screenshot|partial screenshot|screenshot (?:of )?(?:a |the )?(?:part|region|area|selection|section)(?: of the screen)?|select(?:ion)? screenshot|crop screenshot))rx");
    ASSIST_RX(desktop, LR"rx((?:show|go to|go back to|switch to|reveal|display)\s+(?:the\s+|my\s+)?desktop|minimi[sz]e (?:all|everything)(?: windows| apps)?|hide (?:all|everything)(?: windows| apps)?|clear (?:the |my )?screen|get everything out of the way)rx");
    ASSIST_RX(taskview, LR"rx((?:show|open|go to)?\s*(?:the\s+|my\s+)?(?:task view|all (?:my )?windows|overview|window overview|app switcher|every window))rx");
    ASSIST_RX(dark, LR"rx((?:turn on|enable|switch to|go|use|activate|set|change to|put on|turn)\s*(?:to\s+|the\s+)?dark (?:mode|theme)(?: on)?|dark (?:mode|theme)(?: on)?|(?:turn|switch) (?:off )?light (?:mode|theme) off|it'?s too bright(?: in here)?)rx");
    ASSIST_RX(light, LR"rx((?:turn on|enable|switch to|go|use|activate|set|change to|put on|turn)\s*(?:to\s+|the\s+)?light (?:mode|theme)(?: on)?|light (?:mode|theme)(?: on)?|turn off dark (?:mode|theme)|disable dark (?:mode|theme)|dark (?:mode|theme) off)rx");
    ASSIST_RX(toggleTheme, LR"rx((?:toggle|flip|switch)\s+(?:the\s+)?(?:dark mode|theme|dark light|light dark|dark|colors)(?: mode)?)rx");
    std::wsmatch m;
    if (std::regex_match(l, m, cancelShut)) { out = mk(L"power.cancel"); return true; }
    if (std::regex_match(l, m, lock)) { out = mk(L"power.lock"); return true; }
    if (std::regex_match(l, m, sleep)) { out = mk(L"power.sleep"); return true; }
    if (std::regex_match(l, m, restart)) { out = mk(L"power.restart"); out.a[L"confirm"] = L"Restart the computer in 30 seconds? Say yes to confirm (you can say \"cancel shutdown\" afterwards)."; return true; }
    if (std::regex_match(l, m, shut)) { out = mk(L"power.shutdown"); out.a[L"confirm"] = L"Shut down the computer in 30 seconds? Say yes to confirm (you can say \"cancel shutdown\" afterwards)."; return true; }
    if (std::regex_match(l, m, signout)) { out = mk(L"power.signout"); out.a[L"confirm"] = L"Sign out of Windows? Say yes to confirm."; return true; }
    if (std::regex_match(l, m, recycle)) { out = mk(L"recyclebin.empty"); out.a[L"confirm"] = L"Permanently empty the Recycle Bin? Say yes to confirm."; return true; }
    if (std::regex_match(l, m, snip)) { out = mk(L"screenshot"); out.a[L"mode"] = L"region"; return true; }
    if (std::regex_match(l, m, shot)) { out = mk(L"screenshot"); out.a[L"mode"] = L"full"; return true; }
    if (std::regex_match(l, m, desktop)) { out = mk(L"desktop.show"); return true; }
    if (std::regex_match(l, m, taskview)) { out = mk(L"task.view"); return true; }
    if (std::regex_match(l, m, toggleTheme)) { out = mk(L"theme.toggle"); return true; }
    if (std::regex_match(l, m, light)) { out = mk(L"theme.light"); return true; }
    if (std::regex_match(l, m, dark)) { out = mk(L"theme.dark"); return true; }

    // windows
    ASSIST_RX(wmin, LR"rx(minimi[sz]e(?:\s+(?:this|the|current|my|that|active))?(?:\s+(?:window|app|one|program))?)rx");
    ASSIST_RX(wmax, LR"rx((?:maximi[sz]e|full ?screen|make (?:this|it|the window) (?:full ?screen|bigger|fill the screen)|expand)(?:\s+(?:this|the|current|my|that|active))?(?:\s+(?:window|app|one|program))?)rx");
    ASSIST_RX(wres, LR"rx((?:restore|unminimi[sz]e|un-minimi[sz]e|bring back)(?:\s+(?:this|the|current|my|that|last|active))?(?:\s+(?:window|app|one|program))?)rx");
    ASSIST_RX(wclose, LR"rx(close(?:\s+(?:this|the|current|my|that|active|front))?(?:\s+(?:window|app|one|program)))rx");
    ASSIST_RX(wclose2, LR"rx(close (?:this|that|it)|quit (?:this|that|it)|exit (?:this|that|it))rx");
    ASSIST_RX(wsnap, LR"rx((?:snap|dock|move|put|tile|push)\s+(?:this|the|current|my|that|active)?\s*(?:window|app|one)?\s*(?:to\s+|on\s+)?(?:the\s+)?(left|right)(?:\s+(?:side|half|of the screen))?)rx");
    if (std::regex_match(l, m, wmin)) { out = mk(L"window.minimize"); return true; }
    if (std::regex_match(l, m, wmax)) { out = mk(L"window.maximize"); return true; }
    if (std::regex_match(l, m, wres)) { out = mk(L"window.restore"); return true; }
    if (std::regex_match(l, m, wclose) || std::regex_match(l, m, wclose2)) { out = mk(L"window.close"); return true; }
    if (std::regex_match(l, m, wsnap)) { out = mk(L"window.snap"); out.a[L"side"] = c.gl(m, 1); return true; }

    // quitting apps by name
    ASSIST_RX(quit, LR"rx((?:quit|exit|close|shut down|end|stop)\s+(?:the\s+|my\s+)?(.+?)(?:\s+(?:app|application|program|window|windows))?)rx");
    ASSIST_RX(kill, LR"rx((?:kill|force quit|force close|terminate|force kill|end task)\s+(?:the\s+|my\s+)?(.+?)(?:\s+(?:app|application|program|process))?)rx");
    if (std::regex_match(l, m, kill)) {
        out = mk(L"app.kill"); out.a[L"name"] = trimStr(c.g(m, 1)); out.a[L"confirm"] = L"Force-quit " + out.a[L"name"] + L"? Unsaved work in it will be lost. Say yes to confirm."; return true;
    }
    if (std::regex_match(l, m, quit)) {
        const std::wstring n = c.gl(m, 1);
        if (n != L"this" && n != L"that" && n != L"it" && n != L"everything" && n != L"all" && !n.empty() && !anyWord(n, { L"timer", L"alarm", L"music", L"song", L"timers", L"alarms", L"playing", L"playback", L"video", L"media" })) {
            out = mk(L"app.close"); out.a[L"name"] = trimStr(c.g(m, 1)); return true;
        }
    }
    return false;
}

inline bool h_open(const Ctx& c, Intent& out) {
    const std::wstring& l = c.t.l;
    ASSIST_RX(openRx, LR"rx((open|launch|start|run|fire up|boot up|load|bring up|pull up|show|switch to|go to|jump to|focus on|focus|take me to|get me to|access|view|check|navigate to|visit|browse to|browse|display|head to|go back to|alt tab to)\s+(?:me\s+)?(?:up\s+)?(?:to\s+)?(?:the\s+|my\s+|a\s+)?(.+?))rx");
    ASSIST_RX(turnOnOff, LR"rx((?:turn|switch|toggle|flip|put)\s+(on|off)?\s*(?:the\s+|my\s+)?(wifi|wi-fi|bluetooth|airplane mode|flight mode|night light|night mode|do not disturb|focus assist|focus|hotspot|vpn|battery saver)(?:\s+(on|off))?)rx");
    ASSIST_RX(setPage, LR"rx((?:open|show|go to|take me to|pull up|launch)?\s*(?:the\s+|my\s+)?(.+?)\s+settings)rx");
    ASSIST_RX(frontRx, LR"rx((?:bring|put|move|get|raise|pull|drag|push|send|show)\s+(?:me\s+)?(?:the\s+|my\s+)?(.+?)\s+(?:window\s+)?(?:up\s+)?(?:to\s+(?:the\s+)?(?:foreground|front|forefront|top)|(?:in|on)\s+(?:the\s+)?(?:front|foreground|top)|forward|to\s+(?:my\s+)?(?:screen|desktop)|on\s+(?:my\s+)?(?:screen|desktop)|up(?:\s+(?:on|to)\s+(?:my\s+)?(?:screen|desktop))?|over))rx");
    ASSIST_RX(raiseRx, LR"rx((?:raise|unminimi[sz]e)\s+(?:the\s+|my\s+)?(.+?)(?:\s+window)?)rx");
    std::wsmatch m;
    if (std::regex_match(l, m, frontRx) || std::regex_match(l, m, raiseRx)) {
        std::wstring n = trimStr(lowerStr(c.g(m, 1)));
        for (const wchar_t* suf : { L" app", L" window", L" program" })
            if (endsWith(n, suf) && n.size() > wcslen(suf)) n.resize(n.size() - wcslen(suf));
        if (!n.empty() && n != L"this" && n != L"it" && n != L"that" && n != L"desktop") {
            const SiteDef* s = findSite(n);
            out = mk(L"open.any"); out.a[L"name"] = trimStr(n); out.a[L"prefer"] = L"window";
            if (s && s->appFirst) out.a[L"url"] = s->url;
            out.conf = 0.8; return true;
        }
    }
    if (std::regex_match(l, m, turnOnOff)) {
        const PlaceDef* p = findPlace(c.gl(m, 2));
        if (p) {
            out = mk(L"uri.open"); out.a[L"uri"] = p->uri;
            out.a[L"msg"] = L"I can't flip that switch for you yet, so I opened " + std::wstring(p->label) + L".";
            return true;
        }
    }
    if (!std::regex_match(l, m, openRx)) {
        if (std::regex_match(l, m, setPage)) {
            const PlaceDef* p = findPlace(c.gl(m, 1) + L" settings");
            if (p) { out = mk(L"uri.open"); out.a[L"uri"] = p->uri; out.a[L"msg"] = L"Opening " + std::wstring(p->label) + L"."; return true; }
        }
        return false;
    }
    const std::wstring verb = c.gl(m, 1);
    std::wstring nameO = trimStr(c.g(m, 2));
    std::wstring nameL = lowerStr(nameO);
    // a trailing noun that only says what kind of thing it is
    bool saidWebsite = false;
    for (const wchar_t* suf : { L" website", L" site", L" web page", L" webpage", L" page", L" in the browser", L" in my browser", L" online" })
        if (endsWith(nameL, suf) && nameL.size() > wcslen(suf)) { nameO.resize(nameO.size() - wcslen(suf)); nameL.resize(nameL.size() - wcslen(suf)); saidWebsite = true; break; }
    bool saidDesktop = false;
    for (const wchar_t* suf : { L" on my desktop", L" on the desktop", L" on desktop", L" on my computer", L" on my pc", L" on my screen", L" on screen", L" desktop app", L" desktop version", L" desktop" })
        if (endsWith(nameL, suf) && nameL.size() > wcslen(suf)) { nameO.resize(nameO.size() - wcslen(suf)); nameL.resize(nameL.size() - wcslen(suf)); saidDesktop = true; break; }
    for (const wchar_t* suf : { L" app", L" application", L" program", L" window", L" software" })
        if (endsWith(nameL, suf) && nameL.size() > wcslen(suf)) { nameO.resize(nameO.size() - wcslen(suf)); nameL.resize(nameL.size() - wcslen(suf)); break; }
    nameO = trimStr(nameO); nameL = trimStr(nameL);
    if (nameL.empty()) return false;
    if (anyWord(nameL, { L"song", L"songs", L"track", L"tracks", L"music", L"tune", L"playlist" })) return false;     // "go back to the previous song" is about playback
    // verbs that can't mean "open" when the object is a sentence
    const bool soft = (verb == L"show" || verb == L"check" || verb == L"view" || verb == L"display" || verb == L"access" || verb == L"pull up" || verb == L"bring up" || verb == L"get me to");
    const bool focusVerb = (verb == L"switch to" || verb == L"focus" || verb == L"focus on" || verb == L"jump to" || verb == L"alt tab to" || verb == L"go back to");

    // Reminders / Mission Control (programs built into this exe)
    if (nameL == L"reminders" || nameL == L"reminder" || nameL == L"my reminders") { out = mk(L"reminder.show"); return true; }
    if (nameL == L"mission control" || nameL == L"spaces" || nameL == L"mission control app") { out = mk(L"builtin.open"); out.a[L"name"] = L"mission control"; return true; }
    if (nameL == L"notes" || nameL == L"my notes") { out = mk(L"note.show"); return true; }

    // places, folders and Windows settings pages
    if (const PlaceDef* p = findPlace(nameL)) {
        if (!(soft && nameL.size() <= 3)) {
            out = mk(L"uri.open"); out.a[L"uri"] = p->uri; out.a[L"msg"] = L"Opening " + std::wstring(p->label) + L"."; return true;
        }
    }
    // web addresses
    if (const std::wstring web = asWebAddress(nameO); !web.empty()) {
        out = mk(L"uri.open"); out.a[L"uri"] = web; out.a[L"msg"] = L"Opening " + trimStr(nameO) + L"."; return true;
    }
    // well-known websites (apps first for things like Spotify/Discord)
    if (const SiteDef* s = findSite(nameL)) {
        if ((s->appFirst || saidDesktop) && !saidWebsite) {
            out = mk(L"open.any"); out.a[L"name"] = nameO; out.a[L"url"] = s->url; out.a[L"appFirst"] = L"1"; if (focusVerb) out.a[L"prefer"] = L"window"; out.conf = 0.8; return true;
        }
        out = mk(L"uri.open"); out.a[L"uri"] = s->url; out.a[L"msg"] = L"Opening " + nameO + L"."; return true;
    }
    if (soft && !focusVerb) {
        // "show me X": could be an app, a window or a file
        out = mk(L"open.any"); out.a[L"name"] = nameO; out.a[L"soft"] = L"1"; out.conf = 0.55; return true;
    }
    out = mk(L"open.any");
    out.a[L"name"] = nameO;
    if (focusVerb) out.a[L"prefer"] = L"window";
    out.conf = (verb == L"open" || verb == L"launch" || verb == L"start") ? 0.7 : 0.6;
    return true;
}

inline bool h_files(const Ctx& c, Intent& out) {
    const std::wstring& l = c.t.l;
    ASSIST_RX(findRx, LR"rx((find|locate|look for|search(?: my (?:computer|pc|laptop|files|documents|disk|drive|folders))?(?: for)?|where(?:'s| is| are)|whats the location of|get|fetch|grab|show|open|pull up|bring up|dig up)\s+(?:me\s+)?(?:up\s+)?(.+))rx");
    ASSIST_RX(onPc, LR"rx(search\s+(?:my\s+|the\s+)?(?:computer|pc|laptop|files|documents|disk|drive|folders)\s+for\s+(.+))rx");
    ASSIST_RX(fileish, LR"rx(.*\b(?:file|files|document|documents|pdf|pdfs|doc|docx|spreadsheet|excel|presentation|powerpoint|slides|image|picture|photo|screenshot|screenshots|video|song|mp3|zip|invoice|resume|cv|receipt|report|essay|notes|download|downloads|latest|newest|most recent)\b.*)rx");
    std::wsmatch m;
    if (std::regex_match(l, m, onPc)) {
        const FileQuery q = parseFileQuery(lowerStr(c.g(m, 1)));
        out = mk(L"file.find");
        out.a[L"q"] = joinList(q.tokens, L" "); out.a[L"exts"] = joinList(q.exts, L","); out.a[L"newest"] = q.newest ? L"1" : L"0";
        out.a[L"since"] = itow(q.sinceDays); out.a[L"root"] = q.root; out.a[L"dirs"] = q.dirsOnly ? L"1" : L"0"; out.a[L"mode"] = L"find";
        return true;
    }
    if (!std::regex_match(l, m, findRx)) return false;
    const std::wstring verb = c.gl(m, 1);
    const std::wstring restL = c.gl(m, 2);
    {   // "open downloads" / "show my documents folder" are places, not files
        std::wstring pl = restL;
        for (const wchar_t* p : { L"my ", L"the " }) if (startsWith(pl, p)) pl = pl.substr(wcslen(p));
        if (findPlace(pl)) return false;
    }
    const bool webSignal = anyWord(restL, { L"online", L"web", L"internet", L"google", L"youtube", L"wikipedia" }) && !anyWord(restL, { L"file", L"files" });
    const bool openish = (verb == L"get" || verb == L"fetch" || verb == L"grab" || verb == L"open" || verb == L"pull up" || verb == L"bring up" || verb == L"show" || verb == L"dig up");
    const bool findish = !openish;
    if (webSignal) return false;
    if (startsWith(verb, L"search") && !std::regex_match(restL, fileish)) return false;       // "search for X" is a web search
    if (restL.find(L"near me") != std::wstring::npos || restL.find(L"nearby") != std::wstring::npos || restL.find(L"nearest") != std::wstring::npos) return false;
    if (findish && !std::regex_match(restL, fileish) && tokenize(restL).size() > 3) return false;
    if (!std::regex_match(restL, fileish) && !(findish && verb != L"where is" && verb != L"where's" && verb != L"where are")) return false;
    if (openish && !std::regex_match(restL, fileish)) return false;     // "open spotify" belongs to h_open
    if ((verb == L"where is" || verb == L"where's" || verb == L"where are") && !std::regex_match(restL, fileish) && restL.find(L"my ") == std::wstring::npos) return false;   // "where is Paris" -> maps
    const FileQuery q = parseFileQuery(restL);
    if (q.tokens.empty() && q.exts.empty() && !q.newest && q.sinceDays < 0) return false;
    out = mk(L"file.find");
    out.a[L"q"] = joinList(q.tokens, L" ");
    out.a[L"exts"] = joinList(q.exts, L",");
    out.a[L"newest"] = q.newest ? L"1" : L"0";
    out.a[L"since"] = itow(q.sinceDays);
    out.a[L"root"] = q.root;
    out.a[L"dirs"] = q.dirsOnly ? L"1" : L"0";
    out.a[L"mode"] = openish ? L"open" : L"find";
    out.conf = 0.85;
    return true;
}

inline bool h_web(const Ctx& c, Intent& out) {
    const std::wstring& l = c.t.l;
    auto openUrl = [&](const std::wstring& url, const std::wstring& msg) { out = mk(L"uri.open"); out.a[L"uri"] = url; out.a[L"msg"] = msg; };
    ASSIST_RX(s1, LR"rx((?:search|look|find|check|google|bing)\s*(?:up\s+|for\s+)?(.+?)\s+(?:on|in|at|using|with)\s+(google|bing|youtube|github|amazon|wikipedia|reddit|duckduckgo|maps|google maps|stackoverflow|stack overflow|imdb|spotify|google images|google scholar|scholar))rx");
    ASSIST_RX(s2, LR"rx((?:search|look up|lookup|google|bing|find|check)\s+(?:the\s+)?(google|bing|youtube|github|amazon|wikipedia|reddit|duckduckgo|maps|google maps|stackoverflow|stack overflow|imdb|web|internet|images?|news|scholar)\s+for\s+(.+))rx");
    ASSIST_RX(s3, LR"rx((?:search|look up|lookup|google|bing|duck ?duck ?go|ask google|web search)\s+(?:for\s+|up\s+|about\s+)?(.+))rx");
    ASSIST_RX(s4, LR"rx((?:search|find|look up|lookup|look for)\s+(.+?)\s+(?:online|on the web|on the internet))rx");
    ASSIST_RX(s5, LR"rx((?:youtube|yt)\s+(?:search\s+)?(?:for\s+)?(.+))rx");
    ASSIST_RX(weather, LR"rx(.*\b(?:weather|forecast|temperature outside|will it rain|is it (?:going to )?rain(?:ing)?|rain today|how hot is it|how cold is it|is it cold|is it hot)\b(?:.*?\bin\s+([a-z .'-]+))?.*)rx");
    ASSIST_RX(dirs, LR"rx((?:get\s+)?(?:directions?|navigate|navigation|route)\s+(?:to|for)\s+(.+)|(?:navigate|take me|drive me|walk me|bike me)\s+to\s+(.+)|how (?:do i|can i|to) get\s+to\s+(.+))rx");
    ASSIST_RX(mapq, LR"rx((?:show|find|open|get|pull up)\s+(?:me\s+)?(?:a\s+)?(?:map|maps)\s+(?:of|for|to)\s+(.+)|map of\s+(.+))rx");
    ASSIST_RX(nearRx, LR"rx((?:find\s+(?:me\s+)?(?:an?\s+|the\s+)?|show me\s+(?:an?\s+|the\s+)?|where(?:'s| is)\s+(?:the\s+)?)?(.*\b(?:near me|nearby|near here|nearest|closest|around here|around me)\b.*))rx");
    ASSIST_RX(whereIs, LR"rx(where(?:'s| is| are)\s+(?:the\s+)?(.+))rx");
    ASSIST_RX(trans, LR"rx((?:translate\s+(.+?)\s+(?:to|into|in)\s+([a-z]+)|how (?:do (?:you|i) )?say\s+(.+?)\s+in\s+([a-z]+)|what(?:'s| is)\s+(.+?)\s+in\s+([a-z]+)))rx");
    ASSIST_RX(define, LR"rx((?:define|definition of|meaning of|what(?:'s| is) the (?:meaning|definition) of|what does (.+?) mean|synonyms? (?:for|of)|etymology of)\s*(.*))rx");
    ASSIST_RX(images, LR"rx((?:show me |find |get |search for )?(?:pictures?|photos?|images?|pics?) of (.+))rx");
    ASSIST_RX(news, LR"rx((?:(?:show|get|what(?:'s| is)|read|open) (?:me )?(?:the )?)?(?:latest |top |today's )?news(?: about| on| for)?\s*(.*))rx");
    ASSIST_RX(mail, LR"rx((?:send|write|compose|draft|create|new|start)\s+(?:an?\s+|another\s+)?(?:e-?mail|mail)\b(.*)|e-?mail\s+(.+))rx");
    ASSIST_RX(question, LR"rx((?:what|who|whom|whose|when|where|why|how|which|is|are|was|were|do|does|did|can|could|should|will|would|tell me|explain|describe|compare|list|give me|show me)\b.+)rx");
    std::wsmatch m;

    if (std::regex_match(l, m, trans)) {
        const std::wstring src = !c.g(m, 1).empty() ? c.g(m, 1) : !c.g(m, 3).empty() ? c.g(m, 3) : c.g(m, 5);
        const std::wstring lang = !c.gl(m, 2).empty() ? c.gl(m, 2) : !c.gl(m, 4).empty() ? c.gl(m, 4) : c.gl(m, 6);
        if (const wchar_t* code = languageCode(lang)) {
            openUrl(L"https://translate.google.com/?sl=auto&tl=" + std::wstring(code) + L"&text=" + urlEncode(src) + L"&op=translate", L"Opening the translation to " + lang + L".");
            return true;
        }
    }
    bool firstForm = std::regex_match(l, m, s1);
    if (firstForm || std::regex_match(l, m, s2)) {
        const bool first = firstForm;
        const std::wstring q = first ? c.g(m, 1) : c.g(m, 2);
        const std::wstring eng = first ? c.gl(m, 2) : c.gl(m, 1);
        std::wstring url = L"https://www.google.com/search?q=";
        if (eng == L"youtube") url = L"https://www.youtube.com/results?search_query=";
        else if (eng == L"github") url = L"https://github.com/search?q=";
        else if (eng == L"amazon") url = L"https://www.amazon.com/s?k=";
        else if (eng == L"wikipedia") url = L"https://en.wikipedia.org/w/index.php?search=";
        else if (eng == L"reddit") url = L"https://www.reddit.com/search/?q=";
        else if (eng == L"duckduckgo") url = L"https://duckduckgo.com/?q=";
        else if (eng == L"bing") url = L"https://www.bing.com/search?q=";
        else if (eng == L"maps" || eng == L"google maps") url = L"https://www.google.com/maps/search/?api=1&query=";
        else if (eng == L"stackoverflow" || eng == L"stack overflow") url = L"https://stackoverflow.com/search?q=";
        else if (eng == L"imdb") url = L"https://www.imdb.com/find/?q=";
        else if (eng == L"spotify") url = L"https://open.spotify.com/search/";
        else if (eng == L"images" || eng == L"image" || eng == L"google images") url = L"https://www.google.com/search?tbm=isch&q=";
        else if (eng == L"news") url = L"https://news.google.com/search?q=";
        else if (eng == L"scholar" || eng == L"google scholar") url = L"https://scholar.google.com/scholar?q=";
        openUrl(url + urlEncode(q), L"Searching " + (eng.empty() || eng == L"web" || eng == L"internet" ? std::wstring(L"the web") : eng) + L" for \"" + q + L"\".");
        return true;
    }
    if (std::regex_match(l, m, s4) || std::regex_match(l, m, s5)) { openUrl(std::wstring(startsWith(l, L"y") ? L"https://www.youtube.com/results?search_query=" : L"https://www.google.com/search?q=") + urlEncode(c.g(m, 1)), L"Searching for \"" + c.g(m, 1) + L"\"."); return true; }
    if (std::regex_match(l, m, weather)) {
        const std::wstring place = trimStr(c.g(m, 1));
        openUrl(L"https://www.google.com/search?q=" + urlEncode(L"weather" + (place.empty() ? L"" : L" in " + place)), L"Opening the weather" + (place.empty() ? std::wstring() : L" for " + place) + L" (I need the internet for that).");
        return true;
    }
    if (std::regex_match(l, m, dirs)) {
        const std::wstring dest = !c.g(m, 1).empty() ? c.g(m, 1) : !c.g(m, 2).empty() ? c.g(m, 2) : c.g(m, 3);
        openUrl(L"https://www.google.com/maps/dir/?api=1&destination=" + urlEncode(dest), L"Getting directions to " + dest + L".");
        return true;
    }
    if (std::regex_match(l, m, mapq)) {
        const std::wstring q = !c.g(m, 1).empty() ? c.g(m, 1) : c.g(m, 2);
        openUrl(L"https://www.google.com/maps/search/?api=1&query=" + urlEncode(q), L"Opening a map of " + q + L".");
        return true;
    }
    if (std::regex_match(l, m, nearRx)) {
        std::wstring q = c.g(m, 1);
        openUrl(L"https://www.google.com/maps/search/" + urlEncode(q), L"Looking for \"" + q + L"\" on the map.");
        return true;
    }
    if (std::regex_match(l, m, define)) {
        std::wstring w = !c.g(m, 1).empty() ? c.g(m, 1) : c.g(m, 2);
        if (!trimStr(w).empty()) { openUrl(L"https://www.google.com/search?q=" + urlEncode(L"define " + w), L"Looking up \"" + w + L"\"."); return true; }
    }
    if (std::regex_match(l, m, images)) { openUrl(L"https://www.google.com/search?tbm=isch&q=" + urlEncode(c.g(m, 1)), L"Searching images of " + c.g(m, 1) + L"."); return true; }
    if (std::regex_match(l, m, news)) {
        const std::wstring q = trimStr(c.g(m, 1));
        openUrl(q.empty() ? L"https://news.google.com" : L"https://news.google.com/search?q=" + urlEncode(q), q.empty() ? L"Opening the news." : L"Opening news about " + q + L".");
        return true;
    }
    if (std::regex_match(l, m, mail)) {
        const std::wstring body = c.g(m, 1).empty() ? c.g(m, 2) : c.g(m, 1);
        const std::wstring bl = lowerStr(body);
        std::wstring to, subject, text;
        std::wsmatch n;
        static const std::wregex addr(L"([a-z0-9._%+\\-]+@[a-z0-9.\\-]+\\.[a-z]{2,})", std::wregex::ECMAScript);
        if (std::regex_search(bl, n, addr)) to = body.substr((size_t)n.position(1), (size_t)n.length(1));
        static const std::wregex subj(L"(?:about|regarding|re|subject(?: line)?|titled)\\s+(.+?)(?=\\s+(?:saying|that says|says|with the message|body|message)\\b|$)", std::wregex::ECMAScript);
        if (std::regex_search(bl, n, subj)) subject = body.substr((size_t)n.position(1), (size_t)n.length(1));
        static const std::wregex msgx(L"(?:saying|that says|says|with the message|body|message)\\s+(.+)$", std::wregex::ECMAScript);
        if (std::regex_search(bl, n, msgx)) text = body.substr((size_t)n.position(1), (size_t)n.length(1));
        std::wstring url = L"mailto:" + to + L"?subject=" + urlEncode(subject) + L"&body=" + urlEncode(text);
        // urlEncode writes spaces as '+', which mail clients show literally; use %20 here
        url = replaceAll(url, L"+", L"%20");
        openUrl(url, to.empty() ? L"Opening a new email. (I don't have your contacts, so add the address.)" : L"Opening an email to " + to + L".");
        return true;
    }
    if (std::regex_match(l, m, whereIs)) {
        if (l.find(L" my ") == std::wstring::npos) {
            openUrl(L"https://www.google.com/maps/search/?api=1&query=" + urlEncode(c.g(m, 1)), L"Looking up " + c.g(m, 1) + L" on the map.");
            return true;
        }
    }
    if (std::regex_match(l, m, s3)) {
        const std::wstring q = trimStr(c.g(m, 1));
        if (!q.empty()) { openUrl(L"https://www.google.com/search?q=" + urlEncode(q), L"Searching for \"" + q + L"\"."); return true; }
    }
    (void)question;   // plain questions are judged by h_webq (only real knowledge questions are searched, never a misunderstood command)
    return false;
}

// ---------------------------------------------------------------------------------------------------------------------
//  keyboard: "press win + up", "ctrl shift esc", "type hello"
// ---------------------------------------------------------------------------------------------------------------------
inline bool keyToken(const std::wstring& t, std::wstring& canon) {
    static const std::map<std::wstring, std::wstring> m = {
        { L"ctrl", L"ctrl" }, { L"control", L"ctrl" }, { L"alt", L"alt" }, { L"shift", L"shift" }, { L"win", L"win" }, { L"windows", L"win" }, { L"super", L"win" },
        { L"cmd", L"win" }, { L"command", L"win" }, { L"up", L"up" }, { L"down", L"down" }, { L"left", L"left" }, { L"right", L"right" }, { L"enter", L"enter" },
        { L"return", L"enter" }, { L"esc", L"esc" }, { L"escape", L"esc" }, { L"tab", L"tab" }, { L"space", L"space" }, { L"spacebar", L"space" },
        { L"backspace", L"backspace" }, { L"delete", L"delete" }, { L"del", L"delete" }, { L"home", L"home" }, { L"end", L"end" }, { L"pageup", L"pageup" },
        { L"pagedown", L"pagedown" }, { L"insert", L"insert" }, { L"printscreen", L"printscreen" }, { L"prtsc", L"printscreen" } };
    const auto it = m.find(t);
    if (it != m.end()) { canon = it->second; return true; }
    if (t.size() == 1 && std::iswalnum((wint_t)t[0])) { canon = t; return true; }
    if (t.size() >= 2 && t.size() <= 3 && t[0] == L'f' && std::iswdigit((wint_t)t[1]) && (t.size() == 2 || std::iswdigit((wint_t)t[2]))) {
        const int n = std::stoi(t.substr(1));
        if (n >= 1 && n <= 24) { canon = t; return true; }
    }
    return false;
}
inline bool isModifierToken(const std::wstring& t) { return t == L"ctrl" || t == L"alt" || t == L"shift" || t == L"win"; }
// "win + up" / "ctrl shift esc" -> "win+up" / "ctrl+shift+esc"; false if any word is not a key
inline bool parseKeyCombo(std::wstring s, std::wstring& canon) {
    s = lowerStr(s);
    for (const auto& p : std::vector<std::pair<const wchar_t*, const wchar_t*>>{ { L"page up", L"pageup" }, { L"page down", L"pagedown" }, { L"print screen", L"printscreen" },
                                                                                  { L"windows key", L"win" }, { L"win key", L"win" }, { L"control key", L"ctrl" } })
        s = replaceAll(s, p.first, p.second);
    std::vector<std::wstring> toks;
    for (const auto& w : wordsOf(replaceAll(s, L"+", L" "))) {
        if (w == L"the" || w == L"key" || w == L"keys" || w == L"button" || w == L"and" || w == L"then" || w == L"shortcut" || w == L"combo" || w == L"plus" || w == L"arrow" || w == L"arrows") continue;
        std::wstring c;
        if (!keyToken(w, c)) return false;
        toks.push_back(c);
    }
    if (toks.empty() || toks.size() > 5) return false;
    size_t mods = 0;
    for (const auto& t : toks) if (isModifierToken(t)) ++mods;
    if (mods == toks.size() && toks.size() > 1 && !(toks.size() == 2 && toks[0] == L"ctrl" && toks[1] == L"alt")) { /* modifiers only: still fine ("ctrl alt") */ }
    canon.clear();
    for (size_t i = 0; i < toks.size(); ++i) canon += (i ? L"+" : L"") + toks[i];
    return true;
}

inline bool h_keys(const Ctx& c, Intent& out) {
    const std::wstring& l = c.t.l;
    ASSIST_RX(pressRx, LR"rx((?:press|hit|push|tap|send|use|trigger|perform|simulate|do|run|try|input)\s+(?:the\s+)?(?:keyboard\s+)?(?:keys?\s+|shortcut\s+|combo\s+|hotkey\s+)?(.+))rx");
    ASSIST_RX(typeRx, LR"rx((?:type|type out|type in|key in)\s+(.+))rx");
    std::wsmatch m;
    std::wstring canon;
    if (std::regex_match(l, m, typeRx) && c.gl(m, 1).compare(0, 3, L"of ") != 0) {
        std::wstring text = trimStr(c.g(m, 1));
        if (text.size() >= 2 && ((text.front() == L'"' && text.back() == L'"') || (text.front() == L'\'' && text.back() == L'\''))) text = text.substr(1, text.size() - 2);
        if (!text.empty()) { out = mk(L"keys.type", 0.8); out.a[L"text"] = text; return true; }
    }
    {   // what people mean by a shortcut, when they say it in words
        static const struct { const wchar_t* phrases; const wchar_t* combo; const wchar_t* msg; } sc[] = {
            { L"copy|copy that|copy this|copy selection", L"ctrl+c", L"Copied the selection." }, { L"paste|paste it|paste that|paste here", L"ctrl+v", L"Pasted." },
            { L"cut|cut that|cut this", L"ctrl+x", L"Cut it." }, { L"select all|select everything", L"ctrl+a", L"Selected everything." },
            { L"save|save this|save it|save the file|save file|save that", L"ctrl+s", L"Saved." }, { L"redo|redo that", L"ctrl+y", L"Redid it." },
            { L"refresh|reload|refresh the page|reload the page|refresh this|reload this|refresh page|reload page", L"f5", L"Refreshing." },
            { L"new tab|open a new tab|open new tab|new browser tab", L"ctrl+t", L"New tab." }, { L"close tab|close this tab|close the tab|close current tab", L"ctrl+w", L"Closed the tab." },
            { L"reopen tab|reopen closed tab|restore tab|reopen the tab|reopen last tab|bring back the tab", L"ctrl+shift+t", L"Reopened the tab." },
            { L"next tab|switch tab|go to next tab|next browser tab", L"ctrl+tab", L"Next tab." }, { L"previous tab|prev tab|last tab|go to previous tab|tab before", L"ctrl+shift+tab", L"Previous tab." },
            { L"find on page|find in page|search this page|search the page|find on this page", L"ctrl+f", L"Opened find." }, { L"print this|print page|print it|print the page", L"ctrl+p", L"Opened print." },
            { L"new window|open a new window", L"ctrl+n", L"New window." }, { L"switch windows|switch window|next window|alt tab|switch app|switch apps|switch to the other window|cycle windows", L"alt+tab", L"Switched windows." },
            { L"go back a page|back a page|go back one page|previous page|go to the previous page|go back a webpage|browser back", L"alt+left", L"Went back." },
            { L"forward a page|go forward a page|next page|go forward one page|browser forward", L"alt+right", L"Went forward." },
            { L"clipboard history|show clipboard history|open clipboard history", L"win+v", L"Opened clipboard history." },
            { L"zoom in on the page|zoom the page in", L"ctrl+scroll", L"" }, { L"enter|press enter|hit enter|submit", L"enter", L"Pressed Enter." }, { L"escape|hit escape|press escape|esc", L"esc", L"Pressed Escape." },
        };
        for (const auto& e : sc) {
            if (!*e.msg) continue;
            if (listHas(e.phrases, l)) { out = mk(L"keys.press", 0.85); out.a[L"combo"] = e.combo; out.a[L"msg"] = e.msg; return true; }
        }
    }
    if (std::regex_match(l, m, pressRx) && parseKeyCombo(c.gl(m, 1), canon)) { out = mk(L"keys.press", 0.85); out.a[L"combo"] = canon; return true; }
    if (parseKeyCombo(l, canon) && canon.find(L'+') != std::wstring::npos) {      // bare combo that has a modifier: "alt tab", "win d"
        bool mod = false;
        for (const auto& w : wordsOf(l)) { std::wstring k; if (keyToken(w, k) && isModifierToken(k)) mod = true; }
        if (mod) { out = mk(L"keys.press", 0.75); out.a[L"combo"] = canon; return true; }
    }
    return false;
}

// ---------------------------------------------------------------------------------------------------------------------
//  frames: understand a request by what it is ABOUT and what is wanted, not by its exact wording. It looks for an action
//  idea (more / less / next / pause / maximize ...), an object idea (the song, the sound, the screen, a window, "it") and the
//  last few things said, and puts them together. Runs after the exact-phrase handlers, before giving up.
// ---------------------------------------------------------------------------------------------------------------------
inline Intent invertIntent(const Intent& a) {
    Intent b = a;
    static const std::pair<const wchar_t*, const wchar_t*> pairs[] = {
        { L"volume.up", L"volume.down" }, { L"brightness.up", L"brightness.down" }, { L"media.next", L"media.prev" }, { L"media.play", L"media.pause" },
        { L"window.maximize", L"window.restore" }, { L"window.minimize", L"window.restore" }, { L"volume.mute", L"volume.unmute" }, { L"theme.dark", L"theme.light" } };
    for (const auto& p : pairs) {
        if (a.kind == p.first) { b.kind = p.second; return b; }
        if (a.kind == p.second) { b.kind = p.first; return b; }
    }
    return Intent();
}

inline bool h_frame(const Ctx& c, Intent& out) {
    const std::vector<std::wstring> w = wordsOf(dropPhrasalUp(c.t.l));
    if (w.empty() || w.size() > 14) return false;
    auto has = [&](std::initializer_list<const wchar_t*> s) { return hasAny(w, s); };
    Memory& mem = memory();
    const std::wstring topic = mem.topic();

    const bool upW = hasAny(wordsOf(c.t.l), { L"up", L"raise", L"increase", L"boost", L"louder", L"higher", L"crank", L"bump", L"amplify", L"more" });
    const bool downW = has({ L"down", L"lower", L"decrease", L"reduce", L"quieter", L"softer", L"drop", L"lessen", L"quiet", L"less" });
    const bool objMedia = has({ L"song", L"songs", L"music", L"track", L"tracks", L"tune", L"tunes", L"playlist", L"playback", L"podcast", L"album" });
    const bool objVol = has({ L"volume", L"sound", L"loudness", L"speaker", L"speakers", L"audio", L"noise" });
    const bool objBright = has({ L"brightness", L"bright", L"brighter", L"dimmer", L"dim" }) || (has({ L"screen", L"display", L"monitor" }) && (upW || downW) && !has({ L"window", L"windows" }));
    const bool objWin = has({ L"window", L"windows", L"app", L"program", L"application" });
    const bool pron = has({ L"it", L"this", L"that", L"them", L"one" });
    const bool mediaCtx = pron && topic == L"media";

    auto amount = [&](int def) {
        for (const auto& x : w) if (!x.empty() && std::iswdigit((wint_t)x[0])) return std::clamp(std::stoi(x), 1, 100);
        if (has({ L"bit", L"little", L"slightly", L"touch", L"notch" })) return 5;
        if (has({ L"lot", L"much", L"way", L"massively", L"loads" })) return 25;
        return def;
    };

    // ---- windows: maximize / minimize / restore / close / snap, of a named app, "it", or the one in front.
    //      Checked first: "size it up" and "make it bigger" are about a window, never about the volume.
    const bool sizeUp = has({ L"size", L"blow", L"scale", L"zoom" }) && hasAny(wordsOf(c.t.l), { L"up", L"bigger", L"larger" });
    const bool full = has({ L"maximize", L"maximise", L"fullscreen", L"enlarge", L"expand" }) || sizeUp || (has({ L"full" }) && has({ L"screen" })) ||
                      (has({ L"bigger", L"larger" }) && (objWin || pron) && !objVol && !objMedia);
    const bool mini = has({ L"minimize", L"minimise", L"shrink", L"hide" });
    const bool rest = has({ L"restore", L"unminimize", L"unminimise", L"unhide" });
    const bool clos = has({ L"close", L"dismiss" });
    const bool snap = has({ L"snap", L"dock", L"tile", L"move", L"put", L"push", L"send" }) && has({ L"left", L"right" });
    if (full || mini || rest || clos || snap) {
        std::wstring name;
        static const wchar_t* stop[] = { L"the", L"a", L"an", L"my", L"this", L"that", L"it", L"them", L"one", L"window", L"windows", L"app", L"apps", L"program", L"application",
            L"for", L"me", L"and", L"to", L"of", L"on", L"screen", L"full", L"make", L"fill", L"whole", L"entire", L"all", L"maximize", L"maximise", L"fullscreen", L"enlarge", L"expand",
            L"bigger", L"larger", L"minimize", L"minimise", L"shrink", L"hide", L"restore", L"unminimize", L"unminimise", L"unhide", L"close", L"dismiss", L"snap", L"dock", L"tile",
            L"move", L"put", L"push", L"send", L"left", L"right", L"side", L"half", L"back", L"up", L"down", L"again", L"size", L"blow", L"scale", L"zoom", L"in", L"out", L"over" };
        for (const auto& x : w) {
            bool skip = isFillerWord(x);
            for (const wchar_t* s2 : stop) if (x == s2) { skip = true; break; }
            if (!skip) name += (name.empty() ? L"" : L" ") + x;
        }
        if (name.empty() && topic == L"window") name = mem.subject();
        const wchar_t* kind = snap ? L"window.snap" : full ? L"window.maximize" : mini ? L"window.minimize" : rest ? L"window.restore" : L"window.close";
        out = mk(kind, 0.7);
        if (!name.empty()) out.a[L"name"] = name;
        if (snap) out.a[L"side"] = has({ L"left" }) ? L"left" : L"right";
        if (pron) out.a[L"pron"] = L"1";
        return true;
    }

    // ---- more / less of something
    if (upW != downW && !objWin) {
        if (objBright || (topic == L"brightness" && !objVol && !objMedia)) { out = mk(upW ? L"brightness.up" : L"brightness.down", 0.7); out.a[L"amount"] = itow(amount(20)); return true; }
        if (objVol || objMedia || mediaCtx || topic == L"volume" || topic == L"media") {
            out = mk(upW ? L"volume.up" : L"volume.down", 0.7); out.a[L"amount"] = itow(amount(10)); return true;
        }
    }

    // ---- playback: next / previous / play / pause the song
    if (objMedia || mediaCtx || (topic == L"media" && has({ L"another", L"different", L"else" }))) {
        if (has({ L"next", L"skip", L"switch", L"change", L"swap", L"advance", L"another", L"different", L"else", L"forward" })) { out = mk(L"media.next", 0.7); return true; }
        if (has({ L"previous", L"prev", L"back", L"last", L"rewind", L"replay", L"before" })) { out = mk(L"media.prev", 0.7); return true; }
        if (has({ L"pause", L"stop", L"halt", L"freeze" })) { out = mk(L"media.pause", 0.7); return true; }
        if (has({ L"play", L"resume", L"continue", L"unpause", L"start" })) { out = mk(L"media.play", 0.7); return true; }
    }

    // ---- "again", "a bit more", "undo that", "the opposite"
    if (has({ L"undo", L"opposite", L"reverse" }) && w.size() <= 4) {
        const Intent inv = invertIntent(mem.lastAction);
        if (inv) { out = inv; out.conf = 0.7; return true; }
        if (has({ L"undo" })) { out = mk(L"keys.press", 0.6); out.a[L"combo"] = L"ctrl+z"; out.a[L"msg"] = L"Pressed undo (Ctrl+Z) in the window you were using."; return true; }
    }
    static const wchar_t* again[] = { L"again", L"repeat", L"more", L"once", L"same", L"further", L"extra", L"another" };
    static const wchar_t* filler[] = { L"again", L"repeat", L"more", L"once", L"time", L"one", L"same", L"do", L"that", L"it", L"a", L"bit", L"little", L"even", L"some", L"just", L"the",
        L"please", L"and", L"another", L"go", L"ahead", L"keep", L"going", L"lot", L"much", L"way", L"further", L"extra", L"then", L"this", L"thing" };
    bool anyAgain = false, allFiller = true;
    for (const auto& x : w) {
        bool f = false, ag = false;
        for (const wchar_t* s2 : filler) if (x == s2) { f = true; break; }
        for (const wchar_t* s2 : again) if (x == s2) { ag = true; break; }
        anyAgain = anyAgain || ag;
        if (!f) allFiller = false;
    }
    if (anyAgain && allFiller && mem.lastAction) { out = mem.lastAction; out.conf = 0.65; return true; }
    return false;
}

// ---------------------------------------------------------------------------------------------------------------------
//  app navigation: "go to my liked songs", "open my youtube subscriptions": a page INSIDE an app or site, not the app itself
// ---------------------------------------------------------------------------------------------------------------------
struct NavDef { const wchar_t* phrases; const wchar_t* app; const wchar_t* uri; const wchar_t* web; const wchar_t* label; };
inline const std::vector<NavDef>& navTable() {
    static const std::vector<NavDef> v = {
        { L"liked songs|liked music|liked tracks|liked playlist|saved songs|favorite songs|favourite songs|my likes|liked", L"spotify", L"spotify:collection:tracks", L"https://open.spotify.com/collection/tracks", L"your Liked Songs" },
        { L"discord dms|direct messages|discord friends|friends list|dms", L"discord", L"discord://-/channels/@me", L"https://discord.com/channels/@me", L"your Discord DMs" },
        { L"subscriptions|subscription feed|youtube subscriptions", L"youtube", L"https://www.youtube.com/feed/subscriptions", L"", L"your YouTube subscriptions" },
        { L"liked videos|youtube likes", L"youtube", L"https://www.youtube.com/playlist?list=LL", L"", L"your liked videos" },
        { L"watch later", L"youtube", L"https://www.youtube.com/playlist?list=WL", L"", L"your Watch Later list" },
        { L"watch history|youtube history", L"youtube", L"https://www.youtube.com/feed/history", L"", L"your YouTube history" },
        { L"github notifications", L"github", L"https://github.com/notifications", L"", L"your GitHub notifications" },
        { L"pull requests|my prs|github prs", L"github", L"https://github.com/pulls", L"", L"your pull requests" },
        { L"github issues|my issues", L"github", L"https://github.com/issues", L"", L"your GitHub issues" },
    };
    return v;
}
inline bool h_appnav(const Ctx& c, Intent& out) {
    std::vector<std::wstring> w = wordsOf(c.t.l);
    if (w.size() < 2 || w.size() > 9) return false;
    std::wstring named;                                         // "... on spotify": the app they said
    if (w.size() >= 3 && (w[w.size() - 2] == L"on" || w[w.size() - 2] == L"in")) { named = w.back(); if (named == L"yt") named = L"youtube"; w.resize(w.size() - 2); }
    static const wchar_t* verbs[] = { L"open", L"go", L"pull", L"bring", L"show", L"take", L"jump", L"navigate", L"head", L"play", L"put", L"switch", L"get", L"load", L"start", L"launch", L"view", L"check", L"see", L"visit", L"find" };
    for (const auto& d : navTable()) {
        const std::wstring app = d.app;
        if (!named.empty() && named != app) continue;
        const std::wstring all = d.phrases;
        size_t pos = 0;
        while (pos <= all.size()) {
            size_t e = all.find(L'|', pos);
            if (e == std::wstring::npos) e = all.size();
            const std::vector<std::wstring> ph = wordsOf(all.substr(pos, e - pos));
            pos = e + 1;
            if (ph.empty() || ph.size() > w.size()) continue;
            for (size_t i = 0; i + ph.size() <= w.size(); ++i) {
                bool eq = true;
                for (size_t k = 0; k < ph.size(); ++k) if (w[i + k] != ph[k]) { eq = false; break; }
                if (!eq) continue;
                if (ph.size() == 1 && ph[0] == L"liked" && !(i + 1 < w.size() && (w[i + 1] == L"songs" || w[i + 1] == L"music"))) continue;
                if (i + ph.size() != w.size() && w.size() - (i + ph.size()) > 1) continue;      // nothing meaningful after it ("liked songs by drake" is a search)
                bool verbOk = (i == 0) && w.size() == ph.size();
                for (size_t k = 0; k < i && !verbOk; ++k) for (const wchar_t* v : verbs) if (w[k] == v) verbOk = true;
                if (!verbOk) continue;
                out = mk(L"app.goto", 0.85);
                out.a[L"name"] = d.app; out.a[L"uri"] = d.uri; out.a[L"label"] = d.label;
                if (*d.web) out.a[L"web"] = d.web;
                return true;
            }
        }
    }
    return false;
}

// ---------------------------------------------------------------------------------------------------------------------
//  social: reactions and remarks that are not requests. They get a short human answer, never a web search.
// ---------------------------------------------------------------------------------------------------------------------
inline bool hasPhrase(const std::wstring& l, std::initializer_list<const wchar_t*> ps) {
    const std::wstring padded = L" " + collapseSpaces(replaceAll(replaceAll(l, L",", L" "), L"'", L"")) + L" ";
    for (const wchar_t* p : ps) if (padded.find(L" " + std::wstring(p) + L" ") != std::wstring::npos) return true;
    return false;
}
inline bool h_social(const Ctx& c, Intent& out) {
    const std::vector<std::wstring> w = wordsOf(c.t.l);
    if (w.empty() || w.size() > 7) return false;
    const std::wstring& l = c.t.l;
    Memory& mem = memory();
    auto pick = [&](std::initializer_list<const wchar_t*> opts) { const wchar_t* const* b = opts.begin(); return std::wstring(b[randBetween(0, (int)opts.size() - 1)]); };
    auto one = [&](std::initializer_list<const wchar_t*> s) { return w.size() == 1 && hasAny(w, s); };

    if (hasPhrase(l, { L"what did you do", L"what did you just do", L"what happened", L"what was that", L"what did you say", L"why did you do that", L"why did that happen", L"what do you mean" }) || one({ L"huh", L"what" })) {
        if (!mem.turns.empty() && !mem.turns.back().reply.empty()) { out = say(L"Last, I told you: " + mem.turns.back().reply, 0.6); return true; }
        out = say(L"I haven't done anything yet. Tell me what you'd like.", 0.6); return true;
    }
    if (one({ L"why", L"how", L"hm", L"hmm" }) || hasPhrase(l, { L"how come", L"why not", L"but why" })) { out = say(L"Which part? Tell me what you'd like me to do.", 0.55); return true; }
    if (one({ L"wait", L"hold", L"hang", L"um", L"uh", L"oops", L"whoops", L"sorry", L"hmmm" }) || hasPhrase(l, { L"hold on", L"one sec", L"one second", L"give me a sec", L"give me a second", L"hang on", L"wait a sec", L"wait a second", L"let me think" })) {
        out = say(L"Okay, I'm here when you're ready.", 0.6); return true;
    }
    if (hasPhrase(l, { L"so hard", L"so difficult", L"took you long enough", L"about time", L"was that so hard" }) || (w.size() <= 3 && one({ L"finally" }))) { out = say(pick({ L"Fair. What's next?", L"Got there in the end. What's next?" }), 0.6); return true; }
    if (one({ L"holy", L"wow", L"whoa", L"damn", L"dang", L"omg", L"yay", L"woo", L"sick", L"nice", L"neat", L"awesome", L"wild", L"insane", L"crazy" }) || hasPhrase(l, { L"no way", L"oh wow", L"oh my god", L"holy cow", L"holy crap", L"nice one", L"well done", L"good job", L"good bot", L"good boy", L"that works", L"that worked", L"works great", L"works now", L"love it", L"thats great", L"that is great", L"you got it" })) {
        out = say(pick({ L"Right? Anything else you need?", L"Glad that worked. What's next?", L"You got it." }), 0.6); return true;
    }
    if (one({ L"lol", L"lmao", L"haha", L"hehe", L"rofl", L"lmfao" }) || hasPhrase(l, { L"thats funny", L"that is funny", L"so funny" })) { out = say(pick({ L"Ha. What's next?", L"Glad you liked it." }), 0.6); return true; }
    if (hasPhrase(l, { L"appreciate it", L"much appreciated", L"thanks a lot", L"thank you so much", L"cheers", L"ty" })) { out = say(L"Anytime.", 0.6); return true; }
    if (hasPhrase(l, { L"wtf", L"this sucks", L"you suck", L"so stupid", L"too stupid", L"you are dumb", L"youre dumb", L"that didnt work", L"thats wrong", L"that is wrong", L"not that one", L"no not that", L"not that" }) ||
        (w.size() <= 3 && hasPhrase(l, { L"useless", L"not working", L"doesnt work", L"didnt work", L"wrong", L"ugh", L"broken", L"stupid", L"dumb", L"annoying", L"come on", L"seriously", L"really" }))) {
        out = say(L"Sorry about that. Tell me again what you wanted, in whatever words you like, and I'll try again.", 0.6); return true;
    }
    if (one({ L"bye", L"goodbye", L"cya", L"later", L"goodnight", L"gn" }) || hasPhrase(l, { L"see you", L"see ya", L"talk later", L"good night", L"catch you later" })) { out = say(L"See you.", 0.6); return true; }
    if (hasAny(w, { L"undo", L"again", L"repeat" }) && w.size() <= 3 && !mem.lastAction) {
        out = say(w[0] == L"undo" ? L"There's nothing to undo yet." : L"I haven't done anything yet that I could repeat.", 0.6); return true;
    }
    // something said TO the assistant that is not a request: "are you serious", "do you even work", "did you hear me"
    if ((w[0] == L"are" || w[0] == L"do" || w[0] == L"did" || w[0] == L"is" || w[0] == L"were" || w[0] == L"have") && hasAny(w, { L"you", L"your", L"u" }) && w.size() <= 6) {
        out = say(L"I'm a local assistant that runs on your PC, so I'm best at doing things: opening apps, windows, volume, keys, reminders. What do you want done?", 0.55); return true;
    }
    return false;
}

// ---------------------------------------------------------------------------------------------------------------------
//  real knowledge questions go to the web (and say so). Nothing else does.
// ---------------------------------------------------------------------------------------------------------------------
inline bool isWebQuestion(const std::wstring& lraw, bool qmark) {
    const std::vector<std::wstring> w = wordsOf(lraw);
    if (w.size() < 3) return false;
    if (hasAny(w, { L"you", L"your", L"yours", L"u", L"ur", L"yourself" })) return false;                          // said to the assistant, not a question about the world
    for (size_t i = 0; i < w.size() && i < 3; ++i) if (hasAny({ w[i] }, { L"it", L"that", L"this", L"they", L"he", L"she" }) && i > 0) return false;   // "why is it so slow", "what is that"
    std::wstring f = w[0];
    f.erase(std::remove(f.begin(), f.end(), L'\''), f.end());
    if (f == L"what" || f == L"whats" || f == L"who" || f == L"whom" || f == L"whose" || f == L"when" || f == L"where" || f == L"wheres" || f == L"which" || f == L"how" || f == L"why") return true;
    if (f == L"tell" || f == L"explain" || f == L"describe" || f == L"compare") return w.size() >= 3 && !(f == L"tell" && w.size() > 1 && w[1] == L"me" && w.size() < 4);
    if (qmark && w.size() >= 4 && (f == L"is" || f == L"are" || f == L"was" || f == L"were" || f == L"does" || f == L"do" || f == L"did" || f == L"can" || f == L"could" || f == L"should" || f == L"will" || f == L"would")) return true;
    return false;
}
inline bool h_webq(const Ctx& c, Intent& out) {
    if (!isWebQuestion(c.t.l, c.t.question)) return false;
    out = mk(L"uri.open", 0.55);
    out.a[L"uri"] = L"https://www.google.com/search?q=" + urlEncode(c.t.o);
    out.a[L"msg"] = L"That's a general-knowledge question, so I searched the web for it.";
    return true;
}

using Handler = bool (*)(const Ctx&, Intent&);

inline Intent parseRaw(const Text& t, const LocalTime& now) {
    Ctx c{ t, now };
    static const Handler handlers[] = { h_chatter, h_math, h_timer_alarm, h_reminder, h_notes_clipboard, h_appnav, h_media, h_volume_brightness, h_system, h_info, h_files, h_open, h_keys, h_frame, h_social, h_web, h_webq };
    Intent out;
    for (Handler h : handlers) {
        Intent cand;
        if (h(c, cand) && cand) { out = cand; break; }
    }
    return out;
}

// ONE request, no splitting: the exact-phrase handlers, then the meaning frames, then a second chance with spelling fixed and
// reaction words ("nice, now pause") dropped.
inline Intent parseClause(const std::wstring& text, const LocalTime& now, bool fillFromMemory = true) {
    Text t = prepare(text);
    if (t.l.empty()) return Intent();
    Intent best = parseRaw(t, now);
    if (!best || best.conf < 0.5) {
        const Text fixed = fixTypos(t);
        if (fixed.l != t.l) {
            Intent alt = parseRaw(fixed, now);
            if (alt && alt.conf >= 0.8 && alt.conf > (best ? best.conf : 0.0)) best = alt;
        }
    }
    if (!best || best.kind == L"say") {                                    // "nice, now pause": try again without the reaction words in front
        Text r = t;
        bool any = false;
        for (int pass = 0; pass < 3; ++pass) {
            bool step = false;
            for (const wchar_t* p : softLeads()) if (stripPrefix(r, p)) { step = true; any = true; break; }
            if (!step) break;
        }
        if (any) { Intent alt = parseRaw(r, now); if (alt && alt.kind != L"say" && alt.conf >= 0.5) best = alt; }
    }
    const std::vector<std::wstring> words = wordsOf(t.l);
    const bool pron = hasAny(words, { L"it", L"that", L"this", L"them" });
    if (best && startsWith(best.kind, L"window.") && pron) best.a[L"pron"] = L"1";
    if (fillFromMemory) {                  // "it" is the thing we were just talking about: an app or window by name, never a leftover of the last sentence
        const std::wstring subj = memory().subject();
        if (best && startsWith(best.kind, L"window.") && best.get(L"name").empty() && !subj.empty() && pron && (best.kind != L"window.close" || memory().topic() == L"window"))
            best.a[L"name"] = subj;
    }
    if (best && best.kind == L"open.any" && inList(lowerStr(best.get(L"name")), { L"it", L"that", L"this", L"them", L"one" })) {
        if (!fillFromMemory) { best.a[L"pron"] = L"1"; return best; }       // inside a sequence the earlier step decides
        if (memory().subject().empty()) return Intent();
        best.a[L"name"] = memory().subject();
        best.a[L"prefer"] = L"window";
    }
    if ((!best || best.conf < 0.5) && plannerHook()) {
        Intent p;
        if (plannerHook()(t.o, now, p) && p) { p.conf = std::max(p.conf, 0.5); if (!best || p.conf > best.conf) best = p; }
    }
    return best;
}

// ---- compound requests: "open spotify and go to my liked songs", "pull up discord and size it up", "open notepad and type hello"
inline bool isStep(const Intent& i) { return i && i.kind != L"say" && i.kind != L"seq" && i.conf >= 0.5 && !isConsequential(i.kind); }
struct Cut { size_t pos, len; };
inline std::vector<Cut> cutPoints(const std::wstring& l) {
    static const wchar_t* seps[] = { L" and then ", L", and then ", L" and also ", L" and after that ", L" after that ", L", then ", L" then ", L", and ", L" and ", L" & ", L"; ", L" also ", L", " };
    std::vector<Cut> v;
    size_t quotes = 0;
    for (size_t i = 0; i < l.size(); ++i) {
        if (l[i] == L'"') ++quotes;
        if (quotes % 2) continue;
        for (const wchar_t* sp : seps) {
            const size_t n = wcslen(sp);
            if (l.compare(i, n, sp) == 0) { if (i > 0) v.push_back({ i, n }); i += n - 1; break; }
        }
    }
    return v;
}
inline bool leadVerbOf(const std::wstring& piece, std::wstring& verb) {
    const auto w = wordsOf(lowerStr(piece));
    if (w.empty()) return false;
    static const wchar_t* vs[] = { L"open", L"launch", L"start", L"close", L"quit", L"minimize", L"maximize", L"minimise", L"maximise", L"mute", L"pause", L"play", L"restore", L"put", L"move", L"snap", L"push", L"dock", L"tile", L"send" };
    for (const wchar_t* v : vs) if (w[0] == v) { verb = v; return true; }
    return false;
}
inline bool parseSeqRec(const std::wstring& s, const LocalTime& now, std::vector<Intent>& steps, int depth) {
    const std::wstring l = lowerStr(s);
    const auto cuts = cutPoints(l);
    for (const Cut& cut : cuts) {
        const std::wstring left = trimStr(s.substr(0, cut.pos)), right = trimStr(s.substr(cut.pos + cut.len));
        if (left.empty() || right.empty()) continue;
        Intent li = parseClause(left, now, false);
        if (!isStep(li)) continue;
        std::vector<Intent> rest;
        bool ok = depth < 3 && parseSeqRec(right, now, rest, depth + 1);
        if (!ok) {
            Intent ri = parseClause(right, now, false);
            std::wstring verb;
            if (!isStep(ri) && wordsOf(lowerStr(right)).size() <= 2 && (li.kind == L"open.any" || li.kind == L"app.close") && leadVerbOf(left, verb) && (verb == L"open" || verb == L"launch" || verb == L"start" || verb == L"close" || verb == L"quit"))
                ri = parseClause(verb + L" " + right, now, false);            // "open spotify and discord": the second one is opened too
            else if (!isStep(ri) && li.kind == L"window.snap" && wordsOf(lowerStr(right)).size() <= 6 && leadVerbOf(left, verb))
                ri = parseClause(verb + L" " + right, now, false);            // "put spotify on the left and discord on the right"
            if (isStep(ri)) { rest.clear(); rest.push_back(ri); ok = true; }
        }
        if (!ok) continue;
        steps.push_back(li);
        for (auto& r : rest) steps.push_back(r);
        return steps.size() <= 5;
    }
    return false;
}
// the thing an earlier step worked on is what "it" (or a missing name) means later in the same request
inline void threadSubject(std::vector<Intent>& steps) {
    std::wstring subject, prevUri;
    for (auto& st : steps) {
        const bool wantsName = ((startsWith(st.kind, L"window.") || startsWith(st.kind, L"keys.")) && st.get(L"name").empty()) || (st.kind == L"open.any" && st.has(L"pron"));
        if (wantsName && !subject.empty()) { st.a[L"name"] = subject; if (st.kind == L"open.any") st.a[L"prefer"] = L"window"; }
        st.a.erase(L"pron");
        if (st.kind == L"uri.open" && !prevUri.empty() && prevUri.find(L"youtube.com") != std::wstring::npos && st.get(L"uri").compare(0, 29, L"https://www.google.com/search") == 0) {
            const std::wstring q = st.get(L"uri").substr(st.get(L"uri").find(L"?q=") + 3);      // "open youtube and search for lofi": search THERE
            st.a[L"uri"] = L"https://www.youtube.com/results?search_query=" + q;
            st.a[L"msg"] = L"Searching YouTube.";
        }
        if (st.kind == L"uri.open") prevUri = st.get(L"uri");
        if ((startsWith(st.kind, L"window.") || st.kind == L"open.any" || st.kind == L"app.goto" || st.kind == L"app.close") && !st.get(L"name").empty()) subject = st.get(L"name");
    }
}
inline bool keepWhole(const Intent& i) {
    return i.kind == L"say" || i.kind == L"reminder.add" || i.kind == L"note.add" || i.kind == L"clipboard.copy" || i.kind == L"keys.type" || i.kind == L"music.play" ||
           i.kind == L"file.find" || i.kind == L"uri.open";
}

// text -> Intent. kind is empty when nothing matched. A request that is really several ("open spotify and go to my liked songs")
// becomes kind "seq" with the pieces in .steps.
inline Intent parse(const std::wstring& text, const LocalTime& now) {
    Intent whole = parseClause(text, now);
    whole.a.erase(L"pron");
    if (whole && keepWhole(whole) && whole.conf >= 0.7) return whole;
    if (cutPoints(lowerStr(text)).empty()) return whole;
    std::vector<Intent> steps;
    if (parseSeqRec(text, now, steps, 0) && steps.size() >= 2) {
        threadSubject(steps);
        Intent q = mk(L"seq", 0.8);
        q.steps = steps;
        return q;
    }
    return whole;
}

// One request is often parsed once per provider (the registry asks each of them). Cache the result for the same text, but only
// within one request: beginRequest() starts a new one, and the cache also expires after a second.
inline int& requestGeneration() { static int g = 0; return g; }
inline void beginRequest(const std::wstring& text = std::wstring()) { ++requestGeneration(); memory().pendingUser = text; }
inline Intent& parseCached(const std::wstring& text, const LocalTime& now) {
    static std::wstring lastText;
    static Intent lastIntent;
    static int lastGen = -1;
    static std::chrono::steady_clock::time_point lastAt;
    const auto t = std::chrono::steady_clock::now();
    if (lastGen != requestGeneration() || lastText != text || t - lastAt > std::chrono::seconds(1)) {
        lastIntent = parse(text, now);
        lastText = text; lastGen = requestGeneration(); lastAt = t;
    }
    return lastIntent;
}

} // namespace assistant
