#pragma once
// TraySync.h -- share the tray folder with other PCs on the same network.
//
//   HOST    "Share this tray" in Settings > Tray. A tiny TCP server serves the tray folder (list / download / upload /
//           delete). Settings shows this PC's address and a 6-digit code.
//   CLIENT  "Connect to another tray": type the host's address + code. The remote folder is mirrored into a local cache
//           folder that the tray switches to, so the tray looks and works exactly as usual (drop files in, drag files out,
//           delete) and every change is carried across within about a second, in both directions.
//
// Wire protocol (one request per connection, everything after the header line is raw bytes):
//   request   "NOTCHTRAY1 <CMD> <code> <name> <size>\n" [+ <size> bytes for PUT]   (<name> is percent-encoded UTF-8, "-" if none)
//   response  "OK <size>\n" + <size> bytes     or     "ERR <reason>\n"
//   CMD: LIST (body = "name\tsize\n" lines), GET, PUT, DEL
//
// Everything here is plain Winsock + std::thread; no UI. All public methods are safe to call from the UI thread.

#include <windows.h>
#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <set>

namespace traysync {

constexpr unsigned short DEFAULT_PORT = 47615;

// This PC's LAN IPv4 address as text ("192.168.1.20"), or "" if it has none.
std::wstring localAddress();
// A fresh 6-digit pairing code.
std::wstring newCode();

class Host {
public:
    ~Host() { stop(); }
    bool start(const std::wstring& dir, const std::wstring& code, unsigned short port = DEFAULT_PORT);
    void stop();
    void setDir(const std::wstring& dir);          // the tray moved to another folder
    bool running() const { return running_; }
    unsigned short port() const { return port_; }
    std::wstring lastError() const;
private:
    void acceptLoop();
    void serve(uintptr_t sock);
    std::wstring dir() const;
    mutable std::mutex mu_;
    std::wstring dir_, code_, err_;
    std::atomic<bool> running_{ false };
    std::atomic<int> active_{ 0 };
    uintptr_t listen_ = (uintptr_t)~0;
    unsigned short port_ = DEFAULT_PORT;
    std::thread thread_;
};

enum class ClientState { Off, Connecting, Connected, Unreachable, BadCode };

class Client {
public:
    ~Client() { stop(); }
    // Mirrors host:port into localDir (which must exist) until stop().
    void start(const std::wstring& host, const std::wstring& code, const std::wstring& localDir, unsigned short port = DEFAULT_PORT);
    void stop();
    ClientState state() const { return state_; }
    std::wstring status() const;                    // short text for the Settings page
    bool running() const { return running_; }
private:
    void loop();
    bool syncOnce(bool first);
    std::wstring host_, code_, local_;
    unsigned short port_ = DEFAULT_PORT;
    std::atomic<ClientState> state_{ ClientState::Off };
    std::atomic<bool> running_{ false };
    std::set<std::wstring> known_;                  // names present on both sides after the last pass
    std::thread thread_;
};

} // namespace traysync
