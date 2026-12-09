#include "HostSession.h"

#include "core/Types.h"
#include "platform/ClipboardMonitor.h"

namespace remote::session {

HostSession::HostSession(
    remote::core::EventLoop &loop,
    remote::core::Logger &logger,
    libwebrtc::scoped_refptr<libwebrtc::RTCPeerConnectionFactory> factory,
    remote::media::CapturePipeline &capturePipeline,
    remote::media::AudioPipeline &audioPipeline,
    std::string sessionId,
    std::string remotePeerId,
    remote::signaling::SessionPermissions permissions,
    const remote::rtc::IceServerConfig &iceConfig,
    SessionCallbacks callbacks)
    : loop_(loop),
      logger_(logger),
      factory_(std::move(factory)),
      capturePipeline_(capturePipeline),
      audioPipeline_(audioPipeline),
      sessionId_(std::move(sessionId)),
      remotePeerId_(std::move(remotePeerId)),
      permissions_(permissions),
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
            if (permissions_.file) {
                fileChannel_.handleBinaryPacket(data, size);
            }
        },
        [this](bool ctlReady, bool /*fileReady*/) {
            if (ctlReady) {
                sendControlReady();
                logger_.success("Host", "被控数据通道已建立", remotePeerId_);
            }
            if (callbacks_.onStateUpdated) {
                callbacks_.onStateUpdated();
            }
        });

    router_.setAudioBinaryHandler([this](const uint8_t *data, size_t size) {
        audioPipeline_.handleIncomingSystemAudio(data, size);
    });
    router_.setRealtimeBinaryHandler([this](const uint8_t *data, size_t size) {
        onRealtimeBinary(data, size);
    });

    fileChannel_.setProgressCallback([this](const nlohmann::json &ev) {
        if (callbacks_.onFileProgress) {
            callbacks_.onFileProgress(ev);
        }
    });
}

HostSession::~HostSession()
{
    stop();
}

bool HostSession::start()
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
        if (tr && tr->kind().std_string() == "audio") {
            audioPipeline_.attachRemoteAudioTrack(tr);
            if (callbacks_.onStateUpdated) {
                callbacks_.onStateUpdated();
            }
        }
    };

    // Polite role (Host yields on offer glare via automatic rollback)
    peer_ = std::make_unique<remote::rtc::PeerSession>(
        loop_, factory_, /*polite=*/true, iceConfig_, std::move(pcCbs));
    if (!peer_->initialize()) {
        return false;
    }

    if (capturePipeline_.selectedDisplay() < 0) {
        capturePipeline_.refreshDisplays();
    }
    if (capturePipeline_.selectedDisplay() >= 0) {
        inputInjector_.setTargetDisplay(capturePipeline_.selectedDisplay());
    }

    const auto alive = alive_;
    audioPipeline_.setOutgoingAudioPacketCallback(
        [this, alive](std::vector<uint8_t> pkt) {
            loop_.post([this, alive, pkt = std::move(pkt)]() {
                if (alive->load()) {
                    router_.sendAudioBinary(pkt.data(), pkt.size());
                }
            });
        });
    audioPipeline_.attachToPeer(factory_, peer_->pc(), /*isHost=*/true);

    if (permissions_.screen) {
        std::string captureErr;
        if (!capturePipeline_.startAndAttach(
                peer_->pc(),
                audioPipeline_.capabilities().hardwareH265Available
                    || audioPipeline_.capabilities().hardwareH264Available,
                captureErr)) {
            logger_.warn("Host", "启动桌面共享失败", captureErr);
        } else {
            peer_->preferCodecs(
                libwebrtc::RTCMediaType::VIDEO,
                {"video/H265", "video/HEVC", "video/H264"});
        }
    }

    lastSentClipboard_ = remote::platform::ClipboardMonitor::readTextUtf8();
    return true;
}

void HostSession::stop()
{
    alive_->store(false);
    inputInjector_.releaseAll();
    fileChannel_.reset();
    router_.closeAll();
    capturePipeline_.stop(peer_ ? peer_->pc() : nullptr);
    audioPipeline_.detachAll();

    if (peer_) {
        peer_->close();
        peer_.reset();
    }
    statsCollector_.resetAll();
}

void HostSession::tick()
{
    fileChannel_.pumpOutgoing();
    const int64_t now = remote::core::nowMs();
    if (now - lastCursorCheckMs_ >= 50) {
        lastCursorCheckMs_ = now;
        pollCursorShape();
    }
    if (now - lastClipboardCheckMs_ >= 800) {
        lastClipboardCheckMs_ = now;
        pollClipboard();
    }
    if (now - lastStatsCheckMs_ >= 1000) {
        lastStatsCheckMs_ = now;
        pollStats();
    }
}

void HostSession::handleRemoteSdp(
    const std::string &type, const std::string &sdp)
{
    if (peer_) {
        peer_->handleRemoteSdp(type, sdp);
    }
}

void HostSession::handleRemoteIce(
    const std::string &mid, int mlineIndex, const std::string &candidate)
{
    if (peer_) {
        peer_->handleRemoteIce(mid, mlineIndex, candidate);
    }
}

void HostSession::triggerIceRestart()
{
    if (peer_) {
        peer_->triggerIceRestart();
    }
}

void HostSession::updatePermissions(
    const remote::signaling::SessionPermissions &permissions)
{
    const bool wasInput = permissions_.input;
    const bool wasScreen = permissions_.screen;
    permissions_ = permissions;

    if (wasInput && !permissions_.input) {
        inputInjector_.releaseAll();
    }
    if (peer_ && peer_->pc()) {
        if (!wasScreen && permissions_.screen) {
            std::string err;
            capturePipeline_.startAndAttach(
                peer_->pc(),
                audioPipeline_.capabilities().hardwareH264Available,
                err);
        } else if (wasScreen && !permissions_.screen) {
            capturePipeline_.stop(peer_->pc());
        }
    }
    sendControlReady();
}

bool HostSession::switchDisplay(int displayIndex, std::string &errorOut)
{
    if (!capturePipeline_.switchLiveDisplay(displayIndex, errorOut)) {
        return false;
    }
    inputInjector_.releaseAll();
    inputInjector_.setTargetDisplay(displayIndex);
    ++displayRevision_;
    sendControlReady();
    return true;
}

bool HostSession::applyQualityPreset(const std::string &preset)
{
    if (!capturePipeline_.setQualityPreset(preset)) {
        return false;
    }
    if (router_.controlReady()) {
        router_.sendReliable(
            "quality.applied", {{"preset", capturePipeline_.qualityPreset()}});
    }
    return true;
}

void HostSession::releaseInjectedInputs()
{
    inputInjector_.releaseAll();
}

bool HostSession::sendChat(const std::string &text)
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

bool HostSession::sendFile(
    const std::string &localPathUtf8, std::string &errorOut)
{
    if (!permissions_.file) {
        errorOut = "当前会话已禁用文件传输";
        return false;
    }
    return fileChannel_.startSendFile(localPathUtf8, errorOut);
}

bool HostSession::sendBye(const std::string &reason)
{
    if (!router_.controlReady()) return false;
    return router_.sendReliable("session.bye", {{"reason", reason}});
}

nlohmann::json HostSession::statsJson() const
{
    const auto geom = capturePipeline_.activeDisplayGeometry();
    return {
        {"rttMs", statsCollector_.roundTripTimeMs()},
        {"fps", statsCollector_.videoFrameRate()},
        {"bitrateMbps", statsCollector_.videoBitrateMbps()},
        {"packetLossPercent", statsCollector_.packetLossPercent()},
        {"route", statsCollector_.connectionRoute()},
        {"relayed", statsCollector_.relayedConnection()},
        {"hwEncode", statsCollector_.hardwareVideoEncodingActive()},
        {"encoder", statsCollector_.videoEncoderImplementation()},
        {"frameWidth", geom.width},
        {"frameHeight", geom.height}
    };
}

void HostSession::sendControlReady()
{
    if (!router_.controlReady()) return;
    const auto geom = capturePipeline_.activeDisplayGeometry();
    router_.sendReliable("control.ready", {
        {"displayRevision", displayRevision_},
        {"permissions", permissions_.toJson()},
        {"qualityPreset", capturePipeline_.qualityPreset()},
        {"displayCount", static_cast<int>(capturePipeline_.displays().size())},
        {"selectedDisplay", capturePipeline_.selectedDisplay()},
        {"width", geom.width},
        {"height", geom.height},
        {"machineId", remote::core::machineIdSeed()}
    });

    if (permissions_.screen) {
        capturePipeline_.requestFrameRefresh();
        const auto alive = alive_;
        loop_.postDelayed(350, [this, alive]() {
            if (alive->load() && permissions_.screen) {
                capturePipeline_.requestFrameRefresh();
            }
        });
    }
}

void HostSession::onRealtimeBinary(const uint8_t *data, size_t size)
{
    if (!data || size == 0 || !permissions_.input) return;
    if (data[0] == 0xB1 && size >= 9) {
        float nx = 0.5f, ny = 0.5f;
        std::memcpy(&nx, data + 1, 4);
        std::memcpy(&ny, data + 5, 4);
        inputInjector_.pointerMove(static_cast<double>(nx), static_cast<double>(ny));
    } else if (data[0] == 0xB2 && size >= 5) {
        int16_t dx = 0, dy = 0;
        std::memcpy(&dx, data + 1, 2);
        std::memcpy(&dy, data + 3, 2);
        inputInjector_.wheel(static_cast<int>(dx), static_cast<int>(dy));
    }
}

void HostSession::pollCursorShape()
{
    if (!router_.controlReady()) return;
    uint8_t shape = 0; // default arrow
#ifdef _WIN32
    CURSORINFO ci{};
    ci.cbSize = sizeof(ci);
    if (GetCursorInfo(&ci)) {
        if ((ci.flags & CURSOR_SHOWING) == 0) {
            shape = 255; // hidden (e.g. 3D game or fullscreen video)
        } else if (ci.hCursor) {
            static const HCURSOR hArrow = LoadCursorW(nullptr, IDC_ARROW);
            static const HCURSOR hIbeam = LoadCursorW(nullptr, IDC_IBEAM);
            static const HCURSOR hHand = LoadCursorW(nullptr, IDC_HAND);
            static const HCURSOR hWait = LoadCursorW(nullptr, IDC_WAIT);
            static const HCURSOR hAppStart = LoadCursorW(nullptr, IDC_APPSTARTING);
            static const HCURSOR hCross = LoadCursorW(nullptr, IDC_CROSS);
            static const HCURSOR hSizeWE = LoadCursorW(nullptr, IDC_SIZEWE);
            static const HCURSOR hSizeNS = LoadCursorW(nullptr, IDC_SIZENS);
            static const HCURSOR hSizeNWSE = LoadCursorW(nullptr, IDC_SIZENWSE);
            static const HCURSOR hSizeNESW = LoadCursorW(nullptr, IDC_SIZENESW);
            static const HCURSOR hSizeAll = LoadCursorW(nullptr, IDC_SIZEALL);
            static const HCURSOR hNo = LoadCursorW(nullptr, IDC_NO);
            static const HCURSOR hHelp = LoadCursorW(nullptr, IDC_HELP);
            if (ci.hCursor == hIbeam) shape = 1;
            else if (ci.hCursor == hHand) shape = 2;
            else if (ci.hCursor == hWait) shape = 3;
            else if (ci.hCursor == hAppStart) shape = 4;
            else if (ci.hCursor == hCross) shape = 5;
            else if (ci.hCursor == hSizeWE) shape = 6;
            else if (ci.hCursor == hSizeNS) shape = 7;
            else if (ci.hCursor == hSizeNWSE) shape = 8;
            else if (ci.hCursor == hSizeNESW) shape = 9;
            else if (ci.hCursor == hSizeAll) shape = 10;
            else if (ci.hCursor == hNo) shape = 11;
            else if (ci.hCursor == hHelp) shape = 12;
            else if (ci.hCursor == hArrow) shape = 0;
        }
    }
#endif
    if (shape != lastCursorShape_) {
        lastCursorShape_ = shape;
        const uint8_t pkt[2] = {0xB3, shape};
        router_.sendRealtimeBinary(pkt, sizeof(pkt));
    }
}

void HostSession::onJsonMessage(
    const std::string &type, const nlohmann::json &payload)
{
    if (type == "session.bye") {
        const std::string reason = payload.value("reason", std::string("对方已结束远程会话"));
        if (callbacks_.onRemoteBye) {
            callbacks_.onRemoteBye(reason);
        }
        return;
    }

    if (type == "video.request_frame") {
        if (permissions_.screen) {
            capturePipeline_.requestFrameRefresh();
        }
        return;
    }
    if (type == "input.pointer_move") {
        if (!permissions_.input) return;
        const uint32_t rev = payload.value("displayRevision", 0U);
        if (rev != 0 && rev != displayRevision_) return;
        inputInjector_.pointerMove(
            payload.value("nx", 0.5), payload.value("ny", 0.5));
        return;
    }

    if (type == "input.pointer_button") {
        if (!permissions_.input) return;
        const uint32_t rev = payload.value("displayRevision", 0U);
        if (rev != 0 && rev != displayRevision_) return;
        inputInjector_.pointerButton(
            payload.value("button", std::string("left")),
            payload.value("down", false),
            payload.value("nx", 0.5),
            payload.value("ny", 0.5));
        return;
    }

    if (type == "input.wheel") {
        if (!permissions_.input) return;
        const uint32_t rev = payload.value("displayRevision", 0U);
        if (rev != 0 && rev != displayRevision_) return;
        inputInjector_.wheel(
            payload.value("dx", 0), payload.value("dy", 0));
        return;
    }

    if (type == "input.key") {
        if (!permissions_.input) return;
        inputInjector_.key(
            payload.value("scanCode", 0U),
            payload.value("virtualKey", 0U),
            payload.value("extended", false),
            payload.value("down", false));
        return;
    }

    if (type == "input.release_all") {
        inputInjector_.releaseAll();
        return;
    }

    if (type == "quality.set") {
        const std::string preset = payload.value("preset", std::string{});
        if (applyQualityPreset(preset) && callbacks_.onStateUpdated) {
            callbacks_.onStateUpdated();
        }
        return;
    }

    if (type == "display.select") {
        if (!permissions_.screen) return;
        const int idx = payload.value("index", -1);
        std::string err;
        if (switchDisplay(idx, err) && callbacks_.onStateUpdated) {
            callbacks_.onStateUpdated();
        }
        return;
    }

    if (type == "clipboard.text") {
        if (!permissions_.clipboard) return;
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

void HostSession::pollClipboard()
{
    if (!router_.controlReady() || !permissions_.clipboard) {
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

void HostSession::pollStats()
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
