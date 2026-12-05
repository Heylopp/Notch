#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <bcrypt.h>
#include "TraySync.h"
#include <vector>
#include <map>
#include <string>
#include <cstdio>
#include <cwchar>
#include <algorithm>

namespace traysync {

namespace {

const char MAGIC[] = "NOTCHTRAY1";
const wchar_t PART_PREFIX[] = L"~notch-";           // temp files: never listed, never shared (Tray::rescan skips them too)
constexpr int IO_TIMEOUT_MS = 15000;

std::string toUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}
std::wstring fromUtf8(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}

std::string pctEncode(const std::wstring& name) {
    if (name.empty()) return "-";
    const std::string u = toUtf8(name);
    std::string out;
    char buf[4];
    for (unsigned char c : u) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_') out += (char)c;
        else { snprintf(buf, sizeof(buf), "%%%02X", c); out += buf; }
    }
    return out;
}
std::wstring pctDecode(const std::string& s) {
    if (s == "-") return {};
    std::string u;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size() + 0 && isxdigit((unsigned char)s[i + 1]) && isxdigit((unsigned char)s[i + 2])) {
            u += (char)strtol(s.substr(i + 1, 2).c_str(), nullptr, 16);
            i += 2;
        } else u += s[i];
    }
    return fromUtf8(u);
}

bool safeName(const std::wstring& n) {
    if (n.empty() || n.size() > 200) return false;
    if (n == L"." || n == L"..") return false;
    if (n.compare(0, wcslen(PART_PREFIX), PART_PREFIX) == 0) return false;
    if (n.find_first_of(L"\\/:*?\"<>|") != std::wstring::npos) return false;
    for (wchar_t c : n) if (c < 32) return false;
    if (n.back() == L'.' || n.back() == L' ') return false;
    return true;
}

bool sendAll(SOCKET s, const char* p, size_t n) {
    while (n > 0) {
        const int k = send(s, p, (int)std::min<size_t>(n, 1 << 16), 0);
        if (k <= 0) return false;
        p += k; n -= (size_t)k;
    }
    return true;
}
bool sendStr(SOCKET s, const std::string& t) { return sendAll(s, t.data(), t.size()); }

// One header line (up to 2 KB), byte at a time -- headers are tiny and one per connection.
bool recvLine(SOCKET s, std::string& out) {
    out.clear();
    char c;
    while (out.size() < 2048) {
        const int k = recv(s, &c, 1, 0);
        if (k <= 0) return false;
        if (c == '\n') return true;
        if (c != '\r') out += c;
    }
    return false;
}
bool recvAll(SOCKET s, char* p, size_t n) {
    while (n > 0) {
        const int k = recv(s, p, (int)std::min<size_t>(n, 1 << 16), 0);
        if (k <= 0) return false;
        p += k; n -= (size_t)k;
    }
    return true;
}
void setTimeouts(SOCKET s) {
    DWORD t = IO_TIMEOUT_MS;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&t, sizeof(t));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char*)&t, sizeof(t));
}

bool ctEqual(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    unsigned char d = 0;
    for (size_t i = 0; i < a.size(); ++i) d |= (unsigned char)(a[i] ^ b[i]);
    return d == 0;
}

struct FileEntry { std::wstring name; unsigned long long size; ULONGLONG written; };
std::vector<FileEntry> listDir(const std::wstring& dir) {
    std::vector<FileEntry> out;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return out;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        const std::wstring n = fd.cFileName;
        if (!safeName(n)) continue;
        FileEntry e;
        e.name = n;
        e.size = ((unsigned long long)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
        e.written = ((ULONGLONG)fd.ftLastWriteTime.dwHighDateTime << 32) | fd.ftLastWriteTime.dwLowDateTime;
        out.push_back(std::move(e));
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return out;
}

std::wstring tempName(const std::wstring& dir) {
    static std::atomic<unsigned> n{ 0 };
    return dir + L"\\" + PART_PREFIX + std::to_wstring(GetTickCount64()) + L"-" + std::to_wstring(n++);
}

std::atomic<ULONGLONG> g_lockUntil{ 0 };
std::atomic<int> g_fails{ 0 };

void ensureWsa() {
    static std::once_flag f;
    std::call_once(f, [] { WSADATA w; WSAStartup(MAKEWORD(2, 2), &w); });
}

// ---- client side of the protocol ----------------------------------------------------------------------------------------
enum Rc { RC_OK = 0, RC_UNREACHABLE = 1, RC_BADCODE = 2, RC_ERROR = 3 };

SOCKET connectTo(const std::string& host, unsigned short port) {
    addrinfo hints{}; hints.ai_family = AF_INET; hints.ai_socktype = SOCK_STREAM;
    addrinfo* res = nullptr;
    if (getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &res) != 0 || !res) return INVALID_SOCKET;
    SOCKET s = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (s == INVALID_SOCKET) { freeaddrinfo(res); return INVALID_SOCKET; }
    u_long nb = 1; ioctlsocket(s, FIONBIO, &nb);
    connect(s, res->ai_addr, (int)res->ai_addrlen);
    freeaddrinfo(res);
    fd_set wf; FD_ZERO(&wf); FD_SET(s, &wf);
    timeval tv{ 3, 0 };
    if (select(0, nullptr, &wf, nullptr, &tv) <= 0) { closesocket(s); return INVALID_SOCKET; }
    int err = 0; int len = sizeof(err);
    getsockopt(s, SOL_SOCKET, SO_ERROR, (char*)&err, &len);
    if (err != 0) { closesocket(s); return INVALID_SOCKET; }
    nb = 0; ioctlsocket(s, FIONBIO, &nb);
    setTimeouts(s);
    return s;
}

// cmd LIST: listOut gets the body. GET: body is written to getPath. PUT: putPath is sent.
Rc rpc(const std::string& host, unsigned short port, const std::string& code, const char* cmd, const std::wstring& name,
       const std::wstring& putPath, const std::wstring& getPath, std::string* listOut) {
    SOCKET s = connectTo(host, port);
    if (s == INVALID_SOCKET) return RC_UNREACHABLE;
    struct Closer { SOCKET s; ~Closer() { closesocket(s); } } closer{ s };

    HANDLE fin = INVALID_HANDLE_VALUE;
    unsigned long long putSize = 0;
    if (!putPath.empty()) {
        fin = CreateFileW(putPath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (fin == INVALID_HANDLE_VALUE) return RC_ERROR;
        LARGE_INTEGER li; GetFileSizeEx(fin, &li); putSize = (unsigned long long)li.QuadPart;
    }
    struct HCloser { HANDLE h; ~HCloser() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); } } hc{ fin };

    const std::string head = std::string(MAGIC) + " " + cmd + " " + (code.empty() ? "-" : code) + " " + pctEncode(name) + " " + std::to_string(putSize) + "\n";
    if (!sendStr(s, head)) return RC_UNREACHABLE;
    if (fin != INVALID_HANDLE_VALUE) {
        std::vector<char> buf(1 << 16);
        unsigned long long left = putSize;
        while (left > 0) {
            DWORD got = 0;
            if (!ReadFile(fin, buf.data(), (DWORD)std::min<unsigned long long>(left, buf.size()), &got, nullptr) || got == 0) return RC_ERROR;
            if (!sendAll(s, buf.data(), got)) return RC_ERROR;
            left -= got;
        }
    }
    std::string line;
    if (!recvLine(s, line)) return RC_UNREACHABLE;
    if (line.compare(0, 2, "OK") != 0) return line.find("code") != std::string::npos ? RC_BADCODE : RC_ERROR;
    const unsigned long long n = strtoull(line.c_str() + 2, nullptr, 10);
    if (listOut) {
        if (n > (16u << 20)) return RC_ERROR;
        listOut->assign((size_t)n, '\0');
        if (n && !recvAll(s, listOut->data(), (size_t)n)) return RC_ERROR;
    } else if (!getPath.empty()) {
        HANDLE fout = CreateFileW(getPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (fout == INVALID_HANDLE_VALUE) return RC_ERROR;
        std::vector<char> buf(1 << 16);
        unsigned long long left = n; bool ok = true;
        while (left > 0) {
            const int k = recv(s, buf.data(), (int)std::min<unsigned long long>(left, buf.size()), 0);
            if (k <= 0) { ok = false; break; }
            DWORD w = 0;
            if (!WriteFile(fout, buf.data(), (DWORD)k, &w, nullptr) || w != (DWORD)k) { ok = false; break; }
            left -= (unsigned long long)k;
        }
        CloseHandle(fout);
        if (!ok) { DeleteFileW(getPath.c_str()); return RC_ERROR; }
    }
    return RC_OK;
}

} // namespace

// ---- public helpers -----------------------------------------------------------------------------------------------------
std::wstring localAddress() {
    ULONG sz = 16 * 1024;
    std::vector<unsigned char> buf(sz);
    const ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER | GAA_FLAG_INCLUDE_GATEWAYS;
    ULONG rc = GetAdaptersAddresses(AF_INET, flags, nullptr, (IP_ADAPTER_ADDRESSES*)buf.data(), &sz);
    if (rc == ERROR_BUFFER_OVERFLOW) { buf.resize(sz); rc = GetAdaptersAddresses(AF_INET, flags, nullptr, (IP_ADAPTER_ADDRESSES*)buf.data(), &sz); }
    if (rc != NO_ERROR) return L"";
    std::wstring fallback;
    for (auto* a = (IP_ADAPTER_ADDRESSES*)buf.data(); a; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK || a->IfType == IF_TYPE_TUNNEL) continue;
        for (auto* u = a->FirstUnicastAddress; u; u = u->Next) {
            if (!u->Address.lpSockaddr || u->Address.lpSockaddr->sa_family != AF_INET) continue;
            const auto* sin = (const sockaddr_in*)u->Address.lpSockaddr;
            const unsigned char* b = (const unsigned char*)&sin->sin_addr;
            if (b[0] == 169 && b[1] == 254) continue;                  // link-local: no real network
            wchar_t txt[32];
            swprintf(txt, 32, L"%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
            if (a->FirstGatewayAddress) return txt;                    // the adapter that actually reaches the network
            if (fallback.empty()) fallback = txt;
        }
    }
    return fallback;
}

std::wstring newCode() {
    unsigned int v = 0;
    if (BCryptGenRandom(nullptr, (PUCHAR)&v, sizeof(v), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) v = (unsigned int)GetTickCount64() * 2654435761u;
    wchar_t t[16];
    swprintf(t, 16, L"%06u", v % 1000000u);
    return t;
}

// ---- Host ---------------------------------------------------------------------------------------------------------------
bool Host::start(const std::wstring& dir, const std::wstring& code, unsigned short port) {
    stop();
    ensureWsa();
    { std::lock_guard<std::mutex> lk(mu_); dir_ = dir; code_ = code; err_.clear(); }
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) { std::lock_guard<std::mutex> lk(mu_); err_ = L"Could not open a network socket"; return false; }
    BOOL yes = TRUE; setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char*)&yes, sizeof(yes));
    sockaddr_in addr{}; addr.sin_family = AF_INET; addr.sin_addr.s_addr = htonl(INADDR_ANY); addr.sin_port = htons(port);
    if (bind(s, (sockaddr*)&addr, sizeof(addr)) != 0 || listen(s, 8) != 0) {
        closesocket(s);
        std::lock_guard<std::mutex> lk(mu_); err_ = L"Port " + std::to_wstring(port) + L" is already in use";
        return false;
    }
    listen_ = (uintptr_t)s; port_ = port; running_ = true;
    thread_ = std::thread([this] { acceptLoop(); });
    return true;
}

void Host::stop() {
    if (!running_ && !thread_.joinable()) return;
    running_ = false;
    if (listen_ != (uintptr_t)~0) { closesocket((SOCKET)listen_); listen_ = (uintptr_t)~0; }
    if (thread_.joinable()) thread_.join();
    for (int i = 0; i < 300 && active_ > 0; ++i) Sleep(10);            // let running transfers notice (they have timeouts anyway)
}

void Host::setDir(const std::wstring& dir) { std::lock_guard<std::mutex> lk(mu_); dir_ = dir; }
std::wstring Host::dir() const { std::lock_guard<std::mutex> lk(mu_); return dir_; }
std::wstring Host::lastError() const { std::lock_guard<std::mutex> lk(mu_); return err_; }

void Host::acceptLoop() {
    while (running_) {
        SOCKET c = accept((SOCKET)listen_, nullptr, nullptr);
        if (c == INVALID_SOCKET) break;
        setTimeouts(c);
        ++active_;
        std::thread([this, c] { serve((uintptr_t)c); --active_; }).detach();
    }
}

void Host::serve(uintptr_t sk) {
    SOCKET s = (SOCKET)sk;
    struct Closer { SOCKET s; ~Closer() { shutdown(s, SD_BOTH); closesocket(s); } } closer{ s };
    std::string line;
    if (!recvLine(s, line)) return;

    std::vector<std::string> t;
    { size_t i = 0; while (i <= line.size()) { size_t j = line.find(' ', i); if (j == std::string::npos) j = line.size(); t.push_back(line.substr(i, j - i)); i = j + 1; } }
    if (t.size() != 5 || t[0] != MAGIC) { sendStr(s, "ERR protocol\n"); return; }

    const ULONGLONG now = GetTickCount64();
    if (now < g_lockUntil) { sendStr(s, "ERR locked\n"); return; }
    std::string code; { std::lock_guard<std::mutex> lk(mu_); code = toUtf8(code_); }
    if (!ctEqual(t[2], code)) {                                         // wrong code: slow, and lock everyone out briefly after a burst
        if (++g_fails >= 8) { g_lockUntil = now + 30000; g_fails = 0; }
        Sleep(300);
        sendStr(s, "ERR code\n");
        return;
    }
    g_fails = 0;

    const std::string& cmd = t[1];
    const std::wstring base = dir();
    const std::wstring name = pctDecode(t[3]);
    const unsigned long long size = strtoull(t[4].c_str(), nullptr, 10);

    if (cmd == "LIST") {
        std::string body;
        for (auto& e : listDir(base)) body += pctEncode(e.name) + "\t" + std::to_string(e.size) + "\n";
        sendStr(s, "OK " + std::to_string(body.size()) + "\n");
        sendStr(s, body);
    } else if (cmd == "GET") {
        if (!safeName(name)) { sendStr(s, "ERR name\n"); return; }
        HANDLE f = CreateFileW((base + L"\\" + name).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f == INVALID_HANDLE_VALUE) { sendStr(s, "ERR missing\n"); return; }
        LARGE_INTEGER li; GetFileSizeEx(f, &li);
        unsigned long long left = (unsigned long long)li.QuadPart;
        sendStr(s, "OK " + std::to_string(left) + "\n");
        std::vector<char> buf(1 << 16);
        while (left > 0) {
            DWORD got = 0;
            if (!ReadFile(f, buf.data(), (DWORD)std::min<unsigned long long>(left, buf.size()), &got, nullptr) || got == 0) break;
            if (!sendAll(s, buf.data(), got)) break;
            left -= got;
        }
        CloseHandle(f);
    } else if (cmd == "PUT") {
        if (!safeName(name)) { sendStr(s, "ERR name\n"); return; }
        const std::wstring dest = base + L"\\" + name;
        if (GetFileAttributesW(dest.c_str()) != INVALID_FILE_ATTRIBUTES) { sendStr(s, "ERR exists\n"); return; }
        const std::wstring tmp = tempName(base);
        HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f == INVALID_HANDLE_VALUE) { sendStr(s, "ERR write\n"); return; }
        std::vector<char> buf(1 << 16);
        unsigned long long left = size; bool ok = true;
        while (left > 0) {
            const int k = recv(s, buf.data(), (int)std::min<unsigned long long>(left, buf.size()), 0);
            if (k <= 0) { ok = false; break; }
            DWORD w = 0;
            if (!WriteFile(f, buf.data(), (DWORD)k, &w, nullptr) || w != (DWORD)k) { ok = false; break; }
            left -= (unsigned long long)k;
        }
        CloseHandle(f);
        if (ok && MoveFileExW(tmp.c_str(), dest.c_str(), 0)) sendStr(s, "OK 0\n");
        else { DeleteFileW(tmp.c_str()); sendStr(s, "ERR write\n"); }
    } else if (cmd == "DEL") {
        if (!safeName(name)) { sendStr(s, "ERR name\n"); return; }
        DeleteFileW((base + L"\\" + name).c_str());
        sendStr(s, "OK 0\n");
    } else {
        sendStr(s, "ERR command\n");
    }
}

// ---- Client -------------------------------------------------------------------------------------------------------------
void Client::start(const std::wstring& host, const std::wstring& code, const std::wstring& localDir, unsigned short port) {
    stop();
    ensureWsa();
    host_ = host; code_ = code; local_ = localDir; port_ = port;
    const size_t colon = host_.find(L':');                              // "192.168.1.20:5000"
    if (colon != std::wstring::npos && host_.find(L':', colon + 1) == std::wstring::npos) {
        const int p = _wtoi(host_.c_str() + colon + 1);
        if (p > 0 && p < 65536) port_ = (unsigned short)p;
        host_.resize(colon);
    }
    known_.clear();
    state_ = ClientState::Connecting;
    running_ = true;
    thread_ = std::thread([this] { loop(); });
}

void Client::stop() {
    running_ = false;
    if (thread_.joinable()) thread_.join();
    state_ = ClientState::Off;
}

std::wstring Client::status() const {
    switch (state_) {
        case ClientState::Connecting:  return L"Connecting\u2026";
        case ClientState::Connected:   return L"Connected \u00b7 " + host_;
        case ClientState::Unreachable: return L"Can\u2019t reach " + host_ + L" \u00b7 retrying";
        case ClientState::BadCode:     return L"Wrong code";
        default:                       return L"";
    }
}

void Client::loop() {
    bool first = true;
    while (running_) {
        const bool ok = syncOnce(first);
        if (ok) first = false;
        if (state_ == ClientState::BadCode) break;                      // retrying a wrong code would only get everyone locked out of the host
        const int waitMs = ok ? 1000 : 3000;
        for (int i = 0; i < waitMs / 50 && running_; ++i) Sleep(50);
    }
}

bool Client::syncOnce(bool first) {
    const std::string host = toUtf8(host_), code = toUtf8(code_);
    std::string body;
    const Rc rc = rpc(host, port_, code, "LIST", L"", L"", L"", &body);
    if (rc != RC_OK) {
        state_ = rc == RC_BADCODE ? ClientState::BadCode : (rc == RC_UNREACHABLE ? ClientState::Unreachable : ClientState::Unreachable);
        return false;                                                   // never delete anything off a failed listing
    }
    state_ = ClientState::Connected;

    std::map<std::wstring, unsigned long long> remote;
    for (size_t i = 0; i < body.size();) {
        size_t e = body.find('\n', i); if (e == std::string::npos) e = body.size();
        const std::string ln = body.substr(i, e - i); i = e + 1;
        const size_t tab = ln.find('\t');
        if (tab == std::string::npos) continue;
        const std::wstring n = pctDecode(ln.substr(0, tab));
        if (safeName(n)) remote[n] = strtoull(ln.c_str() + tab + 1, nullptr, 10);
    }
    std::map<std::wstring, FileEntry> local;
    for (auto& e : listDir(local_)) local[e.name] = e;

    if (first) {                                                        // what both sides already have counts as in sync
        known_.clear();
        for (auto& kv : local) if (remote.count(kv.first)) known_.insert(kv.first);
    }

    FILETIME ft; GetSystemTimeAsFileTime(&ft);
    const ULONGLONG nowT = ((ULONGLONG)ft.dwHighDateTime << 32) | ft.dwLowDateTime;

    for (auto& kv : remote) {
        const std::wstring& name = kv.first;
        if (local.count(name)) { known_.insert(name); continue; }
        if (known_.count(name)) {                                       // we had it, it's gone locally: the user deleted it here
            if (rpc(host, port_, code, "DEL", name, L"", L"", nullptr) == RC_OK) known_.erase(name);
            continue;
        }
        const std::wstring tmp = tempName(local_);                      // new on the host: download
        if (rpc(host, port_, code, "GET", name, L"", tmp, nullptr) == RC_OK) {
            if (MoveFileExW(tmp.c_str(), (local_ + L"\\" + name).c_str(), 0)) known_.insert(name);
            else DeleteFileW(tmp.c_str());
        } else DeleteFileW(tmp.c_str());
        if (!running_) return true;
    }
    for (auto& kv : local) {
        const std::wstring& name = kv.first;
        if (remote.count(name)) continue;
        if (known_.count(name)) {                                       // the host removed it: remove our copy
            DeleteFileW((local_ + L"\\" + name).c_str());
            known_.erase(name);
            continue;
        }
        if (nowT - kv.second.written < 5000000ULL) continue;            // written in the last half second: still being copied in, next pass
        if (rpc(host, port_, code, "PUT", name, local_ + L"\\" + name, L"", nullptr) == RC_OK) known_.insert(name);
        if (!running_) return true;
    }
    for (auto it = known_.begin(); it != known_.end();)                 // forget names that are gone from both sides
        it = (remote.count(*it) || local.count(*it)) ? std::next(it) : known_.erase(it);
    return true;
}

} // namespace traysync
