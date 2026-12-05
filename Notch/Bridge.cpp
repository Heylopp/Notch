#include "Bridge.h"
#include "Constants.h"
#include <vector>
#include <chrono>
#ifdef _DEBUG
#include <windows.h>
#include <cstdio>
#endif

#pragma comment(lib, "ws2_32.lib")

namespace {
// Minimal UTF-8 <-> UTF-16 + JSON string escape/unescape -- enough for the
// single {"type":"prompt"/"reply","text":"..."} shape this protocol uses.
// A real project should swap this for nlohmann/json or rapidjson.
std::string toUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(len, 0);
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), s.data(), len, nullptr, nullptr);
    return s;
}
std::wstring fromUtf8(const std::string& s) {
    if (s.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w(len, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), w.data(), len);
    return w;
}
std::string jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default: out += c;
        }
    }
    return out;
}
// Extracts the value of a top-level string field like "text" from a flat
// JSON object. Not a general parser -- deliberately narrow, matching what
// this protocol actually sends.
bool extractField(const std::string& json, const char* field, std::string& out) {
    std::string key = std::string("\"") + field + "\"";
    size_t k = json.find(key);
    if (k == std::string::npos) return false;
    size_t colon = json.find(':', k + key.size());
    if (colon == std::string::npos) return false;
    size_t q1 = json.find('"', colon);
    if (q1 == std::string::npos) return false;
    std::string result;
    size_t i = q1 + 1;
    while (i < json.size() && json[i] != '"') {
        if (json[i] == '\\' && i + 1 < json.size()) {
            char n = json[i + 1];
            if (n == 'n') result += '\n';
            else if (n == 't') result += '\t';
            else if (n == 'r') result += '\r';
            else result += n;
            i += 2;
        } else {
            result += json[i++];
        }
    }
    out = result;
    return true;
}
}

bool BridgeClient::start() {
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return false;
    running_ = true;
    thread_ = std::thread([this] { threadMain(); });
    return true;
}

void BridgeClient::stop() {
    running_ = false;
    {
        std::lock_guard<std::mutex> lock(sockMutex_);
        if (sock_ != INVALID_SOCKET) { closesocket(sock_); sock_ = INVALID_SOCKET; }
    }
    if (thread_.joinable()) thread_.join();
    WSACleanup();
}

bool BridgeClient::tryConnect() {
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return false;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons((u_short)BRIDGE_PORT);
    inet_pton(AF_INET, BRIDGE_HOST, &addr.sin_addr);
    if (connect(s, (sockaddr*)&addr, sizeof(addr)) != 0) {
#ifdef _DEBUG
        char dbg[128];
        _snprintf_s(dbg, _TRUNCATE, "[Bridge] connect to %s:%d failed, WSA error %d\n",
                    BRIDGE_HOST, BRIDGE_PORT, WSAGetLastError());
        OutputDebugStringA(dbg);
#endif
        closesocket(s);
        return false;
    }
#ifdef _DEBUG
    OutputDebugStringA("[Bridge] connected\n");
#endif
    std::lock_guard<std::mutex> lock(sockMutex_);
    sock_ = s;
    connected_ = true;
    return true;
}

void BridgeClient::threadMain() {
    while (running_) {
        if (!connected_) {
            if (!tryConnect()) {
                std::this_thread::sleep_for(std::chrono::duration<double>(BRIDGE_RETRY_SECONDS));
                continue;
            }
        }
        readLoop();
        {
            std::lock_guard<std::mutex> lock(sockMutex_);
            if (sock_ != INVALID_SOCKET) { closesocket(sock_); sock_ = INVALID_SOCKET; }
        }
        connected_ = false;
    }
}

void BridgeClient::readLoop() {
    std::string buf;
    char chunk[4096];
    while (running_ && connected_) {
        SOCKET s;
        { std::lock_guard<std::mutex> lock(sockMutex_); s = sock_; }
        if (s == INVALID_SOCKET) break;
        int n = recv(s, chunk, sizeof(chunk), 0);
        if (n <= 0) break; // disconnected; outer loop will retry
        buf.append(chunk, n);
        size_t pos;
        while ((pos = buf.find('\n')) != std::string::npos) {
            std::string line = buf.substr(0, pos);
            buf.erase(0, pos + 1);
            std::string type, text;
            bool ok = extractField(line, "type", type) && type == "reply" && extractField(line, "text", text);
#ifdef _DEBUG
            {
                char dbg[512];
                _snprintf_s(dbg, _TRUNCATE, "[Bridge] recv line (%s): %s\n",
                            ok ? "parsed" : "NOT PARSED AS REPLY", line.c_str());
                OutputDebugStringA(dbg);
            }
#endif
            if (ok) {
                std::lock_guard<std::mutex> lock(queueMutex_);
                incoming_.push(fromUtf8(text));
            }
        }
    }
}

bool BridgeClient::send(const std::wstring& text) {
    std::string payload = "{\"type\":\"input\",\"text\":\"" + jsonEscape(toUtf8(text)) + "\"}\n";
    // Hold sockMutex_ for the whole write, not just the read of sock_ --
    // otherwise the reader thread can close/replace sock_ between "read
    // the handle" and "use the handle", and Windows can reuse the exact
    // same SOCKET integer for the new connection, so the write silently
    // lands on a socket that isn't actually connected to the Computer
    // process yet (no error returned, message just disappears).
    std::lock_guard<std::mutex> lock(sockMutex_);
    if (sock_ == INVALID_SOCKET || !connected_) return false;
    int sent = ::send(sock_, payload.c_str(), (int)payload.size(), 0);
#ifdef _DEBUG
    {
        char dbg[256];
        _snprintf_s(dbg, _TRUNCATE, "[Bridge] send() %d/%d bytes: %s\n",
                    sent, (int)payload.size(), payload.c_str());
        OutputDebugStringA(dbg);
    }
#endif
    return sent == (int)payload.size();
}

bool BridgeClient::popReply(std::wstring& outText) {
    std::lock_guard<std::mutex> lock(queueMutex_);
    if (incoming_.empty()) return false;
    outText = incoming_.front();
    incoming_.pop();
    return true;
}
