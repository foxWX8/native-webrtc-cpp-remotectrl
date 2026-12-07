#pragma once

#include "core/EventLoop.h"
#include "core/Logger.h"
#include "media/AudioPipeline.h"
#include "media/CapturePipeline.h"
#include "media/D3D11VideoSink.h"
#include "services/ConsentService.h"
#include "services/PresenceService.h"
#include "services/SettingsService.h"
#include "session/ControllerSession.h"
#include "session/HostSession.h"
#include "session/SessionStateMachine.h"

#include <nlohmann/json.hpp>

#include <deque>
#include <functional>
#include <memory>
#include <string>

namespace remote::session {

class SessionManager final
{
public:
    using EventPushCallback =
        std::function<void(const std::string &eventName, const nlohmann::json &params)>;

    SessionManager(
        remote::core::EventLoop &loop,
        remote::core::Logger &logger,
        remote::services::SettingsService &settings,
        remote::services::ConsentService &consent,
        remote::services::PresenceService &presence,
        remote::media::D3D11VideoSink &videoSink);
    ~SessionManager();

    SessionManager(const SessionManager &) = delete;
    SessionManager &operator=(const SessionManager &) = delete;

    void setEventPushCallback(EventPushCallback cb) { onEventPush_ = std::move(cb); }

    bool initializeRuntime();
    void shutdown();
    void tick();

    // User / RPC Commands
    bool connectToPeer(const std::string &peerId, std::string &errorOut);
    void disconnectSession(const std::string &reason = "用户主动断开", bool notifyPeer = true);
    bool respondConsent(const std::string &inviteId, bool approved, bool rememberTrusted);

    bool refreshDisplays();
    bool selectDisplay(int displayIndex, std::string &errorOut);
    bool setQualityPreset(const std::string &preset);
    bool setAudioMode(const std::string &mode);
    void setRemoteAudioMuted(bool muted);
    void setHostPermissions(const remote::signaling::SessionPermissions &permissions);
    void emergencyReleaseInputs();

    // Fast-path input from AppShell when controller session is active
    bool isControllingRemote() const noexcept
    {
        return role_ == SessionRole::Controller && controller_ != nullptr
            && (stateMachine_.state() == SessionState::Connected
                || stateMachine_.state() == SessionState::Reconnecting);
    }
    ControllerSession *controller() noexcept { return controller_.get(); }
    const ControllerSession *controller() const noexcept { return controller_.get(); }
    HostSession *host() noexcept { return host_.get(); }

    bool sendChat(const std::string &text);
    bool sendFile(const std::string &localPathUtf8, std::string &errorOut);

    SessionState state() const noexcept { return stateMachine_.state(); }
    SessionRole role() const noexcept { return role_; }
    nlohmann::json snapshotJson() const;
    nlohmann::json statsSnapshotJson() const;

private:
    void onSignalingMessage(const nlohmann::json &message);
    void onConsentDecision(
        bool approved,
        const std::string &inviteId,
        const std::string &callerId,
        const remote::signaling::SessionPermissions &granted,
        const std::string &rejectReason);

    bool startControllerSession(
        const std::string &sessionId, const std::string &peerId,
        const remote::signaling::SessionPermissions &permissions,
        const remote::rtc::IceServerConfig &iceConfig);
    bool startHostSession(
        const std::string &sessionId, const std::string &peerId,
        const remote::signaling::SessionPermissions &permissions,
        const remote::rtc::IceServerConfig &iceConfig);
    remote::rtc::IceServerConfig resolveEffectiveIceConfig(
        const nlohmann::json &acceptedMessage) const;
    SessionCallbacks makeChildCallbacks();

    void handleIceState(libwebrtc::RTCIceConnectionState state);
    void handlePeerConnectionState(libwebrtc::RTCPeerConnectionState state);
    void sendSignalingSdp(const std::string &kind, const std::string &sdp);
    void sendSignalingIce(const std::string &mid, int mlineIndex, const std::string &candidate);
    void flushEarlySignaling(const std::string &sessionId);
    void armNegotiateTimeout();
    void teardownActivePeer();
    void pushSessionState();
    void appendChatEntry(const nlohmann::json &entry);

    struct EarlySdp
    {
        std::string sessionId;
        std::string kind;
        std::string sdp;
    };
    struct EarlyIce
    {
        std::string sessionId;
        std::string mid;
        int mlineIndex = 0;
        std::string candidate;
    };

    remote::core::EventLoop &loop_;
    remote::core::Logger &logger_;
    remote::services::SettingsService &settings_;
    remote::services::ConsentService &consent_;
    remote::services::PresenceService &presence_;
    remote::media::D3D11VideoSink &videoSink_;

    bool runtimeReady_ = false;
    libwebrtc::scoped_refptr<libwebrtc::RTCPeerConnectionFactory> factory_;
    remote::media::CapturePipeline capturePipeline_;
    remote::media::AudioPipeline audioPipeline_;

    SessionStateMachine stateMachine_;
    SessionRole role_ = SessionRole::None;
    std::string activeSessionId_;
    std::string activeInviteId_;
    std::string remotePeerId_;
    std::string pendingLegacyOfferSdp_;
    bool legacyV1Mode_ = false;
    remote::signaling::SessionPermissions hostGrantedPermissions_;

    std::unique_ptr<ControllerSession> controller_;
    std::unique_ptr<HostSession> host_;

    remote::core::EventLoop::TaskId inviteTimer_ = 0;
    remote::core::EventLoop::TaskId negotiateTimer_ = 0;
    remote::core::EventLoop::TaskId reconnectTimer_ = 0;
    remote::core::EventLoop::TaskId peerDropCheckTimer_ = 0;
    std::vector<EarlySdp> earlySdps_;
    std::vector<EarlyIce> earlyIces_;
    nlohmann::json lastStats_ = nlohmann::json::object();
    std::deque<nlohmann::json> chatHistory_;
    EventPushCallback onEventPush_;
};

} // namespace remote::session
