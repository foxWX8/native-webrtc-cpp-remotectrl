#pragma once

#include "core/EventLoop.h"
#include "core/Logger.h"
#include "media/AudioPipeline.h"
#include "media/CapturePipeline.h"
#include "platform/InputInjector.h"
#include "rtc/ChannelRouter.h"
#include "rtc/ConnectionStatsCollector.h"
#include "rtc/FileChannel.h"
#include "rtc/PeerSession.h"
#include "session/ControllerSession.h"
#include "signaling/Protocol.h"

#include <nlohmann/json.hpp>

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>

namespace remote::session {

class HostSession final
{
public:
    HostSession(
        remote::core::EventLoop &loop,
        remote::core::Logger &logger,
        libwebrtc::scoped_refptr<libwebrtc::RTCPeerConnectionFactory> factory,
        remote::media::CapturePipeline &capturePipeline,
        remote::media::AudioPipeline &audioPipeline,
        std::string sessionId,
        std::string remotePeerId,
        remote::signaling::SessionPermissions permissions,
        const remote::rtc::IceServerConfig &iceConfig,
        SessionCallbacks callbacks);
    ~HostSession();

    HostSession(const HostSession &) = delete;
    HostSession &operator=(const HostSession &) = delete;

    bool start();
    void stop();
    void tick();

    void handleRemoteSdp(const std::string &type, const std::string &sdp);
    void handleRemoteIce(const std::string &mid, int mlineIndex, const std::string &candidate);
    void triggerIceRestart();

    void updatePermissions(const remote::signaling::SessionPermissions &permissions);
    bool switchDisplay(int displayIndex, std::string &errorOut);
    bool applyQualityPreset(const std::string &preset);
    void releaseInjectedInputs();

    bool sendChat(const std::string &text);
    bool sendFile(const std::string &localPathUtf8, std::string &errorOut);
    bool sendBye(const std::string &reason);

    const std::string &sessionId() const noexcept { return sessionId_; }
    const std::string &remotePeerId() const noexcept { return remotePeerId_; }
    const remote::signaling::SessionPermissions &permissions() const noexcept
    {
        return permissions_;
    }
    bool controlReady() const noexcept { return router_.controlReady(); }
    libwebrtc::scoped_refptr<libwebrtc::RTCPeerConnection> peerConnection() const noexcept
    {
        return peer_ ? peer_->pc() : nullptr;
    }

    nlohmann::json statsJson() const;

private:
    void sendControlReady();
    void onJsonMessage(const std::string &type, const nlohmann::json &payload);
    void onRealtimeBinary(const uint8_t *data, size_t size);
    void pollCursorShape();
    void pollClipboard();
    void pollStats();

    remote::core::EventLoop &loop_;
    remote::core::Logger &logger_;
    libwebrtc::scoped_refptr<libwebrtc::RTCPeerConnectionFactory> factory_;
    remote::media::CapturePipeline &capturePipeline_;
    remote::media::AudioPipeline &audioPipeline_;
    std::string sessionId_;
    std::string remotePeerId_;
    remote::signaling::SessionPermissions permissions_;
    remote::rtc::IceServerConfig iceConfig_;
    SessionCallbacks callbacks_;

    std::shared_ptr<std::atomic_bool> alive_ =
        std::make_shared<std::atomic_bool>(true);

    remote::rtc::ChannelRouter router_;
    remote::rtc::FileChannel fileChannel_;
    std::unique_ptr<remote::rtc::PeerSession> peer_;
    remote::platform::InputInjector inputInjector_;
    remote::rtc::ConnectionStatsCollector statsCollector_;

    uint32_t displayRevision_ = 1;
    std::string lastSentClipboard_;
    std::string lastInjectedClipboard_;
    int64_t lastClipboardCheckMs_ = 0;
    int64_t lastStatsCheckMs_ = 0;
    int64_t lastCursorCheckMs_ = 0;
    uint8_t lastCursorShape_ = 0xFE;
};

} // namespace remote::session
