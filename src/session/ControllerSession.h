#pragma once

#include "core/EventLoop.h"
#include "core/Logger.h"
#include "media/AudioPipeline.h"
#include "media/D3D11VideoSink.h"
#include "rtc/ChannelRouter.h"
#include "rtc/ConnectionStatsCollector.h"
#include "rtc/FileChannel.h"
#include "rtc/PeerSession.h"
#include "signaling/Protocol.h"

#include <nlohmann/json.hpp>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace remote::session {

struct SessionCallbacks
{
    std::function<void(const std::string &type, const std::string &sdp)> onLocalSdp;
    std::function<void(const std::string &mid, int mlineIndex, const std::string &candidate)> onLocalIce;
    std::function<void(libwebrtc::RTCPeerConnectionState state)> onConnectionState;
    std::function<void(libwebrtc::RTCIceConnectionState state)> onIceState;
    std::function<void(const std::string &error)> onError;
    std::function<void()> onStateUpdated;
    std::function<void(const nlohmann::json &stats)> onStatsUpdated;
    std::function<void(const nlohmann::json &transferEvent)> onFileProgress;
    std::function<void(const nlohmann::json &chatEntry)> onChatMessage;
    std::function<void(const std::string &reason)> onRemoteBye;
};

class ControllerSession final
{
public:
    ControllerSession(
        remote::core::EventLoop &loop,
        remote::core::Logger &logger,
        libwebrtc::scoped_refptr<libwebrtc::RTCPeerConnectionFactory> factory,
        remote::media::D3D11VideoSink &videoSink,
        remote::media::AudioPipeline &audioPipeline,
        std::string sessionId,
        std::string remotePeerId,
        const remote::rtc::IceServerConfig &iceConfig,
        SessionCallbacks callbacks);
    ~ControllerSession();

    ControllerSession(const ControllerSession &) = delete;
    ControllerSession &operator=(const ControllerSession &) = delete;

    bool start();
    void stop();
    void tick();

    void handleRemoteSdp(const std::string &type, const std::string &sdp);
    void handleRemoteIce(const std::string &mid, int mlineIndex, const std::string &candidate);
    void triggerIceRestart();

    bool sendPointerMove(double nx, double ny);
    bool sendPointerButton(const std::string &button, bool down, double nx, double ny);
    bool sendWheel(int dx, int dy);
    bool sendKey(uint32_t scanCode, uint32_t virtualKey, bool extended, bool down);
    bool sendReleaseAllInputs();
    bool requestQuality(const std::string &preset);
    bool sendChat(const std::string &text);
    bool sendFile(const std::string &localPathUtf8, std::string &errorOut);
    bool sendBye(const std::string &reason);

    const std::string &sessionId() const noexcept { return sessionId_; }
    const std::string &remotePeerId() const noexcept { return remotePeerId_; }
    bool controlReady() const noexcept { return router_.controlReady(); }
    libwebrtc::scoped_refptr<libwebrtc::RTCPeerConnection> peerConnection() const noexcept
    {
        return peer_ ? peer_->pc() : nullptr;
    }
    bool remoteVideoAvailable() const noexcept { return remoteVideoTrack_ != nullptr; }
    const remote::signaling::SessionPermissions &remotePermissions() const noexcept
    {
        return remotePermissions_;
    }
    const std::string &remoteQualityPreset() const noexcept { return remoteQualityPreset_; }
    int remoteDisplayCount() const noexcept { return remoteDisplayCount_; }
    int remoteSelectedDisplay() const noexcept { return remoteSelectedDisplay_; }
    uint8_t remoteCursorShape() const noexcept { return remoteCursorShape_; }
    bool requestRemoteDisplay(int displayIndex);

    nlohmann::json statsJson() const;

private:
    void onJsonMessage(const std::string &type, const nlohmann::json &payload);
    void onRemoteTrack(libwebrtc::scoped_refptr<libwebrtc::RTCMediaTrack> track);
    void onRemoteTrackRemoved(libwebrtc::scoped_refptr<libwebrtc::RTCMediaTrack> track);
    void pollClipboard();
    void pollStats();

    remote::core::EventLoop &loop_;
    remote::core::Logger &logger_;
    libwebrtc::scoped_refptr<libwebrtc::RTCPeerConnectionFactory> factory_;
    remote::media::D3D11VideoSink &videoSink_;
    remote::media::AudioPipeline &audioPipeline_;
    std::string sessionId_;
    std::string remotePeerId_;
    remote::rtc::IceServerConfig iceConfig_;
    SessionCallbacks callbacks_;

    std::shared_ptr<std::atomic_bool> alive_ =
        std::make_shared<std::atomic_bool>(true);

    remote::rtc::ChannelRouter router_;
    remote::rtc::FileChannel fileChannel_;
    std::unique_ptr<remote::rtc::PeerSession> peer_;
    remote::rtc::ConnectionStatsCollector statsCollector_;

    libwebrtc::scoped_refptr<libwebrtc::RTCVideoTrack> remoteVideoTrack_;
    remote::signaling::SessionPermissions remotePermissions_;
    uint32_t remoteDisplayRevision_ = 0;
    std::string remoteQualityPreset_ = "2k30";
    int remoteDisplayCount_ = 1;
    int remoteSelectedDisplay_ = 0;

    std::string lastSentClipboard_;
    std::string lastInjectedClipboard_;
    int64_t lastClipboardCheckMs_ = 0;
    int64_t lastStatsCheckMs_ = 0;
    bool autoMutedForLoopback_ = false;
    uint8_t remoteCursorShape_ = 0;
};

} // namespace remote::session
