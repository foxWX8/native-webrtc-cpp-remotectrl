#include "PresenceService.h"

#include <algorithm>
#include <stdexcept>

namespace remote::services {

PresenceService::PresenceService(
    remote::core::EventLoop &loop,
    remote::core::Logger &logger,
    SettingsService &settings)
    : loop_(loop), logger_(logger), settings_(settings)
{
    const auto alive = alive_;
    client_.setCallbacks(
        [this, alive](bool connected, std::string state, std::string detail) {
            loop_.post([this, alive, connected, state = std::move(state), detail = std::move(detail)]() {
                if (!alive->load()) return;
                if (!connected) finishRefresh("连接已断开，联系人缓存已保留");
                logger_.log(
                    connected ? "success" : (state == "failed" ? "error" : "info"),
                    "signaling",
                    connected ? "信令服务在线" : "信令状态变更",
                    detail);
                if (onEvent_) {
                    onEvent_("signaling.stateChanged", snapshotJson());
                }
            });
        },
        [this, alive](std::vector<remote::signaling::PeerPresence> peers) {
            loop_.post([this, alive, peers = std::move(peers)]() {
                if (!alive->load()) return;
                for (const auto &p : peers) {
                    if (!p.deviceName.empty()) {
                        settings_.learnPeerDeviceName(p.userId, p.deviceName);
                    }
                }
                if (onEvent_) {
                    onEvent_("presence.updated", snapshotJson());
                }
            });
        },
        [this, alive](nlohmann::json msg) {
            loop_.post([this, alive, msg = std::move(msg)]() {
                if (!alive->load()) return;
                if (onSignalingMessage_) {
                    onSignalingMessage_(msg);
                }
            });
        });
}

PresenceService::~PresenceService()
{
    alive_->store(false);
    client_.disconnectFromServer();
}

void PresenceService::setCallbacks(
    PresenceEventCallback onEvent,
    SignalingMessageHandler onSignalingMessage)
{
    onEvent_ = std::move(onEvent);
    onSignalingMessage_ = std::move(onSignalingMessage);
}

void PresenceService::connectSignaling(const std::string &host, int port)
{
    if (!host.empty() && port > 0) {
        settings_.setSignalingEndpoint(host, port);
    }
    std::vector<std::string> watchList = settings_.trustedDevices();
    for (const auto &r : settings_.recentPeers()) {
        if (std::find(watchList.begin(), watchList.end(), r.peerId) == watchList.end()) {
            watchList.push_back(r.peerId);
        }
    }
    client_.setWatchPeers(std::move(watchList));
    client_.connectToServer(
        settings_.signalingHost(),
        static_cast<uint16_t>(settings_.signalingPort()),
        settings_.localDeviceId(),
        settings_.signalingSecret(),
        true,
        settings_.localDeviceName());
}

void PresenceService::disconnectSignaling()
{
    finishRefresh("连接已断开，联系人缓存已保留");
    client_.disconnectFromServer();
}

void PresenceService::reconnectWithNewIdentity()
{
    const bool wasActive =
        client_.connected() || client_.state() == "reconnecting";
    client_.disconnectFromServer();
    if (wasActive) {
        connectSignaling();
    }
}

void PresenceService::refreshAndCleanOfflinePeers()
{
    if (refreshTimer_) return;
    if (!client_.connected()) throw std::runtime_error("请先连接信令服务器");
    if (client_.negotiatedProtocolVersion() < 2)
        throw std::runtime_error("当前信令服务器不支持查询在线联系人");

    const auto recent = settings_.recentPeers();
    auto targets = settings_.trustedDevices();
    for (const auto &r : recent) targets.push_back(r.peerId);
    for (const auto &p : client_.onlinePeers()) targets.push_back(p.userId);
    std::sort(targets.begin(), targets.end());
    targets.erase(std::unique(targets.begin(), targets.end()), targets.end());

    const auto generation = ++refreshGeneration_;
    const auto alive = alive_;
    const bool sent = client_.refreshPresence(targets, [this, alive, generation, recent](auto peers) {
        loop_.post([this, alive, generation, recent, peers = std::move(peers)] {
            if (!alive->load() || !refreshTimer_ || generation != refreshGeneration_) return;
            if (!client_.connected()) {
                finishRefresh("连接已断开，联系人缓存已保留");
                return;
            }
            std::vector<std::string> onlineIds;
            for (const auto &p : peers) {
                if (!p.userId.starts_with("web-")) onlineIds.push_back(p.userId);
            }
            finishRefresh({}, settings_.purgeOfflineRecentPeers(recent, onlineIds));
        });
    });
    if (!sent) throw std::runtime_error("在线联系人查询发送失败");
    refreshTimer_ = loop_.postDelayed(8000, [this, alive, generation] {
        if (alive->load() && generation == refreshGeneration_)
            finishRefresh("刷新超时，联系人缓存已保留");
    });
}

void PresenceService::finishRefresh(const std::string &error, size_t purged)
{
    if (!refreshTimer_) return;
    loop_.cancelTimer(refreshTimer_);
    refreshTimer_ = 0;
    if (onEvent_) {
        if (purged) onEvent_("settings.updated", settings_.toJson());
        onEvent_("presence.refreshFinished", {{"error", error}, {"purgedCount", purged}});
    }
}

nlohmann::json PresenceService::snapshotJson() const
{
    nlohmann::json peersArr = nlohmann::json::array();
    for (const auto &p : client_.onlinePeers()) {
        peersArr.push_back({
            {"userId", p.userId},
            {"deviceName", p.deviceName},
            {"displayName", settings_.resolvePeerName(p.userId, p.deviceName)},
            {"state", p.state},
            {"trusted", settings_.isTrustedDevice(p.userId)}
        });
    }
    return {
        {"connected", client_.connected()},
        {"refreshing", refreshTimer_ != 0},
        {"state", client_.state()},
        {"detail", client_.detail()},
        {"host", settings_.signalingHost()},
        {"port", settings_.signalingPort()},
        {"proto", client_.negotiatedProtocolVersion()},
        {"onlinePeers", std::move(peersArr)}
    };
}

} // namespace remote::services
