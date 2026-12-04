#pragma once

#include "core/EventLoop.h"
#include "core/Logger.h"
#include "services/SettingsService.h"
#include "signaling/SignalingClient.h"

#include <nlohmann/json.hpp>

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace remote::services {

class PresenceService final
{
public:
    using PresenceEventCallback =
        std::function<void(const std::string &eventName, const nlohmann::json &data)>;
    using SignalingMessageHandler =
        std::function<void(const nlohmann::json &message)>;

    PresenceService(
        remote::core::EventLoop &loop,
        remote::core::Logger &logger,
        SettingsService &settings);
    ~PresenceService();

    void setCallbacks(
        PresenceEventCallback onEvent,
        SignalingMessageHandler onSignalingMessage);

    void connectSignaling(const std::string &host = {}, int port = 0);
    void disconnectSignaling();
    void reconnectWithNewIdentity();
    void refreshAndCleanOfflinePeers();

    remote::signaling::SignalingClient &client() noexcept { return client_; }
    const remote::signaling::SignalingClient &client() const noexcept { return client_; }

    nlohmann::json snapshotJson() const;

private:
    void finishRefresh(const std::string &error, size_t purged = 0);
    remote::core::EventLoop::TaskId refreshTimer_ = 0;
    uint64_t refreshGeneration_ = 0;
    remote::core::EventLoop &loop_;
    remote::core::Logger &logger_;
    SettingsService &settings_;
    remote::signaling::SignalingClient client_;
    PresenceEventCallback onEvent_;
    SignalingMessageHandler onSignalingMessage_;
    std::shared_ptr<std::atomic_bool> alive_ =
        std::make_shared<std::atomic_bool>(true);
};

} // namespace remote::services
