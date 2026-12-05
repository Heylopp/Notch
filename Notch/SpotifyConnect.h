#pragma once
// Spotify handoff by driving Spotify Desktop's own "Connect to a device" picker (Windows UI Automation).
// No Web API, Premium developer app, or login needed. Runs on a worker; never blocks the notch UI thread.
// Implementation is in Handoff.cpp so the existing CMake source list needs no change.
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>

class SpotifyConnect {
public:
    enum class Result { None, HandoffOK, HandoffFailed, NothingToTransfer, ReturnOK, ReturnFailed, Authorized, AuthFailed };
    ~SpotifyConnect() { stop(); }
    void start();
    void stop();
    bool configureClient(const std::string&) { return false; } // legacy, unused
    bool setComputerName(const std::string& name);              // label of this PC in the picker (default "This computer")
    void setReturnOnRemoval(bool) {}                            // unsupported in click mode
    bool returnOnRemoval() const { return false; }
    bool available() const { return true; }
    bool hasClientId() const { return true; }
    bool requestAuthorization() { return false; }
    bool requestHandoff();
    bool requestReturn() { return false; }
    void disconnect() {}
    Result takeResult(std::string* detail = nullptr);
    std::string status() const;

private:
    void workerMain();
    Result handoff(std::string& detail);

    mutable std::mutex mu_;
    std::condition_variable cv_;
    std::thread worker_;
    std::atomic<bool> stop_{false};
    bool started_ = false, busy_ = false, pending_ = false;
    Result result_ = Result::None;
    std::string detail_ = "Ready: clicks Connect to a device > This computer in Spotify Desktop";
    std::wstring computerName_ = L"This computer";
};
