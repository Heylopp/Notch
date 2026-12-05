#pragma once
// Bridge.h -- TCP client to the companion "Computer" process
// (notch_bridge.py), mirroring the Python build's socket usage: connect to
// 127.0.0.1:51224, send one newline-terminated JSON object per typed
// prompt, and receive newline-terminated JSON replies asynchronously.
// Runs its own thread; the main loop drains IncomingReplies() once a frame.

#include <winsock2.h>
#include <ws2tcpip.h>
#include <string>
#include <queue>
#include <mutex>
#include <thread>
#include <atomic>

class BridgeClient {
public:
    bool start();               // spawns the background connect/reader thread
    void stop();
    bool send(const std::wstring& text); // returns false if not currently connected
    bool popReply(std::wstring& outText); // non-blocking; true if a reply was dequeued
    bool connected() const { return connected_; }

private:
    void threadMain();
    bool tryConnect();
    void readLoop();

    std::thread thread_;
    std::atomic<bool> running_{false};
    std::atomic<bool> connected_{false};
    SOCKET sock_ = INVALID_SOCKET;
    std::mutex sockMutex_;

    std::mutex queueMutex_;
    std::queue<std::wstring> incoming_;
};
