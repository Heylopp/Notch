#pragma once
// Mdns.h -- a tiny multicast-DNS responder: just enough to advertise one service (here "_raop._tcp", the
// AirPlay 1 audio receiver) so it shows up in an iPhone's AirPlay list. It answers PTR/SRV/TXT/A queries for
// that one service and announces it on start, every minute, and with TTL 0 ("goodbye") on stop.
//
// Why our own instead of the OS: Windows' DnsServiceRegister needs recent builds and fails silently on some
// network setups; a hand-rolled responder is the same approach shairport-sync's built-in "tinysvcmdns"
// backend takes, and the packet code below is exercised by tests/test_mdns.py.
//
// The socket binds UDP 5353 with SO_REUSEADDR so it can coexist with Windows' own DNS Client service.

#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "NetCompat.h"

class MdnsResponder {
public:
    struct Service {
        std::string instance;               // "0211223344 55@Notch"  (one DNS label, may contain '@' and spaces)
        std::string type = "_raop._tcp";
        std::string host;                   // "Notch" -> Notch.local
        uint16_t port = 0;
        std::vector<std::string> txt;       // "key=value" strings
    };

    ~MdnsResponder() { stop(); }

    // ipOverride: network-byte-order IPv4, 0 = detect the LAN address automatically (and follow it if it changes)
    // mdnsPort: 5353 in real life; tests use another port.
    bool start(Service s, uint32_t ipOverride = 0, int mdnsPort = 5353) {
        if (running_) return true;
        svc_ = std::move(s); ipOverride_ = ipOverride; mport_ = mdnsPort;
#ifdef _WIN32
        WSADATA wsa; WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
        running_ = true;
        thread_ = std::thread([this] { loop(); });
        return true;
    }

    void stop() {
        if (!running_.exchange(false)) return;
        if (thread_.joinable()) thread_.join();
    }

    // ---- packet building / parsing (static so tests can use them directly) ----
    typedef std::vector<std::string> Name;

    static std::vector<uint8_t> buildResponse(const Service& s, uint32_t ipNet, uint32_t ttl) {
        std::vector<uint8_t> o;
        auto u16 = [&](uint16_t v) { o.push_back((uint8_t)(v >> 8)); o.push_back((uint8_t)v); };
        auto u32 = [&](uint32_t v) { u16((uint16_t)(v >> 16)); u16((uint16_t)v); };
        const Name typeName = typeLabels(s.type), instName = withFirst(s.instance, typeName), hostName = { s.host, "local" };
        const Name enumName = { "_services", "_dns-sd", "_udp", "local" };
        u16(0); u16(0x8400); u16(0); u16(ipNet ? 5 : 4); u16(0); u16(0);
        auto record = [&](const Name& name, uint16_t type, bool flush, uint32_t t, const std::vector<uint8_t>& rdata) {
            putName(o, name); u16(type); u16(flush ? 0x8001 : 0x0001); u32(t); u16((uint16_t)rdata.size());
            o.insert(o.end(), rdata.begin(), rdata.end());
        };
        std::vector<uint8_t> r;
        putName(r, typeName); record(enumName, 12, false, ttl ? 4500 : 0, r);                       // _services._dns-sd._udp -> type
        r.clear(); putName(r, instName); record(typeName, 12, false, ttl ? 4500 : 0, r);           // type -> instance
        r.clear(); r.push_back(0); r.push_back(0); r.push_back(0); r.push_back(0);                 // SRV: prio 0, weight 0, port, target
        r.push_back((uint8_t)(s.port >> 8)); r.push_back((uint8_t)s.port); putName(r, hostName);
        record(instName, 33, true, ttl ? 120 : 0, r);
        r.clear();
        for (auto& t : s.txt) { size_t n = std::min<size_t>(t.size(), 255); r.push_back((uint8_t)n); r.insert(r.end(), t.begin(), t.begin() + n); }
        if (r.empty()) r.push_back(0);
        record(instName, 16, true, ttl ? 4500 : 0, r);
        if (ipNet) { r.assign((uint8_t*)&ipNet, (uint8_t*)&ipNet + 4); record(hostName, 1, true, ttl ? 120 : 0, r); }
        return o;
    }

    // Does this packet (a query) ask for something we answer? Fills `unicast` if a question has the QU bit.
    static bool queryMatches(const uint8_t* p, size_t n, const Service& s, bool* unicast = nullptr) {
        if (n < 12 || (p[2] & 0x80)) return false;                                   // too short / is a response
        const Name typeName = lower(typeLabels(s.type)), instName = lower(withFirst(s.instance, typeLabels(s.type))),
                   hostName = lower({ s.host, "local" }), enumName = { "_services", "_dns-sd", "_udp", "local" };
        int qd = p[4] << 8 | p[5]; size_t pos = 12; bool hit = false;
        for (int i = 0; i < qd; ++i) {
            Name q; if (!readName(p, n, pos, q)) return hit;
            if (pos + 4 > n) return hit;
            uint16_t qt = (uint16_t)(p[pos] << 8 | p[pos + 1]), qc = (uint16_t)(p[pos + 2] << 8 | p[pos + 3]); pos += 4;
            q = lower(q);
            const bool any = qt == 255;
            if ((q == typeName && (qt == 12 || any)) || (q == enumName && (qt == 12 || any)) ||
                (q == instName && (qt == 33 || qt == 16 || any)) || (q == hostName && (qt == 1 || any))) {
                hit = true; if (unicast && (qc & 0x8000)) *unicast = true;
            }
        }
        return hit;
    }

    static uint32_t detectLocalIp() {
        for (const char* target : { "8.8.8.8", "224.0.0.251", "192.168.1.1" }) {
            raop_sock_t s = socket(AF_INET, SOCK_DGRAM, 0);
            if (s == RAOP_INVALID) continue;
            sockaddr_in a{}; a.sin_family = AF_INET; a.sin_port = htons(53); inet_pton(AF_INET, target, &a.sin_addr);
            uint32_t ip = 0;
            if (connect(s, (sockaddr*)&a, sizeof(a)) == 0) {                         // UDP connect: no packet is sent
                sockaddr_in l{}; raop_socklen_t ll = sizeof(l);
                if (getsockname(s, (sockaddr*)&l, &ll) == 0) ip = l.sin_addr.s_addr;
            }
            raopClose(s);
            if (ip && ip != htonl(INADDR_LOOPBACK) && ip != htonl(INADDR_ANY)) return ip;
        }
        return 0;
    }

private:
    static Name typeLabels(const std::string& type) {                                 // "_raop._tcp" -> {_raop,_tcp,local}
        Name n; size_t p = 0;
        while (p <= type.size()) { size_t e = type.find('.', p); if (e == std::string::npos) e = type.size(); if (e > p) n.push_back(type.substr(p, e - p)); p = e + 1; }
        n.push_back("local"); return n;
    }
    static Name withFirst(const std::string& first, const Name& rest) { Name n{ first }; n.insert(n.end(), rest.begin(), rest.end()); return n; }
    static Name lower(Name n) { for (auto& l : n) for (auto& c : l) c = (char)std::tolower((unsigned char)c); return n; }
    static void putName(std::vector<uint8_t>& o, const Name& n) {
        for (auto& l : n) { size_t len = std::min<size_t>(l.size(), 63); o.push_back((uint8_t)len); o.insert(o.end(), l.begin(), l.begin() + len); }
        o.push_back(0);
    }
    static bool readName(const uint8_t* p, size_t n, size_t& pos, Name& out) {
        size_t cur = pos; bool jumped = false; int hops = 0;
        for (;;) {
            if (cur >= n) return false;
            uint8_t len = p[cur];
            if (len == 0) { ++cur; if (!jumped) pos = cur; return true; }
            if ((len & 0xC0) == 0xC0) {
                if (cur + 1 >= n || ++hops > 16) return false;
                size_t ptr = (size_t)((len & 0x3F) << 8 | p[cur + 1]);
                if (!jumped) pos = cur + 2;
                jumped = true; cur = ptr; continue;
            }
            if ((len & 0xC0) || cur + 1 + len > n) return false;
            out.emplace_back((const char*)p + cur + 1, len); cur += 1 + len;
        }
    }

    void sendMulticast(raop_sock_t s, const std::vector<uint8_t>& pkt) {
        sockaddr_in a{}; a.sin_family = AF_INET; a.sin_port = htons((uint16_t)mport_); inet_pton(AF_INET, "224.0.0.251", &a.sin_addr);
        sendto(s, (const char*)pkt.data(), (int)pkt.size(), 0, (sockaddr*)&a, sizeof(a));
    }

    raop_sock_t openSocket(uint32_t ipNet) {
        raop_sock_t s = socket(AF_INET, SOCK_DGRAM, 0);
        if (s == RAOP_INVALID) return s;
        int yes = 1;
        setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char*)&yes, sizeof(yes));
#if defined(SO_REUSEPORT) && !defined(_WIN32)
        setsockopt(s, SOL_SOCKET, SO_REUSEPORT, (const char*)&yes, sizeof(yes));
#endif
        sockaddr_in a{}; a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_ANY); a.sin_port = htons((uint16_t)mport_);
        if (bind(s, (sockaddr*)&a, sizeof(a)) != 0) { raopClose(s); return RAOP_INVALID; }
        ip_mreq mr{}; inet_pton(AF_INET, "224.0.0.251", &mr.imr_multiaddr); mr.imr_interface.s_addr = ipNet;
        setsockopt(s, IPPROTO_IP, IP_ADD_MEMBERSHIP, (const char*)&mr, sizeof(mr));     // failure tolerated (tests on loopback)
        if (ipNet) { in_addr ia{}; ia.s_addr = ipNet; setsockopt(s, IPPROTO_IP, IP_MULTICAST_IF, (const char*)&ia, sizeof(ia)); }
        int ttl = 255; setsockopt(s, IPPROTO_IP, IP_MULTICAST_TTL, (const char*)&ttl, sizeof(ttl));
        int loop = 1; setsockopt(s, IPPROTO_IP, IP_MULTICAST_LOOP, (const char*)&loop, sizeof(loop));
        return s;
    }

    void loop() {
        using clk = std::chrono::steady_clock;
        raop_sock_t sock = RAOP_INVALID; uint32_t ip = 0;
        auto nextAnnounce = clk::now(); int burst = 0; auto nextIpCheck = clk::now();
        std::vector<uint8_t> buf(2048);
        while (running_) {
            auto now = clk::now();
            if (sock == RAOP_INVALID || now >= nextIpCheck) {
                nextIpCheck = now + std::chrono::seconds(10);
                uint32_t cur = ipOverride_ ? ipOverride_ : detectLocalIp();
                if (sock == RAOP_INVALID || cur != ip) {                                  // first run, or the network changed
                    if (sock != RAOP_INVALID) { raopClose(sock); sock = RAOP_INVALID; }
                    ip = cur;
                    sock = openSocket(ip);
                    burst = 0; nextAnnounce = now;
                }
            }
            if (sock == RAOP_INVALID) { std::this_thread::sleep_for(std::chrono::milliseconds(500)); continue; }
            if (ip && now >= nextAnnounce) {                                              // 3 quick announcements, then once a minute
                sendMulticast(sock, buildResponse(svc_, ip, 120));
                nextAnnounce = now + (burst < 2 ? std::chrono::seconds(1) : std::chrono::seconds(60));
                ++burst;
            }
            fd_set fds; FD_ZERO(&fds); FD_SET(sock, &fds); timeval tv{ 0, 200000 };
            if (select((int)sock + 1, &fds, nullptr, nullptr, &tv) > 0) {
                sockaddr_in from{}; raop_socklen_t fl = sizeof(from);
                int n = (int)recvfrom(sock, (char*)buf.data(), (int)buf.size(), 0, (sockaddr*)&from, &fl);
                bool qu = false;
                if (n > 0 && ip && queryMatches(buf.data(), (size_t)n, svc_, &qu)) {
                    auto pkt = buildResponse(svc_, ip, 120);
                    if (ntohs(from.sin_port) != (uint16_t)mport_ || qu)                   // legacy resolver / QU: answer directly
                        sendto(sock, (const char*)pkt.data(), (int)pkt.size(), 0, (sockaddr*)&from, sizeof(from));
                    if (ntohs(from.sin_port) == (uint16_t)mport_) sendMulticast(sock, pkt);
                }
            }
        }
        if (sock != RAOP_INVALID) {
            if (ip) sendMulticast(sock, buildResponse(svc_, ip, 0));                      // goodbye
            raopClose(sock);
        }
    }

    Service svc_;
    uint32_t ipOverride_ = 0;
    int mport_ = 5353;
    std::atomic<bool> running_{false};
    std::thread thread_;
};
