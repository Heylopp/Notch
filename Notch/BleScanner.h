#pragma once
// BleScanner.h -- listens for Apple Continuity BLE advertisements (what an unlocked iPhone sends with no app running)
// through the Windows BluetoothLEAdvertisementWatcher and reports each one's RSSI. MSVC/WinRT build only; the mingw
// sanity build gets a stub that reports "unavailable".
#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

struct BleAdv { double t; int rssi; uint64_t addr; int appleType; };   // appleType: first TLV type byte (0x10 Nearby Info, 0x0C Handoff, ...) or -1

class BleScanner {
public:
    using Sink = std::function<void(const BleAdv&)>;
    ~BleScanner() { stop(); }
    bool start(Sink sink);                 // idempotent
    void stop();
    bool running() const { return running_; }
    std::string status() const;            // "scanning" or the exact reason it can't
    std::string report();                  // capabilities + last-10 s statistics; also written to %APPDATA%\Notch\ble_diag.txt
private:
    void threadMain();
    void onAdv(int rssi, uint64_t addr, bool apple, int type);
    void setProblem(const std::string& s) { std::lock_guard<std::mutex> g(mu_); problem_ = s; }

    Sink sink_; std::thread th_; std::atomic<bool> stop_{false}, running_{false}, started_{false};
    mutable std::mutex mu_;
    std::string problem_, caps_;
    std::deque<double> allT_;              // timestamps of every advertisement (any vendor), 10 s
    std::deque<BleAdv> apple_;             // Apple advertisements, 10 s
};
