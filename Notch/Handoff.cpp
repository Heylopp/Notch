// Handoff.cpp -- phone magnetometer poller (phyphox "remote access", plain HTTP), settings file, tick logic.
// Settings: %APPDATA%\Notch\handoff.cfg   host=10.0.0.8   (the iPhone's Wi-Fi IP, phyphox shows it)   + saved band lines.
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <shlobj.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "Handoff.h"
#include "SpotifyConnect.h"
#include <winhttp.h>
#include <wincrypt.h>
#include <bcrypt.h>
#include <shellapi.h>
#include <ctime>
#include <vector>
#include <cctype>
#include <fstream>
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "crypt32.lib")
#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "shell32.lib")

namespace {
double nowS() { LARGE_INTEGER f, c; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&c); return (double)c.QuadPart / (double)f.QuadPart; }

std::wstring cfgPath() {
    wchar_t p[MAX_PATH]; if (FAILED(SHGetFolderPathW(nullptr, CSIDL_APPDATA, nullptr, 0, p))) return L"handoff.cfg";
    std::wstring d = std::wstring(p) + L"\\Notch"; CreateDirectoryW(d.c_str(), nullptr); return d + L"\\handoff.cfg";
}

// last value of "<name>":{"buffer":[ ... ]
bool lastOf(const std::string& js, const char* name, double* out) {
    std::string key = std::string("\"") + name + "\""; size_t k = js.find(key); if (k == std::string::npos) return false;
    size_t b = js.find('[', k); size_t e = js.find(']', b); if (b == std::string::npos || e == std::string::npos || e <= b + 1) return false;
    size_t c = js.rfind(',', e); std::string tok = js.substr(c != std::string::npos && c > b ? c + 1 : b + 1, e - (c != std::string::npos && c > b ? c + 1 : b + 1));
    if (tok.find("null") != std::string::npos) return false; *out = atof(tok.c_str()); return true;
}

bool httpGet(const std::string& host, const std::string& path, std::string* body) {
    std::string h = host; int port = 80; size_t c = h.find(':'); if (c != std::string::npos) { port = atoi(h.c_str() + c + 1); h = h.substr(0, c); }
    addrinfo hints{}; hints.ai_family = AF_INET; hints.ai_socktype = SOCK_STREAM; addrinfo* res = nullptr;
    if (getaddrinfo(h.c_str(), std::to_string(port).c_str(), &hints, &res) != 0 || !res) return false;
    SOCKET s = socket(res->ai_family, res->ai_socktype, res->ai_protocol); bool ok = false;
    if (s != INVALID_SOCKET) {
        DWORD to = 1500; setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (char*)&to, sizeof to); setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (char*)&to, sizeof to);
        if (connect(s, res->ai_addr, (int)res->ai_addrlen) == 0) {
            std::string rq = "GET " + path + " HTTP/1.0\r\nHost: " + h + "\r\nConnection: close\r\n\r\n"; send(s, rq.c_str(), (int)rq.size(), 0);
            std::string all; char buf[2048]; int n; while ((n = recv(s, buf, sizeof buf, 0)) > 0) all.append(buf, (size_t)n);
            size_t sp = all.find("\r\n\r\n"); if (sp != std::string::npos) { *body = all.substr(sp + 4); ok = !body->empty(); }
        }
        closesocket(s);
    }
    freeaddrinfo(res); return ok;
}
}  // namespace

void Handoff::load() {
    FILE* f = nullptr; _wfopen_s(&f, cfgPath().c_str(), L"r"); if (!f) return; char line[256];
    while (fgets(line, sizeof line, f)) {
        if (!strncmp(line, "host=", 5)) { host_ = line + 5; while (!host_.empty() && (host_.back() == '\n' || host_.back() == '\r' || host_.back() == ' ')) host_.pop_back(); }
        else if (!strncmp(line, "mode=ble", 8)) bleMode_ = true;
        else if (!strncmp(line, "ble=", 4)) { double e, l, w, n, h; if (sscanf_s(line + 4, "%lf %lf %lf %lf %lf", &e, &l, &w, &n, &h) == 5) { bband_.valid = true; bband_.enter = e; bband_.leave = l; bband_.windowS = w; bband_.negHigh = n; bband_.notchLow = h; } }
        else if (!strncmp(line, "band=", 5)) { double c, lo, hi; if (sscanf_s(line + 5, "%lf %lf %lf", &c, &lo, &hi) == 3) band_ = {true, c, lo, hi}; }
    }
    fclose(f);
    if (!bband_.valid) bleMode_ = false;
}
void Handoff::save() const {
    FILE* f = nullptr; _wfopen_s(&f, cfgPath().c_str(), L"w"); if (!f) return;
    fprintf(f, "host=%s\n", host_.c_str());
    if (bleMode_ && bband_.valid) fprintf(f, "mode=ble\nble=%.3f %.3f %.3f %.3f %.3f\n", bband_.enter, bband_.leave, bband_.windowS, bband_.negHigh, bband_.notchLow);
    if (band_.valid) fprintf(f, "band=%.3f %.3f %.3f\n", band_.c, band_.lo, band_.hi); fclose(f);
}

static_assert((int)handoff::Phase::Done == (int)ble::Calibrator::Done && (int)handoff::Phase::Failed == (int)ble::Calibrator::Failed &&
              (int)handoff::Phase::Verify == (int)ble::Calibrator::Verify && (int)handoff::Where::Spot == (int)ble::Calibrator::Spot &&
              (int)handoff::Where::Away == (int)ble::Calibrator::AwayW, "BLE calibrator numbers must match handoff::Phase/Where");

void Handoff::startScanner() {
    scanner_.start([this](const BleAdv& a) { std::lock_guard<std::mutex> g(mu_); bdet_.push(a.t, (double)a.rssi, a.addr); });
}
std::string Handoff::bleReport() {
    std::string r = scanner_.report(); std::lock_guard<std::mutex> g(mu_);
    char b[200]; snprintf(b, sizeof b, "Detector: %s", bleMode_ && bband_.valid ? "" : "not calibrated\n"); r += b;
    if (bleMode_ && bband_.valid) { snprintf(b, sizeof b, "calibrated: enter %.0f / leave %.0f dBm (desk max %.0f, contact min %.0f), window %.1f s\n", bband_.enter, bband_.leave, bband_.negHigh, bband_.notchLow, bband_.windowS); r += b; }
    return r;
}

void Handoff::start() {
    load(); startScanner(); if (host_.empty() || bleMode_) return;
    WSADATA w; WSAStartup(MAKEWORD(2, 2), &w);
    run_ = true;
    th_ = std::thread([this] { threadMain(); });
}
void Handoff::stop() { run_ = false; if (th_.joinable()) th_.join(); scanner_.stop(); }

void Handoff::threadMain() {
    double last[3] = {1e9, 1e9, 1e9};
    while (run_) {
        if (bleMode_) { Sleep(250); continue; }   // BLE calibrated: phyphox is not needed any more
        std::string body; double v[3];
        if (httpGet(host_, "/get?magX&magY&magZ", &body) && lastOf(body, "magX", &v[0]) && lastOf(body, "magY", &v[1]) && lastOf(body, "magZ", &v[2])) {
            if (v[0] != last[0] || v[1] != last[1] || v[2] != last[2]) {
                memcpy(last, v, sizeof last); double t = nowS();
                std::lock_guard<std::mutex> g(mu_); det_.push(t, std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2])); lastRx_ = t;
            }
        }
        Sleep(40);
    }
}

void Handoff::setHost(const std::string& h) {
    if (h.empty() || h == host_) return;
    run_ = false; if (th_.joinable()) th_.join();
    { std::lock_guard<std::mutex> g(mu_); host_ = h; save(); }
    WSADATA w; WSAStartup(MAKEWORD(2, 2), &w); run_ = true; th_ = std::thread([this] { threadMain(); });
}
void Handoff::beginSetup(bool ble) {
    startScanner();
    std::lock_guard<std::mutex> g(mu_); bleSetup_ = ble;
    if (ble) bcal_.start(nowS()); else cal_.start(nowS());
}
void Handoff::cancelSetup() { std::lock_guard<std::mutex> g(mu_); cal_.cancel(); bcal_.cancel(); }
void Handoff::setupRetry() { std::lock_guard<std::mutex> g(mu_); if (bleSetup_) bcal_.start(nowS()); else cal_.retry(nowS()); }
bool Handoff::setupActive() const { return const_cast<Handoff*>(this)->cal_.phase() != handoff::Phase::Off || bcal_.phase() != ble::Calibrator::Off; }

bool Handoff::tick(double, bool songOnPhone, HandoffView* sv) {
    std::lock_guard<std::mutex> g(mu_); const double now = nowS(); tNow_ = now;
    if (bcal_.phase() != ble::Calibrator::Off) {            // guided BLE setup: desk / beside monitor / notch, then verify
        auto v = bcal_.update(bdet_, now, scanner_.running(), scanner_.status());
        if (sv) { sv->setup = true; sv->title = v.title; sv->sub = v.sub; sv->progress = v.progress; sv->where = v.where; sv->phase = v.phase; }
        if (bcal_.finished()) {
            if (doneAt_ == 0) { bband_ = bcal_.band(); bleMode_ = true; save(); doneAt_ = now; bdet_.resetHold(); }
            else if (now - doneAt_ > 3.5) { bcal_.cancel(); doneAt_ = 0; }
        }
        return false;
    }
    const bool connected = det_.fresh(now);
    if (cal_.phase() != handoff::Phase::Off) {
        auto v = cal_.update(det_, now, connected);
        if (!host_.empty() == false) { v.title = "Which iPhone?"; v.sub = "Type: calibrate <the IP phyphox shows>   e.g. calibrate 10.0.0.8"; v.progress = -1; v.where = handoff::Where::None; }
        if (sv) { sv->setup = true; sv->title = v.title; sv->sub = v.sub; sv->progress = v.progress; sv->where = (int)v.where; sv->phase = (int)v.phase; }
        if (cal_.finished()) {
            if (doneAt_ == 0) { band_ = cal_.band(); save(); doneAt_ = now; det_.resetHold(); }
            else if (now - doneAt_ > 3.5) { cal_.cancel(); doneAt_ = 0; }
        }
        return false;
    }
    near_ = bleMode_ ? bdet_.isNear(bband_, now) : det_.isNear(band_, now);
    if (songOnPhone) lastSong_ = now;
    const bool song = songOnPhone || now - lastSong_ < 8.0;   // a song that paused/hiccuped in the last 8 s still counts
    if (!near_) armed_ = true;                           // lifted away: next arrival may hand off again
    if (near_ && armed_ && song && now - lastFire_ > 2.0) { armed_ = false; handedOff_ = true; lastFire_ = now; return true; }
    return false;
}
void Handoff::rearm() { std::lock_guard<std::mutex> g(mu_); armed_ = true; handedOff_ = false; }   // lastFire_ is kept, so retries are 2 s apart
void Handoff::log(const char* extra) {
    char line[480];
    { std::lock_guard<std::mutex> g(mu_); const double now = nowS();
      snprintf(line, sizeof line, "t=%.1f fresh=%d val=%.2f band=%d[%.2f..%.2f] moving=%d near=%d armed=%d phase=%d host=%s ble=%d bleFresh=%d bleBest=%.0f bleEnter=%.0f bleLeave=%.0f scan=%s %s\n",
               now, (int)det_.fresh(now), det_.value(now), (int)band_.valid, band_.lo, band_.hi, (int)det_.moving(now), (int)near_, (int)armed_,
               (int)cal_.phase(), host_.c_str(), (int)bleMode_.load(), (int)bdet_.fresh(now), bdet_.best(now, 1.0), bband_.enter, bband_.leave,
               scanner_.status().c_str(), extra ? extra : ""); }
    std::wstring p = cfgPath(); p.replace(p.size() - 11, 11, L"handoff_debug.log");      // "handoff.cfg" -> "handoff_debug.log"
    FILE* f = nullptr; _wfopen_s(&f, p.c_str(), L"a"); if (!f) return;
    fseek(f, 0, SEEK_END); const long sz = ftell(f); fputs(line, f); fclose(f);
    if (sz > 512 * 1024) { _wfopen_s(&f, p.c_str(), L"w"); if (f) fclose(f); }
}
bool Handoff::phoneAway(double) { std::lock_guard<std::mutex> g(mu_); if (handedOff_ && !near_) { handedOff_ = false; return true; } return false; }

// ---- Spotify handoff: click "Connect to a device" > "This computer" in Spotify Desktop (UI Automation) ----
#include <UIAutomation.h>
#include <algorithm>
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")
namespace {
std::wstring lowerW(std::wstring s) { for (auto& c : s) c = (wchar_t)towlower(c); return s; }

struct SpotWin { HWND h = nullptr; long area = 0; };
BOOL CALLBACK enumSpotify(HWND h, LPARAM lp) {
    wchar_t cls[64]{}; GetClassNameW(h, cls, 64);
    if (wcscmp(cls, L"Chrome_WidgetWin_1") != 0 || GetWindowTextLengthW(h) == 0) return TRUE;
    DWORD pid = 0; GetWindowThreadProcessId(h, &pid);
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!p) return TRUE;
    wchar_t exe[MAX_PATH]{}; DWORD n = MAX_PATH; const bool ok = QueryFullProcessImageNameW(p, 0, exe, &n) != 0;
    CloseHandle(p);
    if (!ok || lowerW(exe).find(L"spotify.exe") == std::wstring::npos) return TRUE;
    RECT r{}; GetWindowRect(h, &r);
    auto* w = (SpotWin*)lp; const long a = (r.right - r.left) * (r.bottom - r.top);
    if (!w->h || a > w->area) { w->h = h; w->area = a; }
    return TRUE;
}

// First visible element whose name contains one of the needles (needles are tried in priority order).
IUIAutomationElement* findByName(IUIAutomation* ua, IUIAutomationElement* root, const std::vector<std::wstring>& needles) {
    IUIAutomationCondition* all = nullptr; IUIAutomationElementArray* arr = nullptr;
    if (FAILED(ua->CreateTrueCondition(&all)) || FAILED(root->FindAll(TreeScope_Descendants, all, &arr)) || !arr) { if (all) all->Release(); return nullptr; }
    all->Release();
    int len = 0; arr->get_Length(&len);
    std::vector<IUIAutomationElement*> hit(needles.size(), nullptr);
    for (int i = 0; i < len; ++i) {
        IUIAutomationElement* e = nullptr; if (FAILED(arr->GetElement(i, &e)) || !e) continue;
        BSTR nm = nullptr; BOOL off = FALSE; e->get_CurrentIsOffscreen(&off);
        bool keep = false;
        if (!off && SUCCEEDED(e->get_CurrentName(&nm)) && nm) {
            const std::wstring l = lowerW(nm);
            for (size_t k = 0; k < needles.size(); ++k) if (!hit[k] && l.find(needles[k]) != std::wstring::npos) { hit[k] = e; keep = true; break; }
        }
        if (nm) SysFreeString(nm);
        if (!keep) e->Release();
    }
    arr->Release();
    IUIAutomationElement* best = nullptr;
    for (auto* e : hit) { if (e && !best) best = e; else if (e) e->Release(); }
    return best;
}

bool press(IUIAutomationElement* e) {
    IUnknown* pat = nullptr;
    if (SUCCEEDED(e->GetCurrentPattern(UIA_InvokePatternId, &pat)) && pat) {
        IUIAutomationInvokePattern* inv = nullptr;
        const bool ok = SUCCEEDED(pat->QueryInterface(__uuidof(IUIAutomationInvokePattern), (void**)&inv)) && inv && SUCCEEDED(inv->Invoke());
        if (inv) inv->Release(); pat->Release();
        if (ok) return true;
    }
    RECT r{}; if (FAILED(e->get_CurrentBoundingRectangle(&r)) || r.right <= r.left) return false;
    POINT old{}; GetCursorPos(&old);
    SetCursorPos((r.left + r.right) / 2, (r.top + r.bottom) / 2);
    mouse_event(MOUSEEVENTF_LEFTDOWN, 0, 0, 0, 0); mouse_event(MOUSEEVENTF_LEFTUP, 0, 0, 0, 0);
    Sleep(60); SetCursorPos(old.x, old.y);
    return true;
}
}

bool SpotifyConnect::setComputerName(const std::string& name) {
    if (name.empty() || name.size() > 200) return false;
    std::lock_guard<std::mutex> g(mu_); computerName_ = std::wstring(name.begin(), name.end()); return true;
}
void SpotifyConnect::start() {
    std::lock_guard<std::mutex> g(mu_);
    if (started_) return;
    stop_ = false; started_ = true;
    worker_ = std::thread([this] { workerMain(); });
}
void SpotifyConnect::stop() {
    stop_ = true; cv_.notify_all();
    if (worker_.joinable()) worker_.join();
    std::lock_guard<std::mutex> g(mu_); started_ = false; busy_ = false;
}
bool SpotifyConnect::requestHandoff() {
    std::lock_guard<std::mutex> g(mu_);
    if (!started_ || busy_ || pending_) return false;
    pending_ = true; cv_.notify_one(); return true;
}
SpotifyConnect::Result SpotifyConnect::takeResult(std::string* detail) {
    std::lock_guard<std::mutex> g(mu_);
    Result r = result_; result_ = Result::None;
    if (detail) *detail = detail_;
    return r;
}
std::string SpotifyConnect::status() const {
    std::lock_guard<std::mutex> g(mu_);
    return (busy_ || pending_ ? "Spotify busy: " : "Spotify: ") + detail_;
}
void SpotifyConnect::workerMain() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    while (!stop_) {
        {
            std::unique_lock<std::mutex> lock(mu_);
            cv_.wait(lock, [this] { return stop_ || pending_; });
            if (stop_) break;
            pending_ = false; busy_ = true; detail_ = "Switching to this PC";
        }
        std::string detail;
        const Result r = handoff(detail);
        std::lock_guard<std::mutex> g(mu_);
        busy_ = false; result_ = r; detail_ = detail;
    }
    CoUninitialize();
}
SpotifyConnect::Result SpotifyConnect::handoff(std::string& detail) {
    SpotWin sw; EnumWindows(enumSpotify, (LPARAM)&sw);
    if (!sw.h) { detail = "Spotify Desktop isn't running. Open it first."; return Result::HandoffFailed; }
    std::wstring pcName; { std::lock_guard<std::mutex> g(mu_); pcName = computerName_; }
    const bool wasIconic = IsIconic(sw.h) != 0, wasVisible = IsWindowVisible(sw.h) != 0;
    if (wasIconic || !wasVisible) ShowWindow(sw.h, SW_SHOWNOACTIVATE);
    IUIAutomation* ua = nullptr;
    Result res = Result::HandoffFailed;
    if (FAILED(CoCreateInstance(__uuidof(CUIAutomation), nullptr, CLSCTX_INPROC_SERVER, __uuidof(IUIAutomation), (void**)&ua)) || !ua) {
        detail = "UI Automation unavailable";
    } else {
        IUIAutomationElement* root = nullptr; ua->ElementFromHandle(sw.h, &root);
        if (!root) detail = "Couldn't read the Spotify window";
        else {
            // Chromium builds its accessibility tree lazily after the first query: retry a few times.
            IUIAutomationElement* btn = nullptr;
            for (int i = 0; i < 10 && !btn && !stop_; ++i) {
                btn = findByName(ua, root, { L"connect to a device", L"connect to device", L"devices available" });
                if (!btn) Sleep(400);
            }
            if (!btn) detail = "Couldn't find Spotify's Connect to a device button";
            else {
                const bool pressed = press(btn); btn->Release();
                IUIAutomationElement* item = nullptr;
                if (pressed) for (int i = 0; i < 8 && !item && !stop_; ++i) {
                    Sleep(300);
                    item = findByName(ua, root, { lowerW(pcName), L"this computer" });
                }
                if (!pressed) detail = "Couldn't open the Spotify device picker";
                else if (!item) detail = "'" + std::string(pcName.begin(), pcName.end()) + "' not shown in Spotify's device list";
                else if (!press(item)) detail = "Couldn't click this PC in Spotify";
                else { detail = "Switched Spotify to this PC"; res = Result::HandoffOK; }
                if (item) item->Release();
            }
            root->Release();
        }
        ua->Release();
    }
    if (wasIconic) ShowWindow(sw.h, SW_SHOWMINNOACTIVE); else if (!wasVisible) ShowWindow(sw.h, SW_HIDE);
    return res;
}
