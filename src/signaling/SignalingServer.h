#pragma once

#include "signaling/Protocol.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace remote::signaling {

struct SignalingServerOptions
{
    // 0 = auto-detect std::thread::hardware_concurrency() when running worker pool
    size_t workerThreads = 0;
    int maxPendingConnections = 4096;
    size_t maxActiveConnections = 100'000;
    int maxMessagesPerSecond = 400;
    size_t maxPendingWriteMessages = 512;
    size_t maxPendingWriteBytes = 2 * 1024 * 1024;
    int64_t inviteTimeoutMs = kInviteTimeoutMs;
    int64_t heartbeatTimeoutMs = kHeartbeatTimeoutMs;
    // Below this online count, small LAN/dev clusters auto-discover peers;
    // above this count, O(N^2) global broadcast disables automatically in favor
    // of O(W) targeted subscription (watchPeers / presence.subscribe).
    size_t autoBroadcastThreshold = 128;
    std::string secretKey;
    std::string stunUrl;
    std::string turnUrl;
    std::string turnUsername;
    std::string turnPassword;
};

// High-Concurrency Cross-Platform Signaling Server powered by Boost.Asio + Boost.Beast:
//  - Windows: Native I/O Completion Ports (IOCP) multi-threaded worker pool
//  - Linux  : Native epoll multi-threaded worker pool
//  - Transport: RFC 6455 WebSocket (ws://) + HTTP /health probe + raw TCP NDJSON auto-detect
//  - Concurrency: 64-way cache-line-padded sharded registry (shared_mutex) + per-connection strand
class SignalingServer final
{
public:
    explicit SignalingServer(SignalingServerOptions options = {});
    ~SignalingServer();

    SignalingServer(const SignalingServer &) = delete;
    SignalingServer &operator=(const SignalingServer &) = delete;

    bool listen(const std::string &bindAddress, uint16_t port);
    void startWorkers(size_t threadCount = 0);
    void pollOnce(int timeoutMs = 20);
    void runForever(const std::atomic_bool &stopFlag);
    void close();

    uint16_t boundPort() const noexcept;
    std::string errorString() const;
    size_t connectionCount() const noexcept;
    size_t registeredUserCount() const noexcept;
    size_t workerThreadCount() const noexcept;
    static const char *ioBackendName() noexcept;

    void setSecretKey(const std::string &secretKey);

private:
    class Impl;
    std::shared_ptr<Impl> impl_;
};

} // namespace remote::signaling
