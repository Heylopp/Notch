#pragma once
// RaopServer.h -- the AirPlay 1 ("RAOP") audio receiver protocol, with no Windows-specific code in it:
//   RTSP over TCP (OPTIONS / ANNOUNCE / SETUP / RECORD / FLUSH / SET_PARAMETER / TEARDOWN),
//   the Apple-Challenge answer, RSA-unwrapped AES-128-CBC audio, ALAC decoding (Alac.h),
//   packet re-ordering with retransmit requests, and now-playing metadata (DMAP text, progress, artwork).
// Decoded audio and metadata come out through RaopHandler callbacks. Callbacks run on network threads.
//
// One phone plays at a time: a new connection that reaches RECORD takes over from the old one.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "NetCompat.h"
#include "Alac.h"
#include "AirCrypto.h"

struct RaopHandler {
    std::function<void()> onSessionStart;                                  // a phone started streaming (RECORD)
    std::function<void()> onSessionEnd;                                    // it stopped / disconnected
    std::function<void()> onFlush;                                         // pause / seek / skip: drop queued audio
    std::function<void(const int16_t*, int)> onPcm;                        // interleaved stereo int16, frames
    std::function<void(const std::string&, const std::string&, const std::string&)> onMetadata;  // title, artist, album (UTF-8)
    std::function<void(const uint8_t*, size_t)> onArtwork;                 // JPEG/PNG bytes
    std::function<void(double, double, double)> onProgress;                // position s, duration s (as sent by the phone)
    std::function<void(double)> onVolume;                                  // dB: 0 = full, -30 = quiet, -144 = mute
    std::function<void(const std::string& peerIp)> onPeer;                 // phone's address (for future remote control)
};

class RaopServer {
public:
    ~RaopServer() { stop(); }

    // deviceId: 6 bytes shown in the service name and used in the Apple-Challenge answer.
    bool start(const uint8_t deviceId[6], int preferredPort, RaopHandler handler) {
        if (running_) return true;
        h_ = std::move(handler);
        std::memcpy(deviceId_, deviceId, 6);
#ifdef _WIN32
        WSADATA wsa; WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
        listen_ = socket(AF_INET, SOCK_STREAM, 0);
        if (listen_ == RAOP_INVALID) return false;
        int yes = 1;
        setsockopt(listen_, SOL_SOCKET, SO_REUSEADDR, (const char*)&yes, sizeof(yes));
        sockaddr_in a{}; a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_ANY);
        bool bound = false;
        if (preferredPort > 0) { a.sin_port = htons((uint16_t)preferredPort); bound = bind(listen_, (sockaddr*)&a, sizeof(a)) == 0; }
        if (!bound) { a.sin_port = 0; bound = bind(listen_, (sockaddr*)&a, sizeof(a)) == 0; }
        if (!bound || listen(listen_, 8) != 0) { raopClose(listen_); listen_ = RAOP_INVALID; return false; }
        raop_socklen_t len = sizeof(a); getsockname(listen_, (sockaddr*)&a, &len);
        port_ = ntohs(a.sin_port);
        running_ = true;
        thread_ = std::thread([this] { acceptLoop(); });
        return true;
    }

    void stop() {
        if (!running_.exchange(false)) return;
        if (listen_ != RAOP_INVALID) { raopShutdown(listen_); raopClose(listen_); listen_ = RAOP_INVALID; }
        { std::lock_guard<std::mutex> lk(connMu_); for (auto& c : conns_) c->kill(); }
        if (thread_.joinable()) thread_.join();
        std::vector<std::shared_ptr<Conn>> rest;
        { std::lock_guard<std::mutex> lk(connMu_); rest.swap(conns_); }
        for (auto& c : rest) if (c->thread.joinable()) c->thread.join();
    }

    int port() const { return port_; }
    bool streaming() const { return streaming_; }

    // test hooks
    static constexpr int FRAMES_PER_PACKET = 352;

private:
    struct Conn;

    static double nowSec() {
        using namespace std::chrono;
        return duration<double>(steady_clock::now().time_since_epoch()).count();
    }
    static bool waitReadable(raop_sock_t s, int ms) {
        fd_set fds; FD_ZERO(&fds); FD_SET(s, &fds);
        timeval tv{ ms / 1000, (ms % 1000) * 1000 };
        return select((int)s + 1, &fds, nullptr, nullptr, &tv) > 0;
    }

    void acceptLoop() {
        while (running_) {
            if (!waitReadable(listen_, 300)) continue;
            sockaddr_in pa{}; raop_socklen_t pl = sizeof(pa);
            raop_sock_t s = accept(listen_, (sockaddr*)&pa, &pl);
            if (s == RAOP_INVALID) continue;
            int one = 1; setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char*)&one, sizeof(one));
            auto c = std::make_shared<Conn>(*this, s, pa);
            { std::lock_guard<std::mutex> lk(connMu_);
              for (size_t i = 0; i < conns_.size();) {                    // reap finished connections
                  if (conns_[i]->finished) { if (conns_[i]->thread.joinable()) conns_[i]->thread.join(); conns_.erase(conns_.begin() + i); } else ++i;
              }
              conns_.push_back(c); }
            c->thread = std::thread([c] { c->run(); });
        }
    }

    // ---------------------------------------------------------------------------------------------
    struct Conn {
        RaopServer& srv;
        raop_sock_t tcp;
        sockaddr_in peer;
        std::thread thread;
        std::atomic<bool> dead{false}, finished{false};

        // negotiated session
        bool haveKey = false, haveFmt = false, announced = false, recording = false;
        uint8_t aesKey[16] = {}, aesIv[16] = {};
        std::unique_ptr<aircrypto::Aes128> aes;
        AlacDecoder alac;
        raop_sock_t audioSock = RAOP_INVALID, ctrlSock = RAOP_INVALID, timingSock = RAOP_INVALID;
        sockaddr_in senderCtrl{}; bool haveSenderCtrl = false;
        std::thread udpThread;
        std::atomic<bool> udpRun{false};
        std::string dacpId, activeRemote;
        uint32_t rtpTimeLast = 0;

        // re-order / loss handling (touched only by udpThread, except flush() which locks)
        std::mutex pmu;
        bool haveBase = false;
        uint16_t nextSeq = 0;
        std::map<uint16_t, std::vector<int16_t>> pending;
        std::vector<int16_t> lastFrame;
        double gapSince = 0.0, lastRetransAsk = 0.0;
        uint32_t rtpStart = 0;

        Conn(RaopServer& s, raop_sock_t t, sockaddr_in p) : srv(s), tcp(t), peer(p) {}
        ~Conn() { closeUdp(); if (tcp != RAOP_INVALID) raopClose(tcp); }

        void kill() { dead = true; if (tcp != RAOP_INVALID) raopShutdown(tcp); }

        // ----- RTSP -----
        struct Request {
            std::string method, url, body;
            std::vector<std::pair<std::string, std::string>> headers;
            std::string header(const std::string& name) const {
                for (auto& kv : headers) if (ieq(kv.first, name)) return kv.second;
                return {};
            }
        };
        static bool ieq(const std::string& a, const std::string& b) {
            if (a.size() != b.size()) return false;
            for (size_t i = 0; i < a.size(); ++i) if (std::tolower((unsigned char)a[i]) != std::tolower((unsigned char)b[i])) return false;
            return true;
        }
        static std::string trim(const std::string& s) {
            size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
            return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
        }

        bool readRequest(std::string& buf, Request& rq) {
            size_t hdrEnd;
            while ((hdrEnd = buf.find("\r\n\r\n")) == std::string::npos) {
                if (!fill(buf)) return false;
                if (buf.size() > 65536) return false;
            }
            std::string head = buf.substr(0, hdrEnd);
            size_t pos = 0, nl = head.find("\r\n");
            std::string first = head.substr(0, nl);
            size_t sp1 = first.find(' '), sp2 = first.find(' ', sp1 + 1);
            if (sp1 == std::string::npos || sp2 == std::string::npos) return false;
            rq.method = first.substr(0, sp1); rq.url = first.substr(sp1 + 1, sp2 - sp1 - 1);
            rq.headers.clear(); rq.body.clear();
            pos = nl;
            while (pos != std::string::npos && pos < head.size()) {
                size_t start = pos + 2, end = head.find("\r\n", start);
                std::string line = head.substr(start, end == std::string::npos ? std::string::npos : end - start);
                size_t c = line.find(':');
                if (c != std::string::npos) rq.headers.emplace_back(trim(line.substr(0, c)), trim(line.substr(c + 1)));
                pos = end;
            }
            size_t clen = 0;
            std::string cl = rq.header("Content-Length");
            if (!cl.empty()) clen = (size_t)std::strtoull(cl.c_str(), nullptr, 10);
            if (clen > 8 * 1024 * 1024) return false;
            size_t need = hdrEnd + 4 + clen;
            while (buf.size() < need) if (!fill(buf)) return false;
            rq.body = buf.substr(hdrEnd + 4, clen);
            buf.erase(0, need);
            return true;
        }
        bool fill(std::string& buf) {
            while (!dead && srv.running_) {
                if (!waitReadable(tcp, 400)) continue;
                char tmp[8192];
                int n = (int)recv(tcp, tmp, sizeof(tmp), 0);
                if (n <= 0) return false;
                buf.append(tmp, (size_t)n);
                return true;
            }
            return false;
        }
        bool sendAll(const std::string& s) {
            size_t off = 0;
            while (off < s.size()) {
                int n = (int)send(tcp, s.data() + off, (int)(s.size() - off), 0);
                if (n <= 0) return false;
                off += (size_t)n;
            }
            return true;
        }

        std::string localIpBytes4() const {
            sockaddr_in la{}; raop_socklen_t ll = sizeof(la); getsockname(tcp, (sockaddr*)&la, &ll);
            return std::string((const char*)&la.sin_addr, 4);
        }
        std::string peerIp() const {
            char b[64] = {}; inet_ntop(AF_INET, (void*)&peer.sin_addr, b, sizeof(b)); return b;
        }

        void run() {
            std::string buf; Request rq;
            while (!dead && srv.running_ && readRequest(buf, rq)) {
                std::string extra, body, ctype;
                int code = 200; std::string status = "OK";
                handle(rq, code, status, extra, body, ctype);
                std::string resp = "RTSP/1.0 " + std::to_string(code) + " " + status + "\r\n";
                resp += "CSeq: " + rq.header("CSeq") + "\r\n";
                resp += "Server: AirTunes/105.1\r\n";
                resp += "Audio-Jack-Status: connected; type=analog\r\n";
                std::string ch = rq.header("Apple-Challenge");
                if (!ch.empty()) resp += "Apple-Response: " + appleResponse(ch) + "\r\n";
                resp += extra;
                if (!body.empty()) resp += "Content-Type: " + ctype + "\r\nContent-Length: " + std::to_string(body.size()) + "\r\n";
                resp += "\r\n" + body;
                if (!sendAll(resp)) break;
                if (rq.method == "TEARDOWN") break;
            }
            endSession();
            finished = true;
        }

        std::string appleResponse(const std::string& challengeB64) {
            std::vector<uint8_t> c = aircrypto::base64Decode(challengeB64);
            if (c.size() > 16) c.resize(16);
            std::string ip = localIpBytes4();
            std::vector<uint8_t> data(c);
            data.insert(data.end(), ip.begin(), ip.end());
            data.insert(data.end(), srv.deviceId_, srv.deviceId_ + 6);
            if (data.size() < 32) data.resize(32, 0);
            uint8_t sig[256];
            if (!srv.rsa().signRaw(data.data(), data.size(), sig)) return {};
            return aircrypto::base64EncodeNoPad(sig, 256);
        }

        static std::string param(const std::string& s, const std::string& key) {      // "a;b=1;c=2" -> value of key
            size_t p = 0;
            while (p <= s.size()) {
                size_t e = s.find(';', p); if (e == std::string::npos) e = s.size();
                std::string item = trim(s.substr(p, e - p));
                size_t eq = item.find('=');
                if (eq != std::string::npos && ieq(trim(item.substr(0, eq)), key)) return trim(item.substr(eq + 1));
                p = e + 1;
            }
            return {};
        }

        void handle(const Request& rq, int& code, std::string& status, std::string& extra, std::string& body, std::string& ctype) {
            const std::string& m = rq.method;
            if (!rq.header("DACP-ID").empty()) dacpId = rq.header("DACP-ID");
            if (!rq.header("Active-Remote").empty()) activeRemote = rq.header("Active-Remote");
            if (m == "OPTIONS") {
                extra += "Public: ANNOUNCE, SETUP, RECORD, PAUSE, FLUSH, TEARDOWN, OPTIONS, GET_PARAMETER, SET_PARAMETER, POST, GET\r\n";
            } else if (m == "ANNOUNCE") {
                if (!parseAnnounce(rq.body)) { code = 406; status = "Not Acceptable"; }
            } else if (m == "SETUP") {
                if (!announced || !setupUdp(rq, extra)) { code = 453; status = "Not Enough Bandwidth"; }
                else extra += "Session: 1\r\n";
            } else if (m == "RECORD") {
                if (!announced) { code = 455; status = "Method Not Valid in This State"; return; }
                startRecording(rq);
                extra += "Audio-Latency: 11025\r\n";
            } else if (m == "FLUSH") {
                std::string info = rq.header("RTP-Info");
                flush(info);
                extra += "RTP-Info: " + (info.empty() ? std::string("rtptime=0") : info) + "\r\n";
            } else if (m == "SET_PARAMETER") {
                setParameter(rq);
            } else if (m == "GET_PARAMETER") {
                if (rq.body.find("volume") != std::string::npos) { body = "volume: 0.000000\r\n"; ctype = "text/parameters"; }
            } else if (m == "TEARDOWN") {
                extra += "Connection: close\r\n";
            } else if (m == "POST" || m == "GET") {
                code = 404; status = "Not Found";                   // /fp-setup (FairPlay) and friends: not supported
            }                                                       // PAUSE and anything else: plain 200
        }

        bool parseAnnounce(const std::string& sdp) {
            haveKey = haveFmt = false;
            bool encrypted = false;
            std::string rsa, iv, fmtp;
            size_t p = 0;
            while (p < sdp.size()) {
                size_t e = sdp.find('\n', p); if (e == std::string::npos) e = sdp.size();
                std::string line = trim(sdp.substr(p, e - p)); p = e + 1;
                if (line.rfind("a=rsaaeskey:", 0) == 0) rsa = trim(line.substr(12));
                else if (line.rfind("a=aesiv:", 0) == 0) iv = trim(line.substr(8));
                else if (line.rfind("a=fmtp:", 0) == 0) fmtp = trim(line.substr(7));
                else if (line.rfind("a=fpaeskey:", 0) == 0) return false;     // FairPlay: we don't speak it
            }
            if (!rsa.empty()) {
                auto wrapped = aircrypto::base64Decode(rsa);
                auto key = srv.rsa().oaepDecrypt(wrapped.data(), wrapped.size());
                auto ivb = aircrypto::base64Decode(iv);
                if (key.size() != 16 || ivb.size() != 16) return false;
                std::memcpy(aesKey, key.data(), 16); std::memcpy(aesIv, ivb.data(), 16);
                aes = std::make_unique<aircrypto::Aes128>(aesKey);
                encrypted = true;
            } else aes.reset();
            (void)encrypted;
            // a=fmtp:96 352 0 16 40 10 14 2 255 0 0 44100
            AlacDecoder::Config cfg;
            std::vector<int> f; size_t q = 0;
            while (q < fmtp.size()) { size_t e = fmtp.find(' ', q); if (e == std::string::npos) e = fmtp.size(); if (e > q) f.push_back(std::atoi(fmtp.substr(q, e - q).c_str())); q = e + 1; }
            if (f.size() >= 8) { cfg.frameLength = f[1]; cfg.bitDepth = f[3]; cfg.pb = f[4]; cfg.mb = f[5]; cfg.kb = f[6]; cfg.channels = f[7]; }
            if (cfg.channels != 2 || !alac.init(cfg)) return false;
            frameLength = cfg.frameLength;
            haveFmt = true; announced = true;
            return true;
        }
        int frameLength = 352;

        static raop_sock_t udpBind(uint16_t& portOut) {
            raop_sock_t s = socket(AF_INET, SOCK_DGRAM, 0);
            if (s == RAOP_INVALID) return s;
            sockaddr_in a{}; a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_ANY); a.sin_port = 0;
            if (bind(s, (sockaddr*)&a, sizeof(a)) != 0) { raopClose(s); return RAOP_INVALID; }
            raop_socklen_t l = sizeof(a); getsockname(s, (sockaddr*)&a, &l); portOut = ntohs(a.sin_port);
            int rb = 1 << 20; setsockopt(s, SOL_SOCKET, SO_RCVBUF, (const char*)&rb, sizeof(rb));
            return s;
        }

        bool setupUdp(const Request& rq, std::string& extra) {
            closeUdp();
            std::string tr = rq.header("Transport");
            int cport = std::atoi(param(tr, "control_port").c_str());
            uint16_t ap = 0, cp = 0, tp = 0;
            audioSock = udpBind(ap); ctrlSock = udpBind(cp); timingSock = udpBind(tp);
            if (audioSock == RAOP_INVALID || ctrlSock == RAOP_INVALID || timingSock == RAOP_INVALID) { closeUdp(); return false; }
            senderCtrl = peer; senderCtrl.sin_port = htons((uint16_t)cport); haveSenderCtrl = cport > 0;
            extra += "Transport: RTP/AVP/UDP;unicast;mode=record;server_port=" + std::to_string(ap) +
                     ";control_port=" + std::to_string(cp) + ";timing_port=" + std::to_string(tp) + "\r\n";
            resetStream(true);
            udpRun = true;
            udpThread = std::thread([this] { udpLoop(); });
            return true;
        }
        void closeUdp() {
            udpRun = false;
            if (udpThread.joinable()) udpThread.join();
            for (raop_sock_t* s : { &audioSock, &ctrlSock, &timingSock }) if (*s != RAOP_INVALID) { raopClose(*s); *s = RAOP_INVALID; }
        }

        void takeOver() {                                          // become the one active session
            std::shared_ptr<Conn> old;
            {
                std::lock_guard<std::mutex> lk(srv.connMu_);
                for (auto& c : srv.conns_) if (c.get() == srv.active_ && c.get() != this) old = c;
                srv.active_ = this;
            }
            if (old) old->kill();
        }
        void startRecording(const Request& rq) {
            takeOver();
            recording = true;
            srv.streaming_ = true;
            std::string info = rq.header("RTP-Info");
            std::string seq = param(info, "seq");
            { std::lock_guard<std::mutex> lk(pmu); pending.clear(); haveBase = false; if (!seq.empty()) { nextSeq = (uint16_t)std::atoi(seq.c_str()); haveBase = true; } }
            if (srv.h_.onPeer) srv.h_.onPeer(peerIp());
            if (srv.h_.onSessionStart) srv.h_.onSessionStart();
        }
        void flush(const std::string& info) {
            std::string seq = param(info, "seq");
            { std::lock_guard<std::mutex> lk(pmu);
              pending.clear(); gapSince = 0; haveBase = false;
              if (!seq.empty()) { nextSeq = (uint16_t)std::atoi(seq.c_str()); haveBase = true; } }
            if (srv.h_.onFlush) srv.h_.onFlush();
        }
        void resetStream(bool) { std::lock_guard<std::mutex> lk(pmu); pending.clear(); haveBase = false; gapSince = 0; lastFrame.assign((size_t)frameLength * 2, 0); }
        void endSession() {
            closeUdp();
            bool wasActive = false;
            { std::lock_guard<std::mutex> lk(srv.connMu_); if (srv.active_ == this) { srv.active_ = nullptr; wasActive = true; } }
            if (wasActive) { srv.streaming_ = false; if (srv.h_.onSessionEnd) srv.h_.onSessionEnd(); }
        }

        // ----- SET_PARAMETER: volume, progress, metadata, artwork -----
        void setParameter(const Request& rq) {
            std::string ct = rq.header("Content-Type");
            if (ieq(ct, "text/parameters")) {
                size_t p = 0;
                while (p < rq.body.size()) {
                    size_t e = rq.body.find('\n', p); if (e == std::string::npos) e = rq.body.size();
                    std::string line = trim(rq.body.substr(p, e - p)); p = e + 1;
                    size_t c = line.find(':'); if (c == std::string::npos) continue;
                    std::string k = trim(line.substr(0, c)), v = trim(line.substr(c + 1));
                    if (k == "volume") { if (srv.h_.onVolume) srv.h_.onVolume(std::atof(v.c_str())); }
                    else if (k == "progress") {
                        unsigned long long a = 0, b = 0, d = 0;
                        if (std::sscanf(v.c_str(), "%llu/%llu/%llu", &a, &b, &d) == 3 && srv.h_.onProgress) {
                            const double rate = 44100.0;
                            srv.h_.onProgress((double)(uint32_t)(b - a) / rate, (double)(uint32_t)(d - a) / rate, 0.0);
                        }
                    }
                }
            } else if (ieq(ct, "application/x-dmap-tagged")) {
                std::string title, artist, album;
                parseDmap((const uint8_t*)rq.body.data(), rq.body.size(), title, artist, album, 0);
                if (srv.h_.onMetadata) srv.h_.onMetadata(title, artist, album);
            } else if (ct.rfind("image/", 0) == 0) {
                if (srv.h_.onArtwork && !rq.body.empty()) srv.h_.onArtwork((const uint8_t*)rq.body.data(), rq.body.size());
            }
        }
        static uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
        static void parseDmap(const uint8_t* d, size_t n, std::string& title, std::string& artist, std::string& album, int depth) {
            if (depth > 4) return;
            size_t i = 0;
            while (i + 8 <= n) {
                std::string tag((const char*)d + i, 4);
                size_t len = be32(d + i + 4);
                if (len > n - i - 8) return;
                const uint8_t* v = d + i + 8;
                if (tag == "minm") title.assign((const char*)v, len);
                else if (tag == "asar") artist.assign((const char*)v, len);
                else if (tag == "asal") album.assign((const char*)v, len);
                else if (tag == "mlit" || tag == "cmst") parseDmap(v, len, title, artist, album, depth + 1);
                i += 8 + len;
            }
        }

        // ----- RTP -----
        void udpLoop() {
            std::vector<uint8_t> pkt(4096);
            while (udpRun && !dead) {
                fd_set fds; FD_ZERO(&fds);
                raop_sock_t mx = 0;
                for (raop_sock_t s : { audioSock, ctrlSock, timingSock }) { if (s == RAOP_INVALID) continue; FD_SET(s, &fds); if (s > mx) mx = s; }
                timeval tv{ 0, 20000 };
                int r = select((int)mx + 1, &fds, nullptr, nullptr, &tv);
                if (r > 0) {
                    for (raop_sock_t s : { audioSock, ctrlSock }) {
                        if (s == RAOP_INVALID || !FD_ISSET(s, &fds)) continue;
                        int n = (int)recv(s, (char*)pkt.data(), (int)pkt.size(), 0);
                        if (n >= 12) onPacket(pkt.data(), (size_t)n, s == ctrlSock);
                    }
                    if (timingSock != RAOP_INVALID && FD_ISSET(timingSock, &fds)) { char tmp[256]; recv(timingSock, tmp, sizeof(tmp), 0); }
                }
                housekeeping();
            }
        }

        void onPacket(const uint8_t* p, size_t n, bool fromCtrl) {
            const uint8_t type = p[1] & 0x7f;
            if (fromCtrl) {
                if (type == 0x56 && n > 16) { onAudio(p + 4, n - 4); }      // retransmitted packet, wrapped in a 4-byte header
                return;                                                      // 0x54 sync packets: not needed without multi-room sync
            }
            if (type == 0x60) onAudio(p, n);
        }

        static int16_t sdiff(uint16_t a, uint16_t b) { return (int16_t)(uint16_t)(a - b); }

        void onAudio(const uint8_t* p, size_t n) {
            if (n <= 12 || !recording || !haveFmt) return;
            const uint16_t seq = (uint16_t)(p[2] << 8 | p[3]);
            std::vector<uint8_t> payload(p + 12, p + n);
            if (aes) aes->cbcDecrypt(aesIv, payload.data(), payload.data(), payload.size());
            std::vector<int16_t> pcm((size_t)frameLength * 2);
            int frames = alac.decode(payload.data(), payload.size(), pcm.data(), frameLength);
            if (frames <= 0) { pcm.assign((size_t)frameLength * 2, 0); frames = frameLength; }   // undecodable: keep timing with silence
            pcm.resize((size_t)frames * 2);

            std::lock_guard<std::mutex> lk(pmu);
            if (!haveBase) { nextSeq = seq; haveBase = true; }
            int16_t d = sdiff(seq, nextSeq);
            if (d < 0) return;                                               // late or duplicate
            if (d == 0) { deliver(pcm); ++nextSeq; drain(); return; }
            if (pending.size() > 600) { skipTo(pending.begin()->first); }    // way behind: give up on the hole
            pending[seq] = std::move(pcm);
            if (gapSince == 0.0) gapSince = nowSec();
            askRetransmit();
        }
        void deliver(const std::vector<int16_t>& pcm) {
            lastFrame = pcm;
            if (srv.h_.onPcm) srv.h_.onPcm(pcm.data(), (int)(pcm.size() / 2));
        }
        void drain() {
            for (;;) {
                auto it = pending.find(nextSeq);
                if (it == pending.end()) break;
                deliver(it->second); pending.erase(it); ++nextSeq;
            }
            gapSince = pending.empty() ? 0.0 : (gapSince ? gapSince : nowSec());
        }
        void skipTo(uint16_t seq) {                                          // fill the hole with silence, then carry on
            std::vector<int16_t> sil((size_t)frameLength * 2, 0);
            int guard = 0;
            while (nextSeq != seq && guard++ < 700) { deliver(sil); ++nextSeq; }
            drain();
        }
        void askRetransmit() {
            if (!haveSenderCtrl || ctrlSock == RAOP_INVALID || pending.empty()) return;
            double t = nowSec();
            if (t - lastRetransAsk < 0.03) return;
            lastRetransAsk = t;
            uint16_t first = nextSeq, count = (uint16_t)std::min<int>(sdiff(pending.begin()->first, nextSeq), 32);
            if (count == 0) return;
            uint8_t rq[8] = { 0x80, 0xD5, 0x00, 0x01, (uint8_t)(first >> 8), (uint8_t)first, (uint8_t)(count >> 8), (uint8_t)count };
            sendto(ctrlSock, (const char*)rq, sizeof(rq), 0, (sockaddr*)&senderCtrl, sizeof(senderCtrl));
        }
        void housekeeping() {
            std::lock_guard<std::mutex> lk(pmu);
            if (pending.empty()) { gapSince = 0.0; return; }
            double t = nowSec();
            if (gapSince > 0.0 && t - gapSince > 0.25) { skipTo(pending.begin()->first); gapSince = 0.0; }   // retransmit never came
            else askRetransmit();
        }
    };

    const aircrypto::RsaKey& rsa() { static aircrypto::RsaKey k; return k; }

    RaopHandler h_;
    uint8_t deviceId_[6] = {};
    raop_sock_t listen_ = RAOP_INVALID;
    int port_ = 0;
    std::atomic<bool> running_{false}, streaming_{false};
    std::thread thread_;
    std::mutex connMu_;
    std::vector<std::shared_ptr<Conn>> conns_;
    Conn* active_ = nullptr;
};
