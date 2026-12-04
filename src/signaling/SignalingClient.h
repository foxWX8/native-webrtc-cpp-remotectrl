#pragma once

#include "signaling/Protocol.h"

#include <nlohmann/json.hpp>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace remote::signaling {

struct PeerPresence
{
    std::string userId;
    std::string state; // "idle", "connecting", "busy"
    std::string deviceName;
};

// Cross-platform Boost.Asio + Boost.Beast WebSocket Signaling Client
// Connects via RFC 6455 WebSocket (ws://host:port/ws) and seamlessly falls back
// to raw TCP NDJSON if the remote server is an un-upgraded legacy v1 TCP node.
class SignalingClient final
{
public:
    using StateCallback = std::function<void(bool connected, std::string state, std::string detail)>;
    using PeersCallback = std::function<void(std::vector<PeerPresence> peers)>;
    using MessageCallback = std::function<void(nlohmann::json message)>;

    SignalingClient();
    ~SignalingClient();

    SignalingClient(const SignalingClient &) = delete;
    SignalingClient &operator=(const SignalingClient &) = delete;

    void setCallbacks(
        StateCallback onStateChanged,
        PeersCallback onPeersChanged,
        MessageCallback onMessageReceived);

    void setWatchPeers(std::vector<std::string> peerIds);

    void connectToServer(
        const std::string &host,
        uint16_t port,
        const std::string &localUserId,
        const std::string &secretKey = {},
        bool autoReconnect = true,
        const std::string &localDeviceName = {});

    void disconnectFromServer();
    bool sendMessage(const nlohmann::json &message);
    bool refreshPresence(const std::vector<std::string> &peerIds, PeersCallback onSnapshot);

    bool connected() const;
    int negotiatedProtocolVersion() const noexcept;
    std::string transportMode() const;
    std::string state() const;
    std::string detail() const;
    std::vector<PeerPresence> onlinePeers() const;

private:
    class Impl;
    std::shared_ptr<Impl> impl_;
};

} // namespace remote::signaling
