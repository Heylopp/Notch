// AirPlayMirror.cpp -- see AirPlayMirror.h. Protocol knowledge here comes from UxPlay / RPiPlay (GPL-3.0) and
// from the AirPlay-Windows project; the code itself is written for this app and uses no external libraries.
#ifdef _MSC_VER
#define _CRT_SECURE_NO_WARNINGS
#endif
#include "AirPlayMirror.h"
#include "AacEld.h"
#include "AirCrypto.h"
#include "Alac.h"
#include "Bplist.h"
#include "MirrorCrypto.h"
#include "Mdns.h"
#include "NetCompat.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

extern "C" void playfair_decrypt(unsigned char* message3, unsigned char* cipherText, unsigned char* keyOut);
extern const unsigned char kFairPlayReply[4][142];
extern const unsigned char kFairPlayHeader[12];

namespace {

using clk = std::chrono::steady_clock;
const char* kServer = "AirTunes/220.68";
const char* kFeatures = "0x5A7FFEE6,0x0";        // mirroring + audio; no HLS video, no HEVC (the notch decodes H.264)
// What the iPhone shows next to "Notch Video" in Screen Mirroring is chosen by this model id: "AppleTV..." draws the
// Apple TV icon (what AirPlay normally looks like). Keep it on AppleTV3,2 -- that is the id the whole handshake was
// tested with.
const char* kModel = "AppleTV3,2";
const char* kSrcVers = "220.68";

// ------------------------------------------------------------------------------------------------ log
// One small file, rewritten on every start and capped, so it can never grow into the hundreds of MB.
struct Log {
    std::mutex mu; FILE* f = nullptr; size_t written = 0; bool toStderr = false;
    void open(const std::string& path) {
        std::lock_guard<std::mutex> lk(mu);
        if (f) { fclose(f); f = nullptr; }
        written = 0;
        f = fopen(path.c_str(), "w");
        toStderr = std::getenv("AIRPLAY_MIRROR_STDERR") != nullptr;
    }
    void close() { std::lock_guard<std::mutex> lk(mu); if (f) { fclose(f); f = nullptr; } }
    void print(const char* fmt, ...) {
        char line[512]; va_list ap; va_start(ap, fmt); vsnprintf(line, sizeof(line), fmt, ap); va_end(ap);
        std::lock_guard<std::mutex> lk(mu);
        static const auto t0 = clk::now();
        double t = std::chrono::duration<double>(clk::now() - t0).count();
        if (f && written < 256 * 1024) {
            int n = fprintf(f, "[%8.3f] %s\n", t, line); fflush(f);
            if (n > 0) written += (size_t)n;
        }
        if (toStderr) fprintf(stderr, "[%8.3f] %s\n", t, line);
    }
};
Log g_log;
#define MLOG(...) g_log.print(__VA_ARGS__)

std::string hexOf(const uint8_t* p, size_t n) {
    static const char* d = "0123456789abcdef"; std::string s; s.reserve(n * 2);
    for (size_t i = 0; i < n; ++i) { s += d[p[i] >> 4]; s += d[p[i] & 15]; }
    return s;
}

// ------------------------------------------------------------------------------------------------ socket helpers
void setNoDelay(raop_sock_t s) { int on = 1; setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char*)&on, sizeof(on)); }

bool waitReadable(raop_sock_t s, int ms) {
    fd_set fds; FD_ZERO(&fds); FD_SET(s, &fds);
    timeval tv{ ms / 1000, (ms % 1000) * 1000 };
    return select((int)s + 1, &fds, nullptr, nullptr, &tv) > 0;
}
// Returns bytes read, 0 = peer closed, -1 = error / stopped, -2 = nothing yet (timeout).
int recvSome(raop_sock_t s, uint8_t* buf, int n, int ms) {
    if (!waitReadable(s, ms)) return -2;
    int r = (int)recv(s, (char*)buf, n, 0);
    return r > 0 ? r : (r == 0 ? 0 : -1);
}
bool sendAll(raop_sock_t s, const uint8_t* p, size_t n) {
    while (n) {
        int r = (int)send(s, (const char*)p, (int)std::min<size_t>(n, 1 << 20), 0);
        if (r <= 0) return false;
        p += r; n -= (size_t)r;
    }
    return true;
}
// Binds a socket on any IPv4 interface. port 0 = pick one. Returns the bound port through `port`.
raop_sock_t bindSocket(int type, uint16_t& port, bool reuse) {
    raop_sock_t s = socket(AF_INET, type, 0);
    if (s == RAOP_INVALID) return s;
#ifndef _WIN32
    if (reuse) { int on = 1; setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char*)&on, sizeof(on)); }
#else
    (void)reuse;
#endif
    sockaddr_in a{}; a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_ANY); a.sin_port = htons(port);
    if (bind(s, (sockaddr*)&a, sizeof(a)) != 0) { raopClose(s); return RAOP_INVALID; }
    raop_socklen_t l = sizeof(a);
    if (getsockname(s, (sockaddr*)&a, &l) == 0) port = ntohs(a.sin_port);
    return s;
}
std::string peerIp(raop_sock_t s) {
    sockaddr_in a{}; raop_socklen_t l = sizeof(a); char ip[64] = "";
    if (getpeername(s, (sockaddr*)&a, &l) == 0) inet_ntop(AF_INET, &a.sin_addr, ip, sizeof(ip));
    return ip;
}

// ------------------------------------------------------------------------------------------------ requests / responses
struct Request {
    std::string method, uri, version;
    std::map<std::string, std::string> headers;      // keys lower-cased
    std::vector<uint8_t> body;
    std::string header(const char* k) const { auto it = headers.find(k); return it == headers.end() ? std::string() : it->second; }
};
std::string lower(std::string s) { for (auto& c : s) c = (char)std::tolower((unsigned char)c); return s; }
std::string trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t"), b = s.find_last_not_of(" \t\r");
    return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
}

struct Response {
    int code = 200; std::string text = "OK"; std::string contentType;
    std::vector<std::pair<std::string, std::string>> headers;
    std::vector<uint8_t> body;
    bool silent = false, closeAfter = false;
};

std::vector<uint8_t> serialize(const Request& rq, const Response& r) {
    std::string ver = rq.version.rfind("RTSP/", 0) == 0 || rq.version.rfind("HTTP/", 0) == 0 ? rq.version : "RTSP/1.0";
    std::string h = ver + " " + std::to_string(r.code) + " " + r.text + "\r\n";
    h += std::string("Server: ") + kServer + "\r\n";
    std::string cseq = rq.header("cseq"); if (!cseq.empty()) h += "CSeq: " + cseq + "\r\n";
    for (auto& kv : r.headers) h += kv.first + ": " + kv.second + "\r\n";
    if (!r.contentType.empty()) h += "Content-Type: " + r.contentType + "\r\n";
    h += "Content-Length: " + std::to_string(r.body.size()) + "\r\n\r\n";
    std::vector<uint8_t> out(h.begin(), h.end());
    out.insert(out.end(), r.body.begin(), r.body.end());
    return out;
}

// ------------------------------------------------------------------------------------------------ media streams
// The H.264 mirror stream: iOS connects over TCP and sends 128-byte headers followed by payloads.
//   header: [0..3] payload size (LE)  [4] kind (0 video, 1 codec config, 2 heartbeat, 5 stats)  [8..15] NTP time (LE)
struct MirrorStream {
    raop_sock_t listenSock = RAOP_INVALID;
    uint16_t port = 0;
    std::atomic<bool> run{ false };
    std::thread th;
    mcrypto::AesCtr ctr;
    AirPlayMirror::Events ev;
    std::atomic<raop_sock_t> client{ RAOP_INVALID };
    std::atomic<uint64_t> frames{ 0 };

    bool start(const uint8_t key[16], const uint8_t iv[16]) {
        ctr.init(key, iv);
        port = 0;
        listenSock = bindSocket(SOCK_STREAM, port, true);
        if (listenSock == RAOP_INVALID || listen(listenSock, 2) != 0) { if (listenSock != RAOP_INVALID) raopClose(listenSock); listenSock = RAOP_INVALID; return false; }
        run = true;
        th = std::thread([this] { loop(); });
        return true;
    }
    void stop() {
        if (!run.exchange(false) && !th.joinable()) return;
        raop_sock_t c = client.load(); if (c != RAOP_INVALID) raopShutdown(c);
        if (th.joinable()) th.join();
        if (listenSock != RAOP_INVALID) { raopClose(listenSock); listenSock = RAOP_INVALID; }
    }
    ~MirrorStream() { stop(); }

    static bool readExact(raop_sock_t s, uint8_t* p, size_t n, std::atomic<bool>& run) {
        size_t got = 0;
        while (got < n) {
            if (!run) return false;
            int r = recvSome(s, p + got, (int)(n - got), 200);
            if (r == -2) continue;
            if (r <= 0) return false;
            got += (size_t)r;
        }
        return true;
    }
    // Decrypted payload is a run of [4-byte big-endian length][NAL]. Rewrite each length as an Annex-B start code.
    static bool toAnnexB(uint8_t* p, size_t n, bool& idr) {
        idr = false; size_t pos = 0;
        while (pos < n) {
            if (pos + 5 > n) return false;
            uint32_t len = (uint32_t)p[pos] << 24 | (uint32_t)p[pos + 1] << 16 | (uint32_t)p[pos + 2] << 8 | p[pos + 3];
            if (len == 0 || pos + 4 + len > n || (p[pos + 4] & 0x80)) return false;
            if ((p[pos + 4] & 0x1F) == 5) idr = true;
            p[pos] = 0; p[pos + 1] = 0; p[pos + 2] = 0; p[pos + 3] = 1;
            pos += 4 + len;
        }
        return true;
    }
    void loop() {
        raop_sock_t c = RAOP_INVALID;
        while (run) {                                                       // wait for the phone to connect
            if (!waitReadable(listenSock, 100)) continue;
            c = accept(listenSock, nullptr, nullptr);
            if (c != RAOP_INVALID) break;
        }
        if (c == RAOP_INVALID) return;
        client = c; setNoDelay(c);
        int rb = 1 << 20; setsockopt(c, SOL_SOCKET, SO_RCVBUF, (const char*)&rb, sizeof(rb));
        MLOG("mirror: phone connected to the video port");
        uint8_t hdr[128]; std::vector<uint8_t> payload; uint64_t n = 0, bytes = 0; uint64_t bad = 0;
        while (run) {
            if (!readExact(c, hdr, sizeof(hdr), run)) break;
            uint32_t size = hdr[0] | hdr[1] << 8 | hdr[2] << 16 | (uint32_t)hdr[3] << 24;
            uint8_t kind = hdr[4];
            uint64_t ts = 0; for (int i = 7; i >= 0; --i) ts = (ts << 8) | hdr[8 + i];
            if (size > 4'000'000) { MLOG("mirror: absurd payload size %u, dropping the stream", size); break; }
            payload.resize(size);
            if (size && !readExact(c, payload.data(), size, run)) break;
            ++n; bytes += size; frames = n;
            if (kind == 1) {                                                // codec config: an avcC record, not encrypted
                MLOG("mirror: video config, %u bytes (profile %02x level %02x)", size, size > 3 ? payload[1] : 0, size > 3 ? payload[3] : 0);
                if (ev.onConfig && size >= 8 && payload[0] == 1) ev.onConfig(payload.data(), size);
            } else if (kind == 0 && size >= 5) {                            // video: AES-CTR, then AVCC -> Annex B
                ctr.crypt(payload.data(), size);
                bool idr = false;
                if (!toAnnexB(payload.data(), size, idr)) {
                    if (++bad <= 5) MLOG("mirror: frame %llu did not decrypt to valid H.264 (wrong key?)", (unsigned long long)n);
                } else {
                    if (n <= 3 || idr) MLOG("mirror: frame %llu %s %u bytes", (unsigned long long)n, idr ? "IDR" : "P", size);
                    if (ev.onFrame) ev.onFrame(payload.data(), size, idr, ts);
                }
            }
            if (n % 600 == 0) MLOG("mirror: %llu frames, %llu KB, %llu undecodable", (unsigned long long)n, (unsigned long long)(bytes / 1024), (unsigned long long)bad);
        }
        MLOG("mirror: video stream ended after %llu frames (%llu undecodable)", (unsigned long long)n, (unsigned long long)bad);
        client = RAOP_INVALID; raopClose(c);
    }
};

// The phone sends its system audio over UDP (RTP). The ports must exist and be read; whatever arrives on the data
// port is handed to `onData` (decrypt + decode + play, see AudioPipe). The control port is only drained.
struct AudioDrain {
    raop_sock_t dataSock = RAOP_INVALID, ctrlSock = RAOP_INVALID;
    uint16_t dataPort = 0, ctrlPort = 0;
    std::function<void(const uint8_t*, size_t)> onData;      // set before start()
    std::atomic<bool> run{ false };
    std::thread th;
    bool start() {
        dataSock = bindSocket(SOCK_DGRAM, dataPort, false); ctrlSock = bindSocket(SOCK_DGRAM, ctrlPort, false);
        if (dataSock == RAOP_INVALID || ctrlSock == RAOP_INVALID) { stop(); return false; }
        run = true;
        th = std::thread([this] {
            std::vector<uint8_t> buf(4096);
            while (run) {
                fd_set fds; FD_ZERO(&fds); FD_SET(dataSock, &fds); FD_SET(ctrlSock, &fds);
                timeval tv{ 0, 200000 };
                int mx = (int)std::max(dataSock, ctrlSock) + 1;
                if (select(mx, &fds, nullptr, nullptr, &tv) <= 0) continue;
                if (FD_ISSET(dataSock, &fds)) {
                    int n = (int)recvfrom(dataSock, (char*)buf.data(), (int)buf.size(), 0, nullptr, nullptr);
                    if (n > 0 && onData) onData(buf.data(), (size_t)n);
                }
                if (FD_ISSET(ctrlSock, &fds)) recvfrom(ctrlSock, (char*)buf.data(), (int)buf.size(), 0, nullptr, nullptr);
            }
        });
        return true;
    }
    void stop() {
        run = false; if (th.joinable()) th.join();
        if (dataSock != RAOP_INVALID) { raopClose(dataSock); dataSock = RAOP_INVALID; }
        if (ctrlSock != RAOP_INVALID) { raopClose(ctrlSock); ctrlSock = RAOP_INVALID; }
    }
    ~AudioDrain() { stop(); }
};

// The phone's sound: RTP packets, payload AES-128-CBC encrypted (session key + the SETUP "eiv"), then ALAC (ct 2),
// AAC-ELD (ct 8, what iOS uses for a mirrored screen) or plain PCM (ct 1). Decoded to interleaved stereo int16 and
// handed to Events::onAudio.
struct AudioPipe {
    AirPlayMirror::Events ev;
    int ct = 8, sampleRate = 44100, spf = 480;
    uint8_t iv[16] = { 0 };
    std::unique_ptr<aircrypto::Aes128> aes;
    AlacDecoder alac; AacEldDecoder eld;
    std::atomic<bool> needReset{ true };                       // set by FLUSH: the next packet starts a new sequence
    bool haveSeq = false; uint16_t lastSeq = 0;
    int bad = 0; bool loggedFirst = false; unsigned long long packets = 0, late = 0;
    std::vector<uint8_t> buf; std::vector<int16_t> pcm = std::vector<int16_t>(8192 * 2);

    bool init(int ctIn, int srIn, int spfIn, uint32_t audioFormat, const uint8_t key[16], const uint8_t ivIn[16]) {
        // iOS names the codec in "ct"; "audioFormat" is a bit mask of the same thing (bits 2-17 PCM, 18-21 ALAC, 22-23 AAC-LC, 24-27 AAC-ELD)
        ct = ctIn;
        if (ct == 0 && audioFormat) ct = (audioFormat & 0x0F000000u) ? 8 : (audioFormat & 0x00C00000u) ? 4 : (audioFormat & 0x003C0000u) ? 2 : 1;
        sampleRate = (srIn == 32000 || srIn == 44100 || srIn == 48000) ? srIn : 44100;
        if (srIn == 0 && (audioFormat & ((1u << 25) | (1u << 23) | (1u << 21)))) sampleRate = 48000;
        spf = spfIn > 0 && spfIn <= 4096 ? spfIn : (ct == 8 ? 480 : 352);
        std::memcpy(iv, ivIn, 16);
        aes = std::make_unique<aircrypto::Aes128>(key);
        if (ct == 8) return eld.init(sampleRate, 2);
        if (ct == 2) { AlacDecoder::Config c; c.frameLength = spf; return alac.init(c); }
        return ct == 1;                                           // PCM needs no decoder; ct 4 (AAC-LC) is not supported
    }
    void flush() { needReset = true; }

    void onPacket(const uint8_t* d, size_t n) {
        if (n < 14 || (d[0] >> 6) != 2) return;                   // not RTP
        if ((d[1] & 0x7F) == 0x56) return;                        // a retransmission wrapper: not used
        if (needReset.exchange(false)) { haveSeq = false; if (ct == 8) eld.reset(); }
        uint16_t seq = (uint16_t)((d[2] << 8) | d[3]);
        if (haveSeq && (int16_t)(seq - lastSeq) <= 0) { ++late; return; }   // duplicate or too late
        haveSeq = true; lastSeq = seq;
        size_t len = n - 12;
        buf.assign(d + 12, d + n);
        aes->cbcDecrypt(iv, buf.data(), buf.data(), len);          // whole 16-byte blocks only; the tail stays as sent
        int frames = -1;
        if (ct == 8) {
            frames = eld.decode(buf.data(), len, pcm.data());
        } else if (ct == 2) {
            frames = alac.decode(buf.data(), len, pcm.data(), spf);
        } else if (ct == 1) {                                     // big-endian 16-bit stereo
            frames = (int)std::min<size_t>(len / 4, 8192);
            for (int i = 0; i < frames * 2; ++i) pcm[(size_t)i] = (int16_t)((buf[(size_t)i * 2] << 8) | buf[(size_t)i * 2 + 1]);
        }
        if (frames <= 0) {
            if (++bad <= 5) MLOG("audio: a packet (ct %d, %zu bytes) could not be decoded (error %d)", ct, len, frames);
            return;
        }
        if (!loggedFirst) { loggedFirst = true; MLOG("audio: first packet decoded (%d frames, %d Hz, ct %d)", frames, sampleRate, ct); }
        ++packets;
        if (ev.onAudio) ev.onAudio(pcm.data(), frames, sampleRate);
    }
};

// iOS keeps a clock server on its "timingPort" and drops the session after ~8 s if nobody asks it the time.
struct TimingPoller {
    raop_sock_t sock = RAOP_INVALID; uint16_t localPort = 0;
    std::atomic<bool> run{ false };
    std::thread th;
    static void put32(uint8_t* b, uint32_t v) { b[0] = v >> 24; b[1] = v >> 16; b[2] = v >> 8; b[3] = (uint8_t)v; }
    static void putNtp(uint8_t* b) {
        using namespace std::chrono;
        uint64_t ns = (uint64_t)duration_cast<nanoseconds>(system_clock::now().time_since_epoch()).count();
        put32(b, (uint32_t)(ns / 1000000000ULL + 2208988800ULL));
        put32(b + 4, (uint32_t)(((ns % 1000000000ULL) << 32) / 1000000000ULL));
    }
    bool bind() { sock = bindSocket(SOCK_DGRAM, localPort, false); return sock != RAOP_INVALID; }
    void start(const std::string& ip, uint16_t port) {
        if (sock == RAOP_INVALID || port == 0) return;
        run = true;
        th = std::thread([this, ip, port] {
            sockaddr_in to{}; to.sin_family = AF_INET; to.sin_port = htons(port); inet_pton(AF_INET, ip.c_str(), &to.sin_addr);
            uint8_t req[32] = { 0x80, 0xd2, 0x00, 0x07 }, resp[128];
            uint64_t sent = 0, got = 0;
            while (run) {
                putNtp(req + 24);
                sendto(sock, (const char*)req, sizeof(req), 0, (sockaddr*)&to, sizeof(to)); ++sent;
                if (waitReadable(sock, 1000)) { if (recvfrom(sock, (char*)resp, sizeof(resp), 0, nullptr, nullptr) >= 32) ++got; }
                if (sent == 1 || sent % 20 == 0) MLOG("timing: asked the phone for the time %llu times, %llu answers", (unsigned long long)sent, (unsigned long long)got);
                for (int i = 0; i < 30 && run; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
        });
    }
    void stop() {
        run = false; if (th.joinable()) th.join();
        if (sock != RAOP_INVALID) { raopClose(sock); sock = RAOP_INVALID; }
    }
    ~TimingPoller() { stop(); }
};

} // namespace

// ================================================================================================ Impl
struct AirPlayMirror::Impl {
    Config cfg; Events ev;
    uint8_t seed[32] = {0}, pub[32] = {0};
    std::string deviceId, pi;
    raop_sock_t listenSock = RAOP_INVALID;
    uint16_t port = 0;
    std::atomic<bool> running{ false };
    std::thread acceptTh;
    MdnsResponder mdnsAirplay, mdnsRaop;

    struct Conn {
        raop_sock_t sock = RAOP_INVALID; std::string ip;
        std::thread th; std::atomic<bool> done{ false };
        // pair-verify
        int pvState = 0; uint8_t clientX[32], clientEd[32], serverX[32], ecdh[32]; mcrypto::AesCtr pvCtr;
        // FairPlay
        int fpState = 0; std::vector<uint8_t> keymsg;
        // session
        bool haveKey = false; uint8_t aesKey[16]; bool haveIv = false; uint8_t aesIv[16] = { 0 }; std::string phone, model;
        std::unique_ptr<MirrorStream> mirror; std::unique_ptr<AudioDrain> audio; std::shared_ptr<AudioPipe> pipe; std::unique_ptr<TimingPoller> timing;
        bool owner = false;                                                    // this connection is the active mirroring session
    };
    std::mutex connMu; std::vector<std::shared_ptr<Conn>> conns;
    std::atomic<bool> activeFlag{ false };
    std::mutex nameMu; std::string activeName, statusLine = "idle", activeIp;

    void setStatus(const std::string& s) { std::lock_guard<std::mutex> lk(nameMu); statusLine = s; MLOG("status: %s", s.c_str()); }

    // ---------------------------------------------------------------------------------------- identity / mDNS
    bool loadIdentity(const std::string& dir) {
        std::filesystem::path p = std::filesystem::path(dir) / "mirror_identity.bin";
        bool have = false;
        if (FILE* f = fopen(p.string().c_str(), "rb")) { have = fread(seed, 1, 32, f) == 32; fclose(f); }
        if (!have) {
            mcrypto::randomBytes(seed, 32);
            if (FILE* f = fopen(p.string().c_str(), "wb")) { fwrite(seed, 1, 32, f); fclose(f); }
            else MLOG("identity: could not save %s (a new one will be made next start)", p.string().c_str());
        }
        mcrypto::ed25519Public(pub, seed);
        uint8_t h[64]; mcrypto::Sha512::hash(seed, 32, h);                   // stable id + uuid derived from the identity
        uint8_t id[6]; std::memcpy(id, h, 6); id[0] = (uint8_t)((id[0] & 0xFE) | 0x02);   // locally administered, unicast
        char b[32]; std::snprintf(b, sizeof(b), "%02X:%02X:%02X:%02X:%02X:%02X", id[0], id[1], id[2], id[3], id[4], id[5]);
        deviceId = b;
        char u[48]; std::snprintf(u, sizeof(u), "%02x%02x%02x%02x-%02x%02x-4%01x%02x-8%01x%02x-%02x%02x%02x%02x%02x%02x", h[8], h[9], h[10], h[11], h[12], h[13], h[14] & 15, h[15], h[16] & 15, h[17], h[18], h[19], h[20], h[21], h[22], h[23]);
        pi = u;
        return true;
    }
    void startMdns() {
        std::string hex; for (char c : deviceId) if (c != ':') hex += c;
        std::string pk = hexOf(pub, 32);
        MdnsResponder::Service a;
        a.type = "_airplay._tcp"; a.instance = cfg.name; a.host = "Notch-Video"; a.port = port;
        a.txt = { "deviceid=" + deviceId, std::string("features=") + kFeatures, "flags=0x4", std::string("model=") + kModel,
                  "pi=" + pi, "pk=" + pk, "pw=false", std::string("srcvers=") + kSrcVers, "vv=2" };
        MdnsResponder::Service r;
        r.type = "_raop._tcp"; r.instance = hex + "@" + cfg.name; r.host = "Notch-Video"; r.port = port;
        r.txt = { "txtvers=1", "ch=2", "cn=0,1,2,3", "da=true", "et=0,3,5", std::string("ft=") + kFeatures, "md=0,1,2",
                  std::string("am=") + kModel, "rhd=5.6.0.0", "pk=" + pk, "pw=false", "sf=0x4", "sr=44100", "ss=16", "sv=false",
                  "tp=UDP", "vn=65537", std::string("vs=") + kSrcVers, "vv=2" };
        mdnsAirplay.start(a); mdnsRaop.start(r);
        MLOG("mdns: advertising \"%s\" (device %s) on port %u", cfg.name.c_str(), deviceId.c_str(), (unsigned)port);
    }

    // ---------------------------------------------------------------------------------------- handlers
    static Response status(int code, const char* text) { Response r; r.code = code; r.text = text; return r; }

    Response handleInfo() {
        using bplist::Value;
        Value d = Value::dict();
        uint64_t feat = std::strtoull(std::string(kFeatures).substr(0, std::string(kFeatures).find(',')).c_str(), nullptr, 16);
        d.set("deviceID", Value::string(deviceId)).set("deviceid", Value::string(deviceId)).set("macAddress", Value::string(deviceId))
         .set("model", Value::string(kModel)).set("name", Value::string(cfg.name)).set("pi", Value::string(pi))
         .set("sourceVersion", Value::string(kSrcVers)).set("srcvers", Value::string(kSrcVers))
         .set("features", Value::integer(feat)).set("statusFlags", Value::integer(68)).set("vv", Value::integer(2))
         .set("keepAliveLowPower", Value::boolean(true)).set("keepAliveSendStatsAsBody", Value::boolean(true))
         .set("pk", Value::data(pub, 32));
        Value disp = Value::dict();
        disp.set("features", Value::integer(14)).set("width", Value::integer(1920)).set("height", Value::integer(1080))
            .set("widthPixels", Value::integer(1920)).set("heightPixels", Value::integer(1080))
            .set("widthPhysical", Value::integer(0)).set("heightPhysical", Value::integer(0))
            .set("refreshRate", Value::integer(60)).set("maxFPS", Value::integer(60)).set("rotation", Value::integer(0))
            .set("overscanned", Value::boolean(false)).set("uuid", Value::string("e5f7a168-f1f9-4f51-9f9e-6a9cc0c8cc9f"));
        Value displays = Value::array(); displays.push(disp); d.set("displays", displays);
        Value fmts = Value::array();
        const uint64_t audioMask = cfg.audioAlacOnly ? 0x003FFFFCu : 0x03FFFFFCu;   // PCM + ALAC (+ AAC-LC/ELD unless ALAC-only)
        for (int t : { 100, 101 }) { Value f = Value::dict(); f.set("type", Value::integer(t)).set("audioInputFormats", Value::integer(audioMask)).set("audioOutputFormats", Value::integer(audioMask)); fmts.push(f); }
        d.set("audioFormats", fmts);
        Value lat = Value::array(); { Value l = Value::dict(); l.set("audioType", Value::string("default")).set("type", Value::integer(100)).set("inputLatencyMicros", Value::integer(3000)).set("outputLatencyMicros", Value::integer(90000)); lat.push(l); }
        d.set("audioLatencies", lat);
        Response r; r.contentType = "application/x-apple-binary-plist"; r.body = bplist::serialize(d);
        return r;
    }

    Response handlePairVerify(Conn& c, const Request& rq) {
        Response r; r.contentType = "application/octet-stream";
        const auto& b = rq.body;
        if (b.size() < 4) return status(400, "Bad Request");
        if (b[0] != 0) {                                                       // round 1: keys in, our key + signature out
            if (b.size() < 4 + 32 + 32) return status(400, "Bad Request");
            std::memcpy(c.clientX, b.data() + 4, 32); std::memcpy(c.clientEd, b.data() + 36, 32);
            uint8_t secret[32]; mcrypto::randomBytes(secret, 32);
            mcrypto::x25519Public(c.serverX, secret);
            mcrypto::x25519(c.ecdh, secret, c.clientX);
            uint8_t key[64], iv[64];
            { mcrypto::Sha512 s; s.update("Pair-Verify-AES-Key", 19); s.update(c.ecdh, 32); s.final(key); }
            { mcrypto::Sha512 s; s.update("Pair-Verify-AES-IV", 18); s.update(c.ecdh, 32); s.final(iv); }
            c.pvCtr.init(key, iv);
            uint8_t both[64], sig[64]; std::memcpy(both, c.serverX, 32); std::memcpy(both + 32, c.clientX, 32);
            mcrypto::ed25519Sign(sig, both, 64, seed);
            c.pvCtr.crypt(sig, 64);
            r.body.assign(c.serverX, c.serverX + 32); r.body.insert(r.body.end(), sig, sig + 64);
            c.pvState = 1;
            MLOG("pair-verify: round 1 answered");
            return r;
        }
        if (c.pvState != 1 || b.size() < 4 + 64) return status(470, "Connection Authorization Required");
        uint8_t sig[64]; std::memcpy(sig, b.data() + 4, 64); c.pvCtr.crypt(sig, 64);
        uint8_t both[64]; std::memcpy(both, c.clientX, 32); std::memcpy(both + 32, c.serverX, 32);
        if (!mcrypto::ed25519Verify(sig, both, 64, c.clientEd)) { MLOG("pair-verify: the phone's signature was REJECTED"); c.pvState = 0; return status(470, "Connection Authorization Required"); }
        c.pvState = 2; MLOG("pair-verify: phone verified");
        return r;
    }

    Response handleFpSetup(Conn& c, const Request& rq) {
        Response r; r.contentType = "application/octet-stream";
        const auto& b = rq.body;
        if (b.size() < 5 || std::memcmp(b.data(), "FPLY", 4) != 0 || b[4] != 3) return status(400, "Bad Request");
        if (b.size() == 16) {                                                   // msg1 -> one of four recorded replies
            uint8_t mode = b[14];
            if (mode > 3) { MLOG("fp-setup: unknown mode %u", mode); return status(400, "Bad Request"); }
            r.body.assign(kFairPlayReply[mode], kFairPlayReply[mode] + 142);
            c.fpState = 1; MLOG("fp-setup: msg1 (mode %u) answered", mode);
            return r;
        }
        if (b.size() == 164 && c.fpState == 1) {                                // msg3 -> header + 20 bytes of msg3
            if (b[12] > 3) { MLOG("fp-setup: msg3 has an invalid mode byte (%u)", b[12]); return status(400, "Bad Request"); }   // playfair indexes tables with it
            c.keymsg = b;
            r.body.assign(kFairPlayHeader, kFairPlayHeader + 12); r.body.insert(r.body.end(), b.begin() + 144, b.begin() + 164);
            c.fpState = 2; MLOG("fp-setup: msg3 answered, FairPlay handshake done");
            return r;
        }
        MLOG("fp-setup: unexpected body (%zu bytes, state %d)", b.size(), c.fpState);
        return status(400, "Bad Request");
    }

    Response handleSetup(Conn& c, const Request& rq) {
        using bplist::Value;
        Value root;
        if (rq.body.empty() || !bplist::parse(rq.body.data(), rq.body.size(), root) || root.type != Value::Dict) {
            MLOG("SETUP: body is not a property list"); return status(400, "Bad Request");
        }
        // One phone at a time: a second phone gets "busy" instead of mixing two streams.
        if (activeFlag && !c.owner) {
            std::lock_guard<std::mutex> lk(nameMu);
            if (activeIp != c.ip) { MLOG("SETUP: refused, already mirroring %s", activeName.c_str()); Response b = status(503, "Service Unavailable"); b.closeAfter = true; return b; }
        }
        Value out = Value::dict();
        const auto* ekey = root.dataOf("ekey"); const auto* eiv = root.dataOf("eiv");
        if (ekey && eiv) {                                                      // --- session: recover the stream key, start the clock
            c.phone = root.strOr("name", "iPhone"); c.model = root.strOr("model");
            if (root.boolOr("isRemoteControlOnly")) { MLOG("SETUP: remote-control-only is not supported"); return status(500, "Internal Server Error"); }
            if (c.fpState == 2 && ekey->size() == 72) {
                uint8_t km[164], ek[72], raw[16] = {0};
                std::memcpy(km, c.keymsg.data(), 164); std::memcpy(ek, ekey->data(), 72);
                playfair_decrypt(km, ek, raw);
                uint8_t h[64]; { mcrypto::Sha512 s; s.update(raw, 16); s.update(c.ecdh, 32); s.final(h); }
                std::memcpy(c.aesKey, h, 16); c.haveKey = c.pvState == 2;
                if (eiv->size() == 16) { std::memcpy(c.aesIv, eiv->data(), 16); c.haveIv = true; }
                MLOG("SETUP: stream key recovered for \"%s\" (%s)%s", c.phone.c_str(), c.model.c_str(), c.haveKey ? "" : " -- but the phone was not verified");
            } else MLOG("SETUP: cannot recover the stream key (FairPlay state %d, key %zu bytes)", c.fpState, ekey->size());
            c.timing = std::make_unique<TimingPoller>();
            if (!c.timing->bind()) return status(500, "Internal Server Error");
            c.timing->start(c.ip, (uint16_t)root.uintOr("timingPort"));
            out.set("eventPort", Value::integer(0)).set("timingPort", Value::integer(c.timing->localPort));
            setStatus("phone " + c.phone + " set up a session");
        }
        const Value* streams = root.get("streams");
        if (streams && streams->type == Value::Array) {                          // --- streams: open the video + audio ports
            Value arr = Value::array();
            for (auto& s : streams->a) {
                int type = (int)s.uintOr("type");
                Value o = Value::dict(); o.set("type", Value::integer((uint64_t)type));
                if (type == 110) {
                    uint64_t sid = s.uintOr("streamConnectionID");
                    c.mirror = std::make_unique<MirrorStream>(); c.mirror->ev = ev;
                    uint8_t key[16], iv[16], h[64];
                    std::string sk = "AirPlayStreamKey" + std::to_string((unsigned long long)sid), si = "AirPlayStreamIV" + std::to_string((unsigned long long)sid);
                    { mcrypto::Sha512 x; x.update(sk.data(), sk.size()); x.update(c.aesKey, 16); x.final(h); std::memcpy(key, h, 16); }
                    { mcrypto::Sha512 x; x.update(si.data(), si.size()); x.update(c.aesKey, 16); x.final(h); std::memcpy(iv, h, 16); }
                    if (!c.mirror->start(key, iv)) { MLOG("SETUP: could not open the video port"); return status(500, "Internal Server Error"); }
                    o.set("dataPort", Value::integer(c.mirror->port));
                    MLOG("SETUP: video stream open on port %u", (unsigned)c.mirror->port);
                    c.owner = true; activeFlag = true;
                    { std::lock_guard<std::mutex> lk(nameMu); activeName = c.phone; activeIp = c.ip; }
                    if (ev.onModel && !c.model.empty()) ev.onModel(c.model);   // before onConnected: the notch shape follows the phone
                    if (ev.onConnected) ev.onConnected(c.phone);
                    setStatus("mirroring " + c.phone);
                } else if (type == 96) {
                    int ct = (int)s.uintOr("ct"), spf = (int)s.uintOr("spf"), sr = (int)s.uintOr("sr"); uint32_t af = (uint32_t)s.uintOr("audioFormat");
                    c.audio = std::make_unique<AudioDrain>();
                    c.pipe.reset();
                    if (ev.onAudio && c.haveKey && c.haveIv) {
                        auto pipe = std::make_shared<AudioPipe>(); pipe->ev = ev;
                        if (pipe->init(ct, sr, spf, af, c.aesKey, c.aesIv)) {
                            c.pipe = pipe;
                            c.audio->onData = [pipe](const uint8_t* d, size_t n) { pipe->onPacket(d, n); };
                        } else MLOG("SETUP: audio format ct %d is not supported -- no sound", ct);
                    } else MLOG("SETUP: audio will not be played (%s)", ev.onAudio ? "no stream key" : "sound is off");
                    if (!c.audio->start()) return status(500, "Internal Server Error");
                    o.set("dataPort", Value::integer(c.audio->dataPort)).set("controlPort", Value::integer(c.audio->ctrlPort));
                    MLOG("SETUP: audio stream ports %u/%u (ct %d, %d Hz, %d samples/packet, audioFormat 0x%X)", (unsigned)c.audio->dataPort, (unsigned)c.audio->ctrlPort,
                         c.pipe ? c.pipe->ct : ct, c.pipe ? c.pipe->sampleRate : sr, c.pipe ? c.pipe->spf : spf, (unsigned)af);
                } else MLOG("SETUP: ignoring stream type %d", type);
                arr.push(o);
            }
            out.set("streams", arr);
        }
        Response r; r.contentType = "application/x-apple-binary-plist"; r.body = bplist::serialize(out);
        r.headers.emplace_back("Session", "1");
        return r;
    }

    void endSession(Conn& c) {
        if (c.mirror) c.mirror->stop();
        if (c.audio) c.audio->stop();
        if (c.timing) c.timing->stop();
        if (c.pipe && ev.onAudioFlush) ev.onAudioFlush();
        c.mirror.reset(); c.audio.reset(); c.pipe.reset(); c.timing.reset();
        if (c.owner) {
            c.owner = false; activeFlag = false;
            { std::lock_guard<std::mutex> lk(nameMu); activeName.clear(); activeIp.clear(); }
            if (ev.onDisconnected) ev.onDisconnected();
            setStatus("idle");
        }
    }

    Response handleTeardown(Conn& c, const Request& rq) {
        Response r; r.headers.emplace_back("Connection", "close");
        bplist::Value root; bool partial = false;
        if (!rq.body.empty() && bplist::parse(rq.body.data(), rq.body.size(), root)) {
            const bplist::Value* s = root.get("streams");
            if (s && s->type == bplist::Value::Array && !s->a.empty()) {
                partial = true;
                for (auto& st : s->a) {
                    int t = (int)st.uintOr("type"); MLOG("TEARDOWN: stream %d", t);
                    if (t == 110 && c.mirror) { c.mirror->stop(); c.mirror.reset(); if (c.owner) { c.owner = false; activeFlag = false; { std::lock_guard<std::mutex> lk(nameMu); activeName.clear(); activeIp.clear(); } if (ev.onDisconnected) ev.onDisconnected(); setStatus("idle"); } }
                    if (t == 96 && c.audio) { c.audio->stop(); c.audio.reset(); c.pipe.reset(); if (ev.onAudioFlush) ev.onAudioFlush(); }
                }
            }
        }
        if (!partial) { MLOG("TEARDOWN: session over"); endSession(c); r.closeAfter = true; }
        return r;
    }

    Response dispatch(Conn& c, const Request& rq) {
        std::string path = rq.uri; size_t q = path.find('?'); if (q != std::string::npos) path.resize(q);
        if (rq.method.rfind("HTTP/", 0) == 0) { Response r; r.silent = true; return r; }       // the phone answering one of its own requests
        MLOG("%s %s (%zu bytes)", rq.method.c_str(), path.c_str(), rq.body.size());
        if (rq.method == "GET" && path == "/info") return handleInfo();
        if (rq.method == "POST" && path == "/pair-setup") { Response r; r.contentType = "application/octet-stream"; r.body.assign(pub, pub + 32); return r; }
        if (rq.method == "POST" && path == "/pair-verify") return handlePairVerify(c, rq);
        if (rq.method == "POST" && path == "/fp-setup") return handleFpSetup(c, rq);
        if (rq.method == "POST" && (path == "/feedback" || path == "/command")) return Response();
        if (rq.method == "OPTIONS") { Response r; r.headers.emplace_back("Public", "ANNOUNCE, SETUP, RECORD, PAUSE, FLUSH, TEARDOWN, OPTIONS, GET_PARAMETER, SET_PARAMETER, POST, GET"); return r; }
        if (rq.method == "SETUP") return handleSetup(c, rq);
        if (rq.method == "RECORD") { Response r; r.headers.emplace_back("Session", "1"); r.headers.emplace_back("Audio-Latency", "0"); return r; }
        if (rq.method == "TEARDOWN") return handleTeardown(c, rq);
        if (rq.method == "GET_PARAMETER") {
            Response r; r.contentType = "text/parameters";
            std::string b(rq.body.begin(), rq.body.end());
            if (b.find("volume") != std::string::npos) { std::string v = "volume: 0.000000\r\n"; r.body.assign(v.begin(), v.end()); }
            return r;
        }
        if (rq.method == "SET_PARAMETER") {                                      // "volume: -12.5" = the phone's volume buttons
            std::string b(rq.body.begin(), rq.body.end());
            size_t v = b.find("volume:");
            if (v != std::string::npos && ev.onVolume) { double db = std::strtod(b.c_str() + v + 7, nullptr); MLOG("volume: %.1f dB", db); ev.onVolume(db); }
            return Response();
        }
        if (rq.method == "FLUSH") { if (c.pipe) c.pipe->flush(); if (ev.onAudioFlush) ev.onAudioFlush(); return Response(); }
        if (rq.method == "PAUSE" || rq.method == "ANNOUNCE") return Response();
        MLOG("unhandled %s %s", rq.method.c_str(), path.c_str());
        return status(501, "Not Implemented");
    }

    // ---------------------------------------------------------------------------------------- connections
    bool readRequest(Conn& c, std::string& buf, Request& rq) {
        rq = Request();
        size_t end;
        uint8_t tmp[4096];
        while ((end = buf.find("\r\n\r\n")) == std::string::npos) {
            if (!running || c.done) return false;
            int n = recvSome(c.sock, tmp, sizeof(tmp), 250);
            if (n == -2) continue;
            if (n <= 0) return false;
            buf.append((char*)tmp, (size_t)n);
            if (buf.size() > 256 * 1024) return false;
        }
        size_t lineEnd = buf.find("\r\n");
        std::string line = buf.substr(0, lineEnd);
        size_t a = line.find(' '), b = a == std::string::npos ? a : line.find(' ', a + 1);
        if (a == std::string::npos || b == std::string::npos) { MLOG("malformed request line"); return false; }
        rq.method = line.substr(0, a); rq.uri = line.substr(a + 1, b - a - 1); rq.version = trim(line.substr(b + 1));
        if (rq.uri.rfind("rtsp://", 0) == 0 || rq.uri.rfind("http://", 0) == 0) {            // absolute URI -> path
            size_t p = rq.uri.find('/', rq.uri.find("://") + 3); rq.uri = p == std::string::npos ? "/" : rq.uri.substr(p);
        }
        size_t pos = lineEnd + 2;
        while (pos < end) {
            size_t e = buf.find("\r\n", pos); if (e == std::string::npos || e > end) e = end;
            std::string h = buf.substr(pos, e - pos); pos = e + 2;
            size_t colon = h.find(':'); if (colon == std::string::npos) continue;
            rq.headers[lower(trim(h.substr(0, colon)))] = trim(h.substr(colon + 1));
        }
        size_t need = 0; { std::string cl = rq.header("content-length"); if (!cl.empty()) need = (size_t)std::strtoull(cl.c_str(), nullptr, 10); }
        if (need > 8 * 1024 * 1024) return false;
        size_t bodyStart = end + 4;
        while (buf.size() < bodyStart + need) {
            if (!running || c.done) return false;
            int n = recvSome(c.sock, tmp, sizeof(tmp), 250);
            if (n == -2) continue;
            if (n <= 0) return false;
            buf.append((char*)tmp, (size_t)n);
        }
        rq.body.assign(buf.begin() + bodyStart, buf.begin() + bodyStart + need);
        buf.erase(0, bodyStart + need);
        return true;
    }

    void serve(std::shared_ptr<Conn> c) {
        MLOG("connection from %s", c->ip.c_str());
        std::string buf; Request rq;
        while (running && !c->done && readRequest(*c, buf, rq)) {
            Response r = dispatch(*c, rq);
            if (!r.silent) { auto bytes = serialize(rq, r); if (!sendAll(c->sock, bytes.data(), bytes.size())) break; }
            if (r.closeAfter) break;
        }
        endSession(*c);
        raopClose(c->sock); c->sock = RAOP_INVALID;
        MLOG("connection from %s closed", c->ip.c_str());
        c->done = true;
    }

    void acceptLoop() {
        while (running) {
            if (!waitReadable(listenSock, 200)) { reap(); continue; }
            raop_sock_t s = accept(listenSock, nullptr, nullptr);
            if (s == RAOP_INVALID) continue;
            setNoDelay(s);
            auto c = std::make_shared<Conn>(); c->sock = s; c->ip = peerIp(s);
            { std::lock_guard<std::mutex> lk(connMu); conns.push_back(c); }
            c->th = std::thread([this, c] { serve(c); });
        }
    }
    void reap() {
        std::vector<std::shared_ptr<Conn>> dead;
        { std::lock_guard<std::mutex> lk(connMu);
          for (auto it = conns.begin(); it != conns.end();) { if ((*it)->done) { dead.push_back(*it); it = conns.erase(it); } else ++it; } }
        for (auto& d : dead) if (d->th.joinable()) d->th.join();
    }
};

// ================================================================================================ public API
AirPlayMirror::AirPlayMirror() : p_(new Impl) {}
AirPlayMirror::~AirPlayMirror() { stop(); }

bool AirPlayMirror::start(const Config& cfg, Events ev) {
    Impl& d = *p_;
    if (d.running) return true;
#ifdef _WIN32
    WSADATA wsa; WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
    d.cfg = cfg; d.ev = std::move(ev);
    std::string dir = cfg.dataDir;
#ifdef _WIN32
    if (dir.empty()) { char b[MAX_PATH]; DWORD n = GetEnvironmentVariableA("LOCALAPPDATA", b, MAX_PATH); if (n > 0 && n < MAX_PATH) dir = std::string(b) + "\\NotchOverlay"; }
#endif
    if (dir.empty()) dir = ".";
    std::error_code ec; std::filesystem::create_directories(dir, ec);
    g_log.open((std::filesystem::path(dir) / "mirror.log").string());
    MLOG("starting \"%s\"", cfg.name.c_str());
    d.loadIdentity(dir);

    uint16_t port = cfg.port;
    d.listenSock = bindSocket(SOCK_STREAM, port, true);
    if (d.listenSock == RAOP_INVALID && cfg.port != 0) { port = 0; d.listenSock = bindSocket(SOCK_STREAM, port, true); }
    if (d.listenSock == RAOP_INVALID || listen(d.listenSock, 8) != 0) { MLOG("could not listen on a TCP port"); if (d.listenSock != RAOP_INVALID) raopClose(d.listenSock); d.listenSock = RAOP_INVALID; return false; }
    d.port = port;
    d.running = true;
    d.acceptTh = std::thread([&d] { d.acceptLoop(); });
    if (cfg.advertise) d.startMdns();
    d.setStatus("waiting for a phone");
    return true;
}

void AirPlayMirror::stop() {
    Impl& d = *p_;
    if (!d.running.exchange(false)) return;
    d.mdnsAirplay.stop(); d.mdnsRaop.stop();                 // goodbye packets: the phone drops us from its list at once
    if (d.acceptTh.joinable()) d.acceptTh.join();
    std::vector<std::shared_ptr<Impl::Conn>> cs; { std::lock_guard<std::mutex> lk(d.connMu); cs.swap(d.conns); }
    for (auto& c : cs) { c->done = true; }
    for (auto& c : cs) if (c->th.joinable()) c->th.join();
    if (d.listenSock != RAOP_INVALID) { raopClose(d.listenSock); d.listenSock = RAOP_INVALID; }
    d.port = 0;
    g_log.print("stopped"); g_log.close();
}

bool AirPlayMirror::active() const { return p_->activeFlag; }
uint16_t AirPlayMirror::port() const { return p_->port; }
std::string AirPlayMirror::phoneName() const { std::lock_guard<std::mutex> lk(p_->nameMu); return p_->activeName; }
std::string AirPlayMirror::status() const { std::lock_guard<std::mutex> lk(p_->nameMu); return p_->statusLine; }
