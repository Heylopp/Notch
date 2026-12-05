#include "BleScanner.h"
#include <windows.h>
#include <shlobj.h>
#include <algorithm>
#include <cstdio>
#include <map>
#include <vector>
#include <unordered_map>

#if defined(_MSC_VER)
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Devices.Bluetooth.h>
#include <winrt/Windows.Devices.Bluetooth.Advertisement.h>
#include <winrt/Windows.Devices.Radios.h>
#include <winrt/Windows.Storage.Streams.h>
using namespace winrt;
using namespace winrt::Windows::Devices::Bluetooth;
using namespace winrt::Windows::Devices::Bluetooth::Advertisement;
#endif

namespace {
double qpcNow() { LARGE_INTEGER f, c; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&c); return (double)c.QuadPart / (double)f.QuadPart; }   // same clock as Handoff.cpp
std::wstring diagPath() {
    wchar_t p[MAX_PATH]; if (FAILED(SHGetFolderPathW(nullptr, CSIDL_APPDATA, nullptr, 0, p))) return L"ble_diag.txt";
    std::wstring d = std::wstring(p) + L"\\Notch"; CreateDirectoryW(d.c_str(), nullptr); return d + L"\\ble_diag.txt";
}
double medianOf(std::vector<double> v) { if (v.empty()) return 0; std::sort(v.begin(), v.end()); return v[v.size() / 2]; }
}

bool BleScanner::start(Sink sink) {
    if (started_.exchange(true)) return true;
    sink_ = std::move(sink); stop_ = false;
    th_ = std::thread([this] { threadMain(); });
    return true;
}
void BleScanner::stop() {
    stop_ = true; if (th_.joinable()) th_.join(); running_ = false; started_ = false;
}
std::string BleScanner::status() const {
    std::lock_guard<std::mutex> g(mu_);
    if (running_) return "scanning";
    return problem_.empty() ? "starting" : problem_;
}
void BleScanner::onAdv(int rssi, uint64_t addr, bool apple, int type) {
    const double t = qpcNow(); BleAdv a{t, rssi, addr, type};
    { std::lock_guard<std::mutex> g(mu_);
      allT_.push_back(t); while (!allT_.empty() && t - allT_.front() > 10.0) allT_.pop_front();
      if (apple) { apple_.push_back(a); while (!apple_.empty() && t - apple_.front().t > 10.0) apple_.pop_front(); } }
    if (apple && sink_) sink_(a);
}

std::string BleScanner::report() {
    std::string out; const double now = qpcNow();
    { std::lock_guard<std::mutex> g(mu_);
      out += caps_.empty() ? "Adapter: (not probed yet)\n" : caps_;
      out += "Scanner: " + (running_ ? std::string("scanning") : (problem_.empty() ? std::string("starting") : problem_)) + "\n";
      size_t nAll = 0; for (double t : allT_) if (now - t <= 10.0) ++nAll;
      std::map<int, int> types; std::unordered_map<uint64_t, std::vector<double>> per; int nApple = 0;
      for (const auto& a : apple_) if (now - a.t <= 10.0) { ++nApple; ++types[a.appleType]; per[a.addr].push_back(a.rssi); }
      char b[200]; std::snprintf(b, sizeof b, "Last 10 s: %zu advertisements (any vendor), %d from Apple\n", nAll, nApple); out += b;
      for (auto& kv : types) { std::snprintf(b, sizeof b, "  Apple type 0x%02X: %d\n", kv.first < 0 ? 0 : kv.first, kv.second); out += b; }
      for (auto& kv : per) {
          const auto& v = kv.second; const double mx = *std::max_element(v.begin(), v.end());
          std::snprintf(b, sizeof b, "  addr %012llX: %zu adv (%.1f/s)  RSSI median %.0f  max %.0f dBm\n", (unsigned long long)kv.first, v.size(), (double)v.size() / 10.0, medianOf(v), mx); out += b;
      } }
    FILE* f = nullptr; _wfopen_s(&f, diagPath().c_str(), L"w"); if (f) { fputs(out.c_str(), f); fclose(f); }
    return out;
}

#if defined(_MSC_VER)
void BleScanner::threadMain() {
    try {
        init_apartment(apartment_type::multi_threaded);
        auto adapter = BluetoothAdapter::GetDefaultAsync().get();
        if (!adapter) { setProblem("Windows exposes no Bluetooth adapter."); return; }
        char c[400];
        std::snprintf(c, sizeof c, "Adapter: %s\n  LowEnergy=%d  CentralRole=%d  Classic=%d  AdvertisementOffload=%d\n",
                      winrt::to_string(adapter.DeviceId()).c_str(), (int)adapter.IsLowEnergySupported(), (int)adapter.IsCentralRoleSupported(),
                      (int)adapter.IsClassicSupported(), (int)adapter.IsAdvertisementOffloadSupported());
        { std::lock_guard<std::mutex> g(mu_); caps_ = c; }
        if (!adapter.IsLowEnergySupported()) { setProblem("Windows says this Bluetooth adapter has NO Low Energy support (Classic only): it cannot hear an iPhone's BLE signals."); return; }
        if (!adapter.IsCentralRoleSupported()) { setProblem("This adapter can't act as a BLE central, so it can't scan."); return; }
        try { auto radio = adapter.GetRadioAsync().get(); if (radio && radio.State() != Windows::Devices::Radios::RadioState::On) { setProblem("The Bluetooth radio is switched off in Windows."); return; } } catch (...) {}

        BluetoothLEAdvertisementWatcher w;
        w.ScanningMode(BluetoothLEScanningMode::Passive);
        auto tokR = w.Received([this](BluetoothLEAdvertisementWatcher const&, BluetoothLEAdvertisementReceivedEventArgs const& a) {
            try {
                bool apple = false; int type = -1;
                for (auto const& m : a.Advertisement().ManufacturerData()) {
                    if (m.CompanyId() != 0x004C) continue;
                    apple = true;
                    auto r = Windows::Storage::Streams::DataReader::FromBuffer(m.Data()); const uint32_t n = r.UnconsumedBufferLength();
                    if (n) { std::vector<uint8_t> v(n); r.ReadBytes(v); type = v[0]; }
                    break;
                }
                onAdv((int)a.RawSignalStrengthInDBm(), a.BluetoothAddress(), apple, type);
            } catch (...) {}
        });
        auto tokS = w.Stopped([this](BluetoothLEAdvertisementWatcher const&, BluetoothLEAdvertisementWatcherStoppedEventArgs const& e) {
            if (!stop_) { running_ = false; setProblem("Windows stopped the BLE scan (error " + std::to_string((int)e.Error()) + ")."); }
        });
        w.Start(); running_ = true; setProblem("");
        while (!stop_) Sleep(200);
        w.Stop(); w.Received(tokR); w.Stopped(tokS);
    } catch (winrt::hresult_error const& e) {
        running_ = false; setProblem("BLE scan failed: " + winrt::to_string(e.message()));
    } catch (...) { running_ = false; setProblem("BLE scan failed."); }
    running_ = false;
}
#else
void BleScanner::threadMain() { setProblem("BLE scanning needs the MSVC (WinRT) build."); }
#endif
