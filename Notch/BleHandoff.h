#pragma once
// BleHandoff.h -- pure logic (no Windows) for "iPhone touching the notch" detection from Bluetooth LE signal strength.
//
// Signal: every Apple Continuity advertisement (company 0x004C) the PC hears while the iPhone is unlocked / screen on.
// Addresses are rotating private addresses, so we never rely on an identity: each address is tracked on its own for
// the short window we care about, and the phone is simply "whichever Apple transmitter is strongest at the notch".
// Contact is only claimed if calibration proves the notch is clearly stronger than the desk (negative examples).
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <string>
#include <unordered_map>
#include <vector>

namespace ble {

struct Sample { double t, rssi; uint64_t addr; };

struct Band {
    bool valid = false;
    double enter = 0, leave = 0;     // dBm: arrive at >= enter, stay until below leave (hysteresis)
    double windowS = 1.5;            // consistency window
    double negHigh = 0, notchLow = 0;   // what calibration measured (95th pct of desk, 10th pct of contact)
};

inline double med(std::vector<double> v) {
    if (v.empty()) return 0; std::sort(v.begin(), v.end()); const size_t n = v.size();
    return n % 2 ? v[n / 2] : 0.5 * (v[n / 2 - 1] + v[n / 2]);
}
inline double pctl(std::vector<double> v, double p) {
    if (v.empty()) return 0; std::sort(v.begin(), v.end()); return v[(size_t)std::lround(p * (double)(v.size() - 1))];
}

class Detector {
public:
    void push(double t, double rssi, uint64_t addr) {
        rows_.push_back({t, rssi, addr});
        while (!rows_.empty() && t - rows_.front().t > 12.0) rows_.pop_front();
    }
    bool fresh(double now) const { return !rows_.empty() && now - rows_.back().t < 8.0; }
    void resetHold() { shown_ = false; }
    bool shown() const { return shown_; }
    std::vector<Sample> since(double t0, double t1) const {
        std::vector<Sample> v; for (const auto& r : rows_) if (r.t >= t0 && r.t <= t1) v.push_back(r); return v;
    }
    // Strongest per-address median over the last `win` seconds (diagnostics / live readout); -999 if none.
    double best(double now, double win = 1.0) const {
        std::unordered_map<uint64_t, std::vector<double>> g;
        for (const auto& r : rows_) if (r.t >= now - win && r.t <= now) g[r.addr].push_back(r.rssi);
        double b = -999; for (auto& kv : g) b = std::max(b, med(kv.second)); return b;
    }
    bool anyAbove(double thr, double now, double win) const {
        for (const auto& r : rows_) if (r.t >= now - win && r.t <= now && r.rssi >= thr) return true; return false;
    }
    // Arrive: one transmitter with >=3 advertisements spanning most of the window, >=75% of them at/above `enter`,
    //         median at/above `enter`, newest one fresh. A lone spike can never satisfy this.
    // Stay:   until that transmitter's last few advertisements (within 2 s) are mostly below `leave`.
    bool isNear(const Band& b, double now) {
        if (!b.valid) { shown_ = false; return false; }
        if (!shown_) {
            std::unordered_map<uint64_t, std::vector<const Sample*>> g;
            for (const auto& r : rows_) if (r.t >= now - b.windowS && r.t <= now) g[r.addr].push_back(&r);
            for (auto& kv : g) {
                const auto& v = kv.second;
                if (v.size() < 3) continue;
                // fast advertisers (window 1.5 s): samples must span 80% of it; slow ones (long window): 50%
                if (v.back()->t - v.front()->t < (b.windowS > 1.5 ? 0.5 : 0.8) * b.windowS || now - v.back()->t > 0.5 * b.windowS) continue;
                size_t hit = 0; std::vector<double> r;
                for (const Sample* s : v) { if (s->rssi >= b.enter) ++hit; r.push_back(s->rssi); }
                if ((double)hit / (double)v.size() >= 0.75 && med(r) >= b.enter) { shown_ = true; break; }
            }
        } else {
            std::unordered_map<uint64_t, std::vector<double>> g;
            const double look = std::max(2.0, b.windowS);   // slow advertisers: do not 'leave' just because one packet is late
            for (const auto& r : rows_) if (r.t >= now - look && r.t <= now) g[r.addr].push_back(r.rssi);
            bool keep = false;
            for (auto& kv : g) {
                const auto& v = kv.second; const size_t from = v.size() > 3 ? v.size() - 3 : 0;
                size_t cnt = 0, n = v.size() - from; for (size_t i = from; i < v.size(); ++i) if (v[i] >= b.leave) ++cnt;
                if (cnt * 2 > n) { keep = true; break; }
            }
            if (!keep) shown_ = false;
        }
        return shown_;
    }
private:
    std::deque<Sample> rows_;
    bool shown_ = false;
};

// What the setup card shows. phase / where use the same numbers as handoff::Phase / handoff::Where (Handoff.cpp asserts it).
struct View { int phase = 0, where = 0; std::string title, sub; float progress = -1; };

class Calibrator {
public:
    enum Phase { Off = 0, Intro = 1, Away = 2, Place = 3, Still = 4, Sweep = 5, Verify = 6, Done = 7, Failed = 8 };
    enum Where { None = 0, AwayW = 1, Spot = 2, SweepW = 3 };
    static constexpr double SETTLE = 2.5, WINDOW = 8.0, MIN_MARGIN_DB = 6.0;

    void start(double now) { ph_ = Intro; t0_ = now; neg_.clear(); band_ = Band{}; err_.clear(); away_ = false; }
    void cancel() { ph_ = Off; }
    int  phase() const { return ph_; }
    bool finished() const { return ph_ == Done; }
    const Band& band() const { return band_; }

    View update(Detector& det, double now, bool scanning, const std::string& problem) {
        View v; v.phase = ph_; v.progress = -1;
        if (ph_ == Off) return v;
        if (ph_ != Done && ph_ != Failed && !scanning) {
            t0_ = now; v.title = "Bluetooth isn't listening";
            v.sub = problem.empty() ? "Waiting for the Bluetooth radio." : problem; return v;
        }
        const double el = now - t0_;
        char live[48] = ""; { const double b = det.best(now, 1.0); if (b > -900) std::snprintf(live, sizeof live, "  [%.0f dBm]", b); }
        switch (ph_) {
        case Intro:
            v.title = "Set up Handoff"; v.sub = "Unlock your iPhone and keep its screen on during setup. About a minute.";
            if (el > 3.5) go(Away, now); break;
        case Away:
            v.where = AwayW; v.title = "Away from the screen";
            v.sub = std::string("Rest the unlocked iPhone on the desk, an arm's length from the monitor.") + live;
            if (el < SETTLE) v.progress = 0;
            else {
                v.progress = (float)((el - SETTLE) / WINDOW); v.title = "Reading... keep it still";
                if (el >= SETTLE + WINDOW) {
                    auto s = det.since(t0_ + SETTLE, now);
                    if (s.size() < 6) return fail(v, "No iPhone signal heard. Keep it unlocked with the screen on and Bluetooth on. If it persists this adapter may not support BLE (type: ble).");
                    addNeg(s); go(Place, now);
                }
            } break;
        case Place:
            v.where = AwayW; v.title = "Beside the monitor, not touching";
            v.sub = std::string("Lay the iPhone on the desk right next to the monitor, close but NOT touching it.") + live;
            if (el < SETTLE) v.progress = 0;
            else {
                v.progress = (float)((el - SETTLE) / WINDOW); v.title = "Reading... keep it still";
                if (el >= SETTLE + WINDOW) { addNeg(det.since(t0_ + SETTLE, now)); go(Still, now); }
            } break;
        case Still:
            v.where = Spot; v.title = "Touch it to the notch";
            v.sub = std::string("Press the unlocked iPhone flat against the top edge of the monitor, right under the camera.") + live;
            if (el < SETTLE) v.progress = 0;
            else {
                v.progress = (float)((el - SETTLE) / WINDOW); v.title = "Reading... hold it there";
                if (el >= SETTLE + WINDOW) { View f; if (!analyse(det, now, f)) return fail(v, err_.c_str()); go(Verify, now); }
            } break;
        case Verify:
            v.where = AwayW; v.title = "Try it"; v.sub = "Lift the iPhone away, then touch it to the notch again.";
            if (!away_) { if (el > 2.0 && !det.anyAbove(band_.leave, now, std::max(2.0, band_.windowS))) { away_ = true; det.resetHold(); } }
            else { v.where = Spot; if (det.isNear(band_, now)) go(Done, now); }
            if (el > 45.0) return fail(v, "Couldn't confirm the notch. Try again.");
            break;
        case Done: v.title = "Handoff is ready"; v.sub = "Play a song on your iPhone, unlock it and touch it to the notch."; v.progress = 1; break;
        case Failed: v.title = "Setup paused"; v.sub = err_; break;
        default: break;
        }
        v.phase = ph_; return v;
    }
private:
    void go(int p, double now) { ph_ = p; t0_ = now; away_ = false; }
    View fail(View v, const char* why) { err_ = why; ph_ = Failed; v.phase = ph_; v.title = "Setup paused"; v.sub = why; v.progress = -1; v.where = None; return v; }
    void addNeg(const std::vector<Sample>& s) { for (const auto& x : s) neg_.push_back(x.rssi); }
    bool analyse(Detector& det, double now, View&) {
        auto s = det.since(t0_ + SETTLE, now);
        std::unordered_map<uint64_t, std::vector<double>> g; for (const auto& x : s) g[x.addr].push_back(x.rssi);
        const std::vector<double>* phone = nullptr; double bestMed = -999;
        for (auto& kv : g) if (kv.second.size() >= 6 && med(kv.second) > bestMed) { bestMed = med(kv.second); phone = &kv.second; }
        char m[240];
        if (!phone) { std::snprintf(m, sizeof m, "Only %d iPhone signals heard at the notch in %.0f s. Keep the screen on and try again.", (int)s.size(), WINDOW); err_ = m; return false; }
        const double rate = (double)phone->size() / WINDOW;
        if (rate < 0.6) { std::snprintf(m, sizeof m, "The iPhone only sends %.1f signals/s, too sparse for a reliable detection.", rate); err_ = m; return false; }
        const double notchLow = pctl(*phone, 0.10), negHigh = neg_.empty() ? -100.0 : pctl(neg_, 0.95), margin = notchLow - negHigh;
        if (margin < MIN_MARGIN_DB) {
            std::snprintf(m, sizeof m, "Touching the notch (%.0f dBm) is not clearly stronger than the desk (up to %.0f dBm). Bluetooth can't tell them apart from where this PC's antenna is.", notchLow, negHigh);
            err_ = m; return false;
        }
        band_.valid = true; band_.enter = negHigh + 0.5 * margin; band_.leave = negHigh + 0.35 * margin;
        band_.windowS = std::clamp(std::max(1.5, 3.5 / rate), 1.5, 6.0);   // ~3.5 advertisements fit in the window (0.9/s -> 3.9 s) band_.negHigh = negHigh; band_.notchLow = notchLow;
        return true;
    }
    int ph_ = Off; double t0_ = 0; Band band_; std::string err_; bool away_ = false; std::vector<double> neg_;
};

}  // namespace ble
