// Test harness: runs AirPlayMirror without mDNS and prints what the receiver reports.
#include "AirPlayMirror.h"
#include <cstdio>
#include <thread>
#include <chrono>
#include <cstdlib>
int main(int argc, char** argv) {
    AirPlayMirror m; AirPlayMirror::Config c; c.advertise = false; c.port = (uint16_t)(argc > 1 ? atoi(argv[1]) : 17000); c.dataDir = argc > 2 ? argv[2] : "/tmp/mirrortest";
    AirPlayMirror::Events ev;
    ev.onConnected = [](const std::string& n) { printf("EVENT connected %s\n", n.c_str()); fflush(stdout); };
    ev.onDisconnected = [] { printf("EVENT disconnected\n"); fflush(stdout); };
    ev.onConfig = [](const uint8_t* p, size_t n) { printf("EVENT config %zu first=%02x\n", n, p[0]); fflush(stdout); };
    ev.onFrame = [](const uint8_t* p, size_t n, bool idr, uint64_t ts) { printf("EVENT frame %zu idr=%d ts=%llu start=%02x%02x%02x%02x nal=%02x\n", n, idr, (unsigned long long)ts, p[0], p[1], p[2], p[3], p[4]); fflush(stdout); };
    ev.onModel = [](const std::string& s) { printf("EVENT model %s\n", s.c_str()); fflush(stdout); };
    ev.onAudio = [](const int16_t* p, int n, int rate) { long sum = 0; for (int i = 0; i < n * 2; ++i) sum += p[i]; printf("EVENT audio frames=%d rate=%d first=%d,%d sum=%ld\n", n, rate, p[0], p[1], sum); fflush(stdout); };
    ev.onAudioFlush = [] { printf("EVENT audio-flush\n"); fflush(stdout); };
    ev.onVolume = [](double db) { printf("EVENT volume %.2f\n", db); fflush(stdout); };
    if (!m.start(c, ev)) { printf("START FAILED\n"); return 1; }
    printf("READY %u\n", (unsigned)m.port()); fflush(stdout);
    std::this_thread::sleep_for(std::chrono::seconds(argc > 3 ? atoi(argv[3]) : 20));
    m.stop(); printf("STOPPED\n");
}
