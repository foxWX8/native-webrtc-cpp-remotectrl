#include "ControllerSession.h"

#include "core/Types.h"
#include "platform/ClipboardMonitor.h"
#include "rtc_rtp_transceiver.h"

namespace remote::session {

ControllerSession::ControllerSession(
    remote::core::EventLoop &loop,
    remote::core::Logger &logger,
    libwebrtc::scoped_refptr<libwebrtc::RTCPeerConnectionFactory> factory,
    remote::media::D3D11VideoSink &videoSink,
    remote::media::AudioPipeline &audioPipeline,
    std::string sessionId,
    std::string remotePeerId,
    const remote::rtc::IceServerConfig &iceConfig,
    SessionCallbacks callbacks)
    : loop_(loop),
      logger_(logger),
      factory_(std::move(factory)),
      videoSink_(videoSink),
      audioPipeline_(audioPipeline),
      sessionId_(std::move(sessionId)),
      remotePeerId_(std::move(remotePeerId)),
      iceConfig_(iceConfig),
      callbacks_(std::move(callbacks)),
      router_(loop),
      fileChannel_(router_)
{
    router_.setSessionId(sessionId_);
    router_.setHandlers(
        [this](const std::string &type, const nlohmann::json &payload) {
            onJsonMessage(type, payload);
        },
        [this](const uint8_t *data, size_t size) {
            fileChannel_.handleBinaryPacket(data, size);
        },
        [this](bool ctlReady, bool /*fileReady*/) {
            if (ctlReady) {
                logger_.success("Session", "控制通道已就绪", remotePeerId_);
                router_.sendReliable("video.request_frame", nlohmann::json::object());
            }
            if (callbacks_.onStateUpdated) {
                callbacks_.onStateUpdated();
            }
        });

    router_.setAudioBinaryHandler([this](const uint8_t *data, size_t size) {
        audioPipeline_.handleIncomingSystemAudio(data, size);
    });
    router_.setRealtimeBinaryHandler([this](const uint8_t *data, size_t size) {
        if (data && size >= 2 && data[0] == 0xB3) {
            remoteCursorShape_ = data[1];
        }
    });

    fileChannel_.setProgressCallback([this](const nlohmann::json &ev) {
        if (callbacks_.onFileProgress) {
            callbacks_.onFileProgress(ev);
        }
    });
}

ControllerSession::~ControllerSession()
{
    stop();
}

bool ControllerSession::start()
{
    remote::rtc::PeerSessionCallbacks pcCbs;
    pcCbs.onLocalSdp = callbacks_.onLocalSdp;
    pcCbs.onLocalIce = callbacks_.onLocalIce;
    pcCbs.onConnectionState = callbacks_.onConnectionState;
    pcCbs.onIceState = callbacks_.onIceState;
    pcCbs.onNegotiationError = callbacks_.onError;
    pcCbs.onDataChannel = [this](libwebrtc::scoped_refptr<libwebrtc::RTCDataChannel> ch) {
        router_.attachIncomingChannel(std::move(ch));
    };
    pcCbs.onRemoteTrack = [this](libwebrtc::scoped_refptr<libwebrtc::RTCMediaTrack> tr) {
        onRemoteTrack(std::move(tr));
    };
    pcCbs.onRemoteTrackRemoved = [this](libwebrtc::scoped_refptr<libwebrtc::RTCMediaTrack> tr) {
        onRemoteTrackRemoved(std::move(tr));
    };

    // Impolite role (Controller initiates offer and wins glare)
    peer_ = std::make_unique<remote::rtc::PeerSession>(
        loop_, factory_, /*polite=*/false, iceConfig_, std::move(pcCbs));
    if (!peer_->initialize()) {
        return false;
    }

    // Negotiate incoming remote screen video track cleanly via Unified Plan RecvOnly transceiver
    auto init = libwebrtc::RTCRtpTransceiverInit::Create(
        libwebrtc::RTCRtpTransceiverDirection::kRecvOnly, {}, {});
    peer_->pc()->AddTransceiver(libwebrtc::RTCMediaType::VIDEO, init);
    peer_->preferCodecs(
        libwebrtc::RTCMediaType::VIDEO,
        {"video/H265", "video/HEVC", "video/H264"});

    const auto alive = alive_;
    audioPipeline_.setOutgoingAudioPacketCallback(
        [this, alive](std::vector<uint8_t> pkt) {
            loop_.post([this, alive, pkt = std::move(pkt)]() {
                if (alive->load()) {
                    router_.sendAudioBinary(pkt.data(), pkt.size());
                }
            });
        });
    audioPipeline_.attachToPeer(factory_, peer_->pc(), /*isHost=*/false);
    if (!router_.createCallerChannels(peer_->pc())) {
        logger_.warn("Session", "创建数据通道部分失败");
    }

    lastSentClipboard_ = remote::platform::ClipboardMonitor::readTextUtf8();
    peer_->startNegotiation();
    return true;
}

void ControllerSession::stop()
{
    alive_->store(false);
    fileChannel_.reset();
    router_.closeAll();

    if (remoteVideoTrack_) {
        remoteVideoTrack_->RemoveRenderer(&videoSink_);
        remoteVideoTrack_ = nullptr;
    }
    videoSink_.clear();
    if (autoMutedForLoopback_) {
        audioPipeline_.setRemoteMuted(false);
        autoMutedForLoopback_ = false;
    }
    audioPipeline_.detachAll();

    if (peer_) {
        peer_->close();
        peer_.reset();
    }
    statsCollector_.resetAll();
}

void ControllerSession::tick()
{
    fileChannel_.pumpOutgoing();
    const int64_t now = remote::core::nowMs();
    if (now - lastClipboardCheckMs_ >= 800) {
        lastClipboardCheckMs_ = now;
        pollClipboard();
    }
    if (now - lastStatsCheckMs_ >= 1000) {
        lastStatsCheckMs_ = now;
        pollStats();
    }
}

void ControllerSession::handleRemoteSdp(
    const std::string &type, const std::string &sdp)
{
    if (peer_) {
        peer_->handleRemoteSdp(type, sdp);
    }
}

void ControllerSession::handleRemoteIce(
    const std::string &mid, int mlineIndex, const std::string &candidate)
{
    if (peer_) {
        peer_->handleRemoteIce(mid, mlineIndex, candidate);
    }
}

void ControllerSession::triggerIceRestart()
{
    if (peer_) {
        peer_->triggerIceRestart();
    }
}

bool ControllerSession::sendPointerMove(double nx, double ny)
{
    if (!router_.controlReady() || !remotePermissions_.input) {
        return false;
    }
    // Moonlight-style 9-byte binary fast-path: [0xB1][float nx][float ny] (zero JSON overhead)
    uint8_t pkt[9];
    pkt[0] = 0xB1;
    const float fx = static_cast<float>(nx);
    const float fy = static_cast<float>(ny);
    std::memcpy(pkt + 1, &fx, 4);
    std::memcpy(pkt + 5, &fy, 4);
    return router_.sendRealtimeBinary(pkt, sizeof(pkt));
}

bool ControllerSession::sendPointerButton(
    const std::string &button, bool down, double nx, double ny)
{
    if (!router_.controlReady() || !remotePermissions_.input) {
        return false;
    }
    return router_.sendReliable("input.pointer_button", {
        {"button", button},
        {"down", down},
        {"nx", nx},
        {"ny", ny},
        {"displayRevision", remoteDisplayRevision_}
    });
}

bool ControllerSession::sendWheel(int dx, int dy)
{
    if (!router_.controlReady() || !remotePermissions_.input) {
        return false;
    }
    uint8_t pkt[5];
    pkt[0] = 0xB2;
    const int16_t sdx = static_cast<int16_t>(std::clamp(dx, -32768, 32767));
    const int16_t sdy = static_cast<int16_t>(std::clamp(dy, -32768, 32767));
    std::memcpy(pkt + 1, &sdx, 2);
    std::memcpy(pkt + 3, &sdy, 2);
    return router_.sendRealtimeBinary(pkt, sizeof(pkt));
}

bool ControllerSession::sendKey(
    uint32_t scanCode, uint32_t virtualKey, bool extended, bool down)
{
    if (!router_.controlReady() || !remotePermissions_.input) {
        return false;
    }
    return router_.sendReliable("input.key", {
        {"scanCode", scanCode},
        {"virtualKey", virtualKey},
        {"extended", extended},
        {"down", down}
    });
}

bool ControllerSession::sendReleaseAllInputs()
{
    if (!router_.controlReady()) {
        return false;
    }
    return router_.sendReliable("input.release_all", nlohmann::json::object());
}

bool ControllerSession::requestQuality(const std::string &preset)
{
    if (!router_.controlReady()) {
        return false;
    }
    return router_.sendReliable("quality.set", {{"preset", preset}});
}

bool ControllerSession::requestRemoteDisplay(int displayIndex)
{
    if (!router_.controlReady() || displayIndex < 0) {
        return false;
    }
    return router_.sendReliable("display.select", {{"index", displayIndex}});
}

bool ControllerSession::sendChat(const std::string &text)
{
    const std::string trimmed = remote::core::trim(text);
    if (trimmed.empty() || !router_.controlReady()) {
        return false;
    }
    const int64_t ts = remote::core::nowMs();
    if (!router_.sendReliable("chat.text", {{"text", trimmed}, {"ts", ts}})) {
        return false;
    }
    if (callbacks_.onChatMessage) {
        callbacks_.onChatMessage({
            {"sender", "self"},
            {"peerId", remotePeerId_},
            {"text", trimmed},
            {"time", remote::core::formatLocalTime("%H:%M")}
        });
    }
    return true;
}

bool ControllerSession::sendFile(
    const std::string &localPathUtf8, std::string &errorOut)
{
    if (!remotePermissions_.file) {
        errorOut = "被控端未授权文件传输";
        return false;
    }
    return fileChannel_.startSendFile(localPathUtf8, errorOut);
}

bool ControllerSession::sendBye(const std::string &reason)
{
    if (!router_.controlReady()) return false;
    return router_.sendReliable("session.bye", {{"reason", reason}});
}

nlohmann::json ControllerSession::statsJson() const
{
    return {
        {"rttMs", statsCollector_.roundTripTimeMs()},
        {"fps", statsCollector_.videoFrameRate()},
        {"bitrateMbps", statsCollector_.videoBitrateMbps()},
        {"packetLossPercent", statsCollector_.packetLossPercent()},
        {"route", statsCollector_.connectionRoute()},
        {"relayed", statsCollector_.relayedConnection()},
        {"hwEncode", statsCollector_.hardwareVideoEncodingActive()},
        {"encoder", statsCollector_.videoEncoderImplementation()},
        {"frameWidth", videoSink_.frameWidth()},
        {"frameHeight", videoSink_.frameHeight()}
    };
}

void ControllerSession::onJsonMessage(
    const std::string &type, const nlohmann::json &payload)
{
    if (type == "session.bye") {
        const std::string reason = payload.value("reason", std::string("对方已结束远程会话"));
        if (callbacks_.onRemoteBye) {
            callbacks_.onRemoteBye(reason);
        }
        return;
    }

    if (type == "control.ready") {
        remoteDisplayRevision_ = payload.value("displayRevision", 0U);
        if (payload.contains("permissions")) {
            remotePermissions_ =
                remote::signaling::SessionPermissions::fromJson(payload["permissions"]);
        }
        remoteQualityPreset_ = payload.value("qualityPreset", remoteQualityPreset_);
        remoteDisplayCount_ = payload.value("displayCount", 1);
        remoteSelectedDisplay_ = payload.value("selectedDisplay", 0);

        // Same-PC loopback guard: if Host & Controller run on the exact same Windows machine,
        // Host WASAPI loopback captures Controller's own WASAPI playout in an infinite unity-gain
        // feedback loop that rapidly saturates into endless static noise. Auto-mute remote audio!
        const std::string hostMachineId = payload.value("machineId", std::string{});
        if (!hostMachineId.empty() && hostMachineId == remote::core::machineIdSeed()
            && !autoMutedForLoopback_ && !audioPipeline_.remoteMuted()) {
            autoMutedForLoopback_ = true;
            audioPipeline_.setRemoteMuted(true);
            logger_.warn(
                "Audio",
                "检测到同机双端回环测试，已自动静音远端声音以防止声卡无限自激啸叫",
                "跨设备远控时会自动恢复立体声系统声音");
        }

        if (videoSink_.frameWidth() <= 0) {
            router_.sendReliable("video.request_frame", nlohmann::json::object());
        }
        if (callbacks_.onStateUpdated) {
            callbacks_.onStateUpdated();
        }
        return;
    }

    if (type == "quality.applied") {
        remoteQualityPreset_ = payload.value("preset", remoteQualityPreset_);
        if (callbacks_.onStateUpdated) {
            callbacks_.onStateUpdated();
        }
        return;
    }

    if (type == "clipboard.text") {
        if (!remotePermissions_.clipboard) return;
        const std::string text = payload.value("text", std::string{});
        if (!text.empty() && text != lastSentClipboard_) {
            lastInjectedClipboard_ = text;
            lastSentClipboard_ = text;
            remote::platform::ClipboardMonitor::writeTextUtf8(text);
        }
        return;
    }

    if (type == "chat.text") {
        const std::string text = payload.value("text", std::string{});
        if (!text.empty() && callbacks_.onChatMessage) {
            callbacks_.onChatMessage({
                {"sender", "peer"},
                {"peerId", remotePeerId_},
                {"text", text},
                {"time", remote::core::formatLocalTime("%H:%M")}
            });
        }
    }
}

void ControllerSession::onRemoteTrack(
    libwebrtc::scoped_refptr<libwebrtc::RTCMediaTrack> track)
{
    if (!track) return;
    const std::string kind = track->kind().std_string();
    if (kind == "video") {
        auto *videoTrack = static_cast<libwebrtc::RTCVideoTrack *>(track.get());
        if (remoteVideoTrack_.get() == videoTrack) {
            return;
        }
        if (remoteVideoTrack_) {
            remoteVideoTrack_->RemoveRenderer(&videoSink_);
        }
        remoteVideoTrack_ = videoTrack;
        remoteVideoTrack_->AddRenderer(&videoSink_);
        logger_.success("Media", "已绑定远端桌面视频流", remotePeerId_);
        if (callbacks_.onStateUpdated) {
            callbacks_.onStateUpdated();
        }
    } else if (kind == "audio") {
        audioPipeline_.attachRemoteAudioTrack(track);
        if (callbacks_.onStateUpdated) {
            callbacks_.onStateUpdated();
        }
    }
}

void ControllerSession::onRemoteTrackRemoved(
    libwebrtc::scoped_refptr<libwebrtc::RTCMediaTrack> track)
{
    if (track && remoteVideoTrack_
        && track->id().std_string() == remoteVideoTrack_->id().std_string()) {
        remoteVideoTrack_->RemoveRenderer(&videoSink_);
        remoteVideoTrack_ = nullptr;
        videoSink_.clear();
        if (callbacks_.onStateUpdated) {
            callbacks_.onStateUpdated();
        }
    }
}

void ControllerSession::pollClipboard()
{
    if (!router_.controlReady() || !remotePermissions_.clipboard) {
        return;
    }
    const std::string current = remote::platform::ClipboardMonitor::readTextUtf8();
    if (current.empty() || current.size() > 64 * 1024
        || current == lastSentClipboard_ || current == lastInjectedClipboard_) {
        return;
    }
    if (router_.sendReliable("clipboard.text", {{"text", current}})) {
        lastSentClipboard_ = current;
    }
}

void ControllerSession::pollStats()
{
    if (!peer_ || !peer_->pc()) return;
    uint64_t gen = 0;
    if (!statsCollector_.beginRequest(gen)) return;

    const auto alive = alive_;
    peer_->pc()->GetStats(
        [this, alive, gen](
            const libwebrtc::vector<
                libwebrtc::scoped_refptr<libwebrtc::MediaRTCStats>> reports) {
            if (!alive->load()) return;
            auto sample = remote::rtc::ConnectionStatsCollector::parseReports(reports);
            loop_.post([this, alive, gen, sample = std::move(sample)]() {
                if (!alive->load()) return;
                remote::rtc::StatsUpdateOutcome outcome;
                if (statsCollector_.applySample(
                        gen, sample, remote::core::nowMs(), outcome)) {
                    if (outcome.routeChanged) {
                        logger_.info(
                            "ICE", "传输路径确认", outcome.route);
                    }
                    if (callbacks_.onStatsUpdated) {
                        callbacks_.onStatsUpdated(statsJson());
                    }
                }
            });
        },
        [this, alive, gen](const char *) {
            loop_.post([this, alive, gen]() {
                if (alive->load()) {
                    statsCollector_.completeFailedRequest(gen);
                }
            });
        });
}

} // namespace remote::session
