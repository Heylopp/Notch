#include "PhoneTrigger.h"
#include <ws2tcpip.h>
#include <string>
#include <cstring>
#include <cstdio>

#pragma comment(lib, "ws2_32.lib")

namespace {

// Startup diagnostics: appends to phone_trigger.log next to the exe (the listener fails silently otherwise).
void plog(const char* what, int err = 0) {
    wchar_t path[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (!n || n >= MAX_PATH) return;
    while (n && path[n - 1] != L'\\') --n;
    path[n] = 0;
    std::wstring f = std::wstring(path) + L"phone_trigger.log";
    FILE* fp = _wfopen(f.c_str(), L"a");
    if (!fp) return;
    SYSTEMTIME t; GetLocalTime(&t);
    fprintf(fp, "%02d:%02d:%02d %s (err=%d)\n", t.wHour, t.wMinute, t.wSecond, what, err);
    fclose(fp);
}

std::atomic<int> g_clients{0};
std::atomic<bool> g_blindsClosed{false};

// Compares without bailing out at the first mismatching character.
bool tokenEquals(const std::string& a, const char* b) {
    const size_t n = std::strlen(b);
    unsigned diff = (unsigned)(a.size() ^ n);
    for (size_t i = 0; i < a.size() && i < n; ++i) diff |= (unsigned)(a[i] ^ b[i]);
    return diff == 0;
}

// Value of key in "a=1&b=2" (no percent-decoding; the token is letters/digits only).
std::string queryParam(const std::string& query, const std::string& key) {
    size_t pos = 0;
    while (pos <= query.size()) {
        size_t amp = query.find('&', pos);
        if (amp == std::string::npos) amp = query.size();
        const std::string pair = query.substr(pos, amp - pos);
        const size_t eq = pair.find('=');
        if (eq != std::string::npos && pair.compare(0, eq, key) == 0) return pair.substr(eq + 1);
        pos = amp + 1;
    }
    return {};
}

void sendAll(SOCKET s, const std::string& data) {
    size_t off = 0;
    while (off < data.size()) {
        int n = send(s, data.data() + off, (int)(data.size() - off), 0);
        if (n <= 0) return;
        off += (size_t)n;
    }
}

void respond(SOCKET c, int code, const char* status, const std::string& body,
             const char* type = "text/html; charset=utf-8") {
    std::string r = "HTTP/1.1 " + std::to_string(code) + " " + status + "\r\n"
                    "Content-Type: " + type + "\r\n"
                    "Cache-Control: no-store\r\n"
                    "Connection: close\r\n"
                    "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
    sendAll(c, r);
}

const char* kHead =
    "<!doctype html><meta name=viewport content='width=device-width,initial-scale=1'>"
    "<title>Blinds</title>"
    "<style>body{margin:0;min-height:100vh;display:flex;align-items:center;justify-content:center;"
    "background:#111;color:#fff;font-family:sans-serif}"
    "button{font-size:24px;padding:36px 48px;border:0;border-radius:20px;background:#4285f4;color:#fff}"
    "button.ok{background:#34a853}</style>";

std::string homePage() {
    return std::string(kHead) +
           "<button id=b onclick=\"go()\">Close blinds</button>"
           "<script>async function go(){var b=document.getElementById('b');"
           "try{await fetch('/close?token=" + std::string(PHONE_TOKEN) + "',{method:'POST'});"
           "b.className='ok';b.textContent='Closing...';}catch(e){b.textContent='Failed';}"
           "setTimeout(function(){b.className='';b.textContent='Close blinds';},1500);}</script>";
}

void handleClient(SOCKET c, HWND target) {
    DWORD timeoutMs = 1500; // a browser's idle speculative connection must not hold us up
    setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, (const char*)&timeoutMs, sizeof(timeoutMs));

    std::string req;
    char buf[1024];
    while (req.size() < 4096 && req.find("\r\n\r\n") == std::string::npos) {
        int n = recv(c, buf, sizeof(buf), 0);
        if (n <= 0) break;
        req.append(buf, (size_t)n);
    }
    if (req.empty()) return;

    const std::string line = req.substr(0, req.find_first_of("\r\n"));
    const size_t s1 = line.find(' ');
    const size_t s2 = (s1 == std::string::npos) ? std::string::npos : line.find(' ', s1 + 1);
    if (s1 == std::string::npos || s2 == std::string::npos) {
        respond(c, 400, "Bad Request", "bad request");
        return;
    }
    const std::string method = line.substr(0, s1);
    const std::string url = line.substr(s1 + 1, s2 - s1 - 1);
    const size_t q = url.find('?');
    const std::string path = url.substr(0, q);
    const std::string query = (q == std::string::npos) ? std::string() : url.substr(q + 1);

    if (method != "GET" && method != "POST") { respond(c, 405, "Method Not Allowed", "no"); return; }
    if (!tokenEquals(queryParam(query, "token"), PHONE_TOKEN)) { respond(c, 403, "Forbidden", "forbidden"); return; }

    if (path == "/close") {
        PostMessageW(target, WM_PHONE_CLOSE_BLINDS, 0, 0);
        respond(c, 200, "OK", std::string(kHead) + "<h2>Closing blinds</h2>");
    } else if (path == "/open") {
        PostMessageW(target, WM_PHONE_OPEN_BLINDS, 0, 0);
        respond(c, 200, "OK", std::string(kHead) + "<h2>Opening blinds</h2>");
    } else if (path == "/status") {
        respond(c, 200, "OK", g_blindsClosed ? "{\"closed\":true}" : "{\"closed\":false}", "application/json");
    } else if (path == "/" && method == "GET") {
        respond(c, 200, "OK", homePage());
    } else {
        respond(c, 404, "Not Found", "not found");
    }
}

} // namespace

bool PhoneTrigger::start(HWND target) {
    if (running_) return true;
    target_ = target;
    plog("start() called");

    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) { plog("WSAStartup failed", WSAGetLastError()); return false; }

    listen_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listen_ == INVALID_SOCKET) { plog("socket() failed", WSAGetLastError()); WSACleanup(); return false; }

    BOOL exclusive = TRUE; // don't let another program share the port
    setsockopt(listen_, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char*)&exclusive, sizeof(exclusive));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons((u_short)PHONE_PORT);
    if (bind(listen_, (sockaddr*)&addr, sizeof(addr)) == SOCKET_ERROR ||
        listen(listen_, 8) == SOCKET_ERROR) {
        plog("bind/listen failed", WSAGetLastError());
        closesocket(listen_);
        listen_ = INVALID_SOCKET;
        WSACleanup();
        return false;
    }

    running_ = true;
    thread_ = std::thread(&PhoneTrigger::threadMain, this);
    plog("listening on port 5055");
    return true;
}

void PhoneTrigger::setBlindsClosed(bool c) { g_blindsClosed = c; }

void PhoneTrigger::stop() {
    if (!running_.exchange(false)) return;
    plog("stop() called");
    if (thread_.joinable()) thread_.join(); // the accept loop wakes every 200ms to check running_
    closesocket(listen_);
    listen_ = INVALID_SOCKET;
    WSACleanup();
}

void PhoneTrigger::threadMain() {
    while (running_) {
        fd_set rd;
        FD_ZERO(&rd);
        FD_SET(listen_, &rd);
        timeval tv{ 0, 200 * 1000 };
        int r = select(0, &rd, nullptr, nullptr, &tv);
        if (r < 0) { Sleep(200); continue; }
        if (r == 0) continue;

        SOCKET c = accept(listen_, nullptr, nullptr);
        if (c == INVALID_SOCKET) continue;
        plog("accepted connection");
        if (g_clients.load() >= 16) { closesocket(c); continue; }

        ++g_clients;
        HWND tgt = target_;
        std::thread([c, tgt]() { // one short-lived thread per connection
            handleClient(c, tgt);
            closesocket(c);
            --g_clients;
        }).detach();
    }
}
