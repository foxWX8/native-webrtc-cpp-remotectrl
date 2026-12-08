#include "SessionManager.h"

#include "core/Types.h"
#include "rtc/CaptureQualityCatalog.h"

namespace remote::session {

SessionManager::SessionManager(
    remote::core::EventLoop &loop,
    remote::core::Logger &logger,
    remote::services::SettingsService &settings,
    remote::services::ConsentService &consent,
    remote::services::PresenceService &presence,
    remote::media::D3D11VideoSink &videoSink)
    : loop_(loop),
      logger_(logger),
      settings_(settings),
      consent_(consent),
      presence_(presence),
      videoSink_(videoSink),
      capturePipeline_(loop)
{
    hostGrantedPermissions_.screen = true;
    hostGrantedPermissions_.input = settings_.allowInputByDefault();
    hostGrantedPermissions_.clipboard = settings_.allowClipboardByDefault();
    hostGrantedPermissions_.file = true;

    capturePipeline_.setQualityPreset(settings_.defaultQuality());
    capturePipeline_.setErrorCallback([this](const std::string &err) {
        logger_.error("Capture", "桌面采集异常", err);
    });

    stateMachine_.setTransitionCallback(
        [this](SessionState /*from*/, SessionState to, SessionEvent /*ev*/, const std::string &reason) {
            logger_.info(
                "Session",
                std::string(SessionStateMachine::toDisplayText(to)),
                reason);
            pushSessionState();
        });

    consent_.setCallbacks(
        [this](const nlohmann::json &promptOrNull) {
            if (onEventPush_) {
                onEventPush_("event.consent.prompt", {{"prompt", promptOrNull}});
            }
        },
        [this](
            bool approved,
            const std::string &inviteId,
            const std::string &callerId,
            const remote::signaling::SessionPermissions &granted,
            const std::string &rejectReason) {
            onConsentDecision(approved, inviteId, callerId, granted, rejectReason);
        });

    presence_.setCallbacks(
        [this](const std::string &evName, const nlohmann::json &data) {
            if (onEventPush_) {
                onEventPush_("event." + evName, data);
            }
        },
        [this](const nlohmann::json &msg) {
            onSignalingMessage(msg);
        });

    videoSink_.setFrameGeometryCallback(
        [this](int /*width*/, int /*height*/, bool /*hw*/) {
            loop_.post([this]() { pushSessionState(); });
        });
}

SessionManager::~SessionManager()
{
    shutdown();
}

bool SessionManager::initializeRuntime()
{
    if (runtimeReady_) return true;

    if (!libwebrtc::LibWebRTC::Initialize()) {
        logger_.error("RTC", "libwebrtc 初始化失败");
        return false;
    }

    factory_ = libwebrtc::LibWebRTC::CreateRTCPeerConnectionFactory();
    if (!factory_ || !factory_->Initialize()) {
        factory_ = nullptr;
        libwebrtc::LibWebRTC::Terminate();
        logger_.error("RTC", "PeerConnectionFactory 初始化失败");
        return false;
    }

    capturePipeline_.setFactory(factory_);
    capturePipeline_.refreshDisplays();
    audioPipeline_.detectCapabilities(factory_);
    runtimeReady_ = true;
    logger_.success(
        "RTC",
        "WebRTC 原生引擎就绪",
        "显示器数量: " + std::to_string(capturePipeline_.displays().size()));
    return true;
}

void SessionManager::shutdown()
{
    disconnectSession("应用退出", true);
    presence_.disconnectSignaling();
    consent_.cancelPending();

    if (runtimeReady_) {
        capturePipeline_.stop(nullptr);
        capturePipeline_.setFactory(nullptr);
        audioPipeline_.detachAll();
        factory_ = nullptr;
        libwebrtc::LibWebRTC::Terminate();
        runtimeReady_ = false;
    }
}

void SessionManager::tick()
{
    if (controller_) {
        controller_->tick();
    }
    if (host_) {
        host_->tick();
    }
}

bool SessionManager::connectToPeer(const std::string &rawPeerId, std::string &errorOut)
{
    const std::string peerId = remote::core::trim(rawPeerId);
    if (peerId.empty()) {
        errorOut = "请输入有效的远端设备 ID";
        return false;
    }
    if (peerId == settings_.localDeviceId()) {
        errorOut = "不能连接本机自身的设备 ID";
        return false;
    }
    if (!presence_.client().connected()) {
        errorOut = "信令服务器尚未连接";
        return false;
    }
    if (!initializeRuntime()) {
        errorOut = "WebRTC 引擎初始化失败";
        return false;
    }

    if (!SessionStateMachine::isTerminalOrIdle(stateMachine_.state())) {
        disconnectSession("切换连接目标", true);
    }
    if (stateMachine_.state() == SessionState::Closed) {
        stateMachine_.apply(SessionEvent::Reset);
    }

    remotePeerId_ = peerId;
    role_ = SessionRole::Controller;
    activeInviteId_ = remote::core::generateUuid();
    activeSessionId_.clear();
    chatHistory_.clear();

    std::string livePeerName;
    for (const auto &p : presence_.client().onlinePeers()) {
        if (p.userId == peerId && !p.deviceName.empty()) {
            livePeerName = p.deviceName;
            break;
        }
    }

    // If connected to a legacy v1 server, skip v2 invite and negotiate directly
    if (presence_.client().negotiatedProtocolVersion() < 2) {
        legacyV1Mode_ = true;
        stateMachine_.apply(SessionEvent::SendInvite, "正在连接 " + peerId);
        stateMachine_.apply(SessionEvent::InviteAccepted, "正在协商媒体通道 (兼容 v1)");
        remote::signaling::SessionPermissions perms;
        if (!startControllerSession({}, peerId, perms, settings_.iceConfig())) {
            errorOut = "创建主控会话失败";
            disconnectSession(errorOut, false);
            return false;
        }
        settings_.recordRecentPeer(peerId, livePeerName);
        return true;
    }

    legacyV1Mode_ = false;
    stateMachine_.apply(SessionEvent::SendInvite, "正在等待对方授权 (" + peerId + ")");

    remote::signaling::SessionPermissions reqPerms;
    const std::string selfName = settings_.localDeviceName().empty()
        ? settings_.localDeviceId()
        : settings_.localDeviceName();
    if (!presence_.client().sendMessage(remote::signaling::msg::makeInvite(
            peerId, activeInviteId_, selfName, reqPerms))) {
        errorOut = "发送会话邀请失败";
        disconnectSession(errorOut, false);
        return false;
    }

    loop_.cancelTimer(inviteTimer_);
    inviteTimer_ = loop_.postDelayed(32'000, [this]() {
        inviteTimer_ = 0;
        if (stateMachine_.state() == SessionState::Inviting) {
            stateMachine_.apply(SessionEvent::Timeout, "对方未在 30 秒内响应连接请求");
            teardownActivePeer();
        }
    });

    settings_.recordRecentPeer(peerId, livePeerName);
    return true;
}

void SessionManager::disconnectSession(const std::string &reason, bool notifyPeer)
{
    loop_.cancelTimer(inviteTimer_);
    inviteTimer_ = 0;
    loop_.cancelTimer(negotiateTimer_);
    negotiateTimer_ = 0;
    loop_.cancelTimer(reconnectTimer_);
    reconnectTimer_ = 0;
    loop_.cancelTimer(peerDropCheckTimer_);
    peerDropCheckTimer_ = 0;
    consent_.cancelPending();

    if (notifyPeer) {
        if (controller_) controller_->sendBye(reason);
        if (host_) host_->sendBye(reason);
    }

    if (notifyPeer && !remotePeerId_.empty() && presence_.client().connected()) {
        if (legacyV1Mode_) {
            presence_.client().sendMessage({
                {"type", "hangup"},
                {"toUserId", remotePeerId_},
                {"reason", reason}
            });
        } else if (!activeSessionId_.empty()) {
            presence_.client().sendMessage(
                remote::signaling::msg::makeSessionEnd(
                    remotePeerId_, activeSessionId_, reason));
        } else if (!activeInviteId_.empty()
                   && stateMachine_.state() == SessionState::Inviting) {
            presence_.client().sendMessage(
                remote::signaling::msg::makeReject(
                    remotePeerId_, activeInviteId_, "cancelled"));
        }
    }

    teardownActivePeer();

    if (!SessionStateMachine::isTerminalOrIdle(stateMachine_.state())) {
        stateMachine_.apply(SessionEvent::Hangup, reason);
    }
    stateMachine_.apply(SessionEvent::Reset, "就绪");
    pushSessionState();
}

bool SessionManager::respondConsent(
    const std::string &inviteId, bool approved, bool rememberTrusted)
{
    return consent_.respond(inviteId, approved, rememberTrusted);
}

bool SessionManager::refreshDisplays()
{
    if (!initializeRuntime()) return false;
    const bool ok = capturePipeline_.refreshDisplays();
    pushSessionState();
    return ok;
}

bool SessionManager::selectDisplay(int displayIndex, std::string &errorOut)
{
    if (host_) {
        const bool ok = host_->switchDisplay(displayIndex, errorOut);
        if (ok) pushSessionState();
        return ok;
    }
    if (controller_) {
        return controller_->requestRemoteDisplay(displayIndex);
    }
    if (!capturePipeline_.selectDisplay(displayIndex)) {
        errorOut = "显示器索引超出范围";
        return false;
    }
    pushSessionState();
    return true;
}

bool SessionManager::setQualityPreset(const std::string &preset)
{
    if (controller_) {
        return controller_->requestQuality(preset);
    }
    if (host_) {
        const bool ok = host_->applyQualityPreset(preset);
        if (ok) pushSessionState();
        return ok;
    }
    if (!capturePipeline_.setQualityPreset(preset)) {
        return false;
    }
    settings_.setDefaultQuality(preset);
    pushSessionState();
    return true;
}

bool SessionManager::setAudioMode(const std::string &mode)
{
    libwebrtc::scoped_refptr<libwebrtc::RTCPeerConnection> activePc;
    if (host_) activePc = host_->peerConnection();
    else if (controller_) activePc = controller_->peerConnection();

    if (!audioPipeline_.applyLiveMode(factory_, activePc, mode)) {
        return false;
    }
    pushSessionState();
    return true;
}

void SessionManager::setRemoteAudioMuted(bool muted)
{
    audioPipeline_.setRemoteMuted(muted);
    pushSessionState();
}

void SessionManager::setHostPermissions(
    const remote::signaling::SessionPermissions &permissions)
{
    hostGrantedPermissions_ = permissions;
    settings_.setAllowInputByDefault(permissions.input);
    settings_.setAllowClipboardByDefault(permissions.clipboard);
    if (host_) {
        host_->updatePermissions(permissions);
    }
    pushSessionState();
}

void SessionManager::emergencyReleaseInputs()
{
    if (host_) {
        host_->releaseInjectedInputs();
    }
    if (controller_) {
        controller_->sendReleaseAllInputs();
    }
    logger_.warn("Security", "已紧急释放全部远控键鼠输入");
}

bool SessionManager::sendChat(const std::string &text)
{
    if (controller_) return controller_->sendChat(text);
    if (host_) return host_->sendChat(text);
    return false;
}

bool SessionManager::sendFile(const std::string &localPathUtf8, std::string &errorOut)
{
    if (controller_) return controller_->sendFile(localPathUtf8, errorOut);
    if (host_) return host_->sendFile(localPathUtf8, errorOut);
    errorOut = "当前无活动远控会话";
    return false;
}

nlohmann::json SessionManager::snapshotJson() const
{
    const auto &caps = audioPipeline_.capabilities();
    nlohmann::json chatArr = nlohmann::json::array();
    for (const auto &c : chatHistory_) {
        chatArr.push_back(c);
    }

    const std::string activeQuality = controller_
        ? controller_->remoteQualityPreset()
        : capturePipeline_.qualityPreset();

    remote::signaling::SessionPermissions activePerms = hostGrantedPermissions_;
    if (controller_) {
        activePerms = controller_->remotePermissions();
    } else if (host_) {
        activePerms = host_->permissions();
    }

    return {
        {"state", std::string(SessionStateMachine::toString(stateMachine_.state()))},
        {"displayText", std::string(SessionStateMachine::toDisplayText(stateMachine_.state()))},
        {"reason", stateMachine_.reason()},
        {"role", std::string(SessionStateMachine::roleToString(role_))},
        {"sessionId", activeSessionId_},
        {"remotePeerId", remotePeerId_},
        {"controlReady", controller_ ? controller_->controlReady()
                                     : (host_ ? host_->controlReady() : false)},
        {"remoteVideoAvailable", controller_ && controller_->remoteVideoAvailable()},
        {"frameWidth", videoSink_.frameWidth()},
        {"frameHeight", videoSink_.frameHeight()},
        {"stretchToFill", videoSink_.stretchToFill()},
        {"smoothScaling", videoSink_.smoothScaling()},
        {"displays", capturePipeline_.displaysJson()},
        {"selectedDisplay", controller_ ? controller_->remoteSelectedDisplay()
                                        : capturePipeline_.selectedDisplay()},
        {"remoteDisplayCount", controller_ ? controller_->remoteDisplayCount()
                                           : static_cast<int>(capturePipeline_.displays().size())},
        {"qualityOptions", remote::media::CaptureQualityCatalog::toJsonArray()},
        {"qualityPreset", activeQuality},
        {"permissions", activePerms.toJson()},
        {"audioMode", audioPipeline_.sourceMode()},
        {"remoteAudioMuted", audioPipeline_.remoteMuted()},
        {"audioCapabilities", {
            {"microphone", caps.microphoneAvailable},
            {"speaker", caps.speakerAvailable},
            {"opus", caps.opusAvailable},
            {"hwH264", caps.hardwareH264Available}
        }},
        {"chatMessages", std::move(chatArr)}
    };
}

nlohmann::json SessionManager::statsSnapshotJson() const
{
    if (controller_) return controller_->statsJson();
    if (host_) return host_->statsJson();
    return lastStats_;
}

void SessionManager::onSignalingMessage(const nlohmann::json &message)
{
    const std::string type = message.value("type", std::string{});
    const std::string fromId = message.value("fromUserId", std::string{});

    // Fallback when a legacy v1 server rejects "session.invite" with unsupported_message
    if (type == "error") {
        const std::string code = message.value("code", std::string{});
        const std::string detail = message.value("detail", code);
        if (code == "unsupported_message"
            && stateMachine_.state() == SessionState::Inviting
            && !remotePeerId_.empty()) {
            logger_.warn("Signaling", "远端信令服务器为 v1 协议，自动启用兼容直连");
            loop_.cancelTimer(inviteTimer_);
            inviteTimer_ = 0;
            legacyV1Mode_ = true;
            stateMachine_.apply(SessionEvent::InviteAccepted, "兼容 v1 信令协商中");
            remote::signaling::SessionPermissions perms;
            startControllerSession({}, remotePeerId_, perms, settings_.iceConfig());
            return;
        }

        if ((code == "peer_offline" || code == "peer_busy" || code == "invite_expired")
            && stateMachine_.state() != SessionState::Connected) {
            logger_.warn("Signaling", "连接请求未能建立", detail);
            disconnectSession(detail, false);
        }
        return;
    }

    if (type == "session.invite") {
        if (!SessionStateMachine::isTerminalOrIdle(stateMachine_.state())) {
            presence_.client().sendMessage(remote::signaling::msg::makeReject(
                fromId, message.value("inviteId", std::string{}), "peer_busy"));
            return;
        }
        if (stateMachine_.state() == SessionState::Closed) {
            stateMachine_.apply(SessionEvent::Reset);
        }

        // Pre-warm native WebRTC factory & DXGI display list immediately so
        // first-time incoming connections experience zero cold-start frame delay.
        initializeRuntime();

        const std::string inviteId = message.value("inviteId", std::string{});
        const std::string ctrlName = message.value("controllerName", fromId);
        const std::string accessKey = message.value("accessKey", std::string{});
        if (!ctrlName.empty() && ctrlName != fromId) {
            settings_.learnPeerDeviceName(fromId, ctrlName);
        }
        remote::signaling::SessionPermissions req = hostGrantedPermissions_;
        if (message.contains("permissions")) {
            const auto p =
                remote::signaling::SessionPermissions::fromJson(message["permissions"]);
            req.screen = p.screen;
            req.input = p.input;
            req.clipboard = p.clipboard;
            req.file = p.file;
        }

        remotePeerId_ = fromId;
        activeInviteId_ = inviteId;
        role_ = SessionRole::Host;
        legacyV1Mode_ = false;
        stateMachine_.apply(SessionEvent::ReceiveInvite, ctrlName + " 请求远程控制此电脑");
        consent_.requestConsent(inviteId, fromId, ctrlName, req, accessKey);
        return;
    }

    if (type == "session.accepted") {
        loop_.cancelTimer(inviteTimer_);
        inviteTimer_ = 0;
        const std::string sid = message.value("sessionId", std::string{});
        const std::string peer = message.value("peerId", remotePeerId_);
        const auto perms = message.contains("permissions")
            ? remote::signaling::SessionPermissions::fromJson(message["permissions"])
            : hostGrantedPermissions_;

        activeSessionId_ = sid;
        remotePeerId_ = peer;
        const auto effectiveIce = resolveEffectiveIceConfig(message);

        if (role_ == SessionRole::Controller
            && stateMachine_.state() == SessionState::Inviting) {
            stateMachine_.apply(SessionEvent::InviteAccepted, "对方已同意，正在建立加密媒体流");
            if (!startControllerSession(sid, peer, perms, effectiveIce)) {
                disconnectSession("启动主控端媒体引擎失败", true);
            }
        } else if (role_ == SessionRole::Host) {
            if (stateMachine_.state() == SessionState::AwaitingConsent) {
                stateMachine_.apply(SessionEvent::ConsentGranted, "已授权连接，正在建立媒体流");
            }
            if (!startHostSession(sid, peer, perms, effectiveIce)) {
                disconnectSession("启动被控端媒体引擎失败", true);
            }
        }
        return;
    }

    if (type == "session.reject") {
        const std::string reason = message.value("reason", std::string("对方拒绝了连接请求"));
        loop_.cancelTimer(inviteTimer_);
        inviteTimer_ = 0;
        if (stateMachine_.state() == SessionState::Inviting) {
            stateMachine_.apply(SessionEvent::InviteRejected, reason);
            teardownActivePeer();
            stateMachine_.apply(SessionEvent::Reset, reason);
            pushSessionState();
        }
        return;
    }

    if (type == "session.end" || type == "hangup") {
        const std::string sid = message.value("sessionId", std::string{});
        if (!activeSessionId_.empty() && !sid.empty() && sid != activeSessionId_) {
            return;
        }
        const std::string reason = message.value("reason", std::string{});
        const bool p2pControlHealthy =
            stateMachine_.state() == SessionState::Connected
            && ((controller_ && controller_->controlReady())
                || (host_ && host_->controlReady()));

        // Do not tear down a healthy live P2P WebRTC session if only the peer's
        // TCP signaling socket experienced a transient reset ("peer_disconnected").
        if (reason == "peer_disconnected" && p2pControlHealthy) {
            logger_.info("Signaling", "对端信令短时重连，保持直连媒体会话不断开", remotePeerId_);
            loop_.cancelTimer(peerDropCheckTimer_);
            peerDropCheckTimer_ = loop_.postDelayed(6'000, [this]() {
                peerDropCheckTimer_ = 0;
                const bool stillHealthy =
                    stateMachine_.state() == SessionState::Connected
                    && ((controller_ && controller_->controlReady())
                        || (host_ && host_->controlReady()));
                if (!stillHealthy && !SessionStateMachine::isTerminalOrIdle(stateMachine_.state())) {
                    disconnectSession("远端连接已断开", false);
                }
            });
            return;
        }
        disconnectSession("对方已结束远程会话", false);
        return;
    }

    // WebRTC SDP Offer / Answer (v2 + legacy v1)
    if (type == "webrtc.offer" || type == "offer") {
        const std::string sdp = message.value("sdp", std::string{});
        const std::string sid = message.value("sessionId", std::string{});

        // Legacy v1 incoming offer when idle -> request consent or auto-accept
        if (type == "offer" && SessionStateMachine::isTerminalOrIdle(stateMachine_.state())) {
            if (!initializeRuntime()) return;
            if (stateMachine_.state() == SessionState::Closed) {
                stateMachine_.apply(SessionEvent::Reset);
            }
            legacyV1Mode_ = true;
            role_ = SessionRole::Host;
            remotePeerId_ = fromId;
            pendingLegacyOfferSdp_ = sdp;
            const std::string invId = remote::core::generateUuid();
            activeInviteId_ = invId;
            stateMachine_.apply(SessionEvent::ReceiveInvite, fromId + " 请求远程连接");
            consent_.requestConsent(invId, fromId, fromId, hostGrantedPermissions_);
            return;
        }

        if (!activeSessionId_.empty() && !sid.empty() && sid != activeSessionId_) {
            return;
        }
        if (controller_) {
            controller_->handleRemoteSdp("offer", sdp);
        } else if (host_) {
            host_->handleRemoteSdp("offer", sdp);
        } else if (!SessionStateMachine::isTerminalOrIdle(stateMachine_.state())
                   && earlySdps_.size() < 8) {
            // Buffer early offer arriving before local session.accepted / HostSession startup completes
            earlySdps_.push_back({sid, "offer", sdp});
            logger_.info("Signaling", "已缓存提前到达的 SDP Offer，等待本地会话就绪");
        }
        return;
    }

    if (type == "webrtc.answer" || type == "answer") {
        const std::string sdp = message.value("sdp", std::string{});
        const std::string sid = message.value("sessionId", std::string{});
        if (!activeSessionId_.empty() && !sid.empty() && sid != activeSessionId_) {
            return;
        }
        if (controller_) {
            controller_->handleRemoteSdp("answer", sdp);
        } else if (host_) {
            host_->handleRemoteSdp("answer", sdp);
        } else if (!SessionStateMachine::isTerminalOrIdle(stateMachine_.state())
                   && earlySdps_.size() < 8) {
            earlySdps_.push_back({sid, "answer", sdp});
        }
        return;
    }

    if (type == "webrtc.ice" || type == "ice-candidate") {
        const std::string sid = message.value("sessionId", std::string{});
        if (!activeSessionId_.empty() && !sid.empty() && sid != activeSessionId_) {
            return;
        }
        const std::string mid =
            message.contains("mid") ? message.value("mid", std::string{})
                                    : message.value("sdpMid", std::string{});
        const int mline =
            message.contains("mlineIndex") ? message.value("mlineIndex", 0)
                                           : message.value("sdpMLineIndex", 0);
        const std::string cand = message.value("candidate", std::string{});
        if (controller_) {
            controller_->handleRemoteIce(mid, mline, cand);
        } else if (host_) {
            host_->handleRemoteIce(mid, mline, cand);
        } else if (!SessionStateMachine::isTerminalOrIdle(stateMachine_.state())
                   && earlyIces_.size() < 64) {
            earlyIces_.push_back({sid, mid, mline, cand});
        }
    }
}

void SessionManager::onConsentDecision(
    bool approved,
    const std::string &inviteId,
    const std::string &callerId,
    const remote::signaling::SessionPermissions &granted,
    const std::string &rejectReason)
{
    if (!approved) {
        if (!legacyV1Mode_) {
            presence_.client().sendMessage(
                remote::signaling::msg::makeReject(callerId, inviteId, rejectReason));
        } else {
            presence_.client().sendMessage({
                {"type", "hangup"},
                {"toUserId", callerId},
                {"reason", rejectReason}
            });
        }
        stateMachine_.apply(SessionEvent::ConsentDenied, "已拒绝远程连接");
        teardownActivePeer();
        stateMachine_.apply(SessionEvent::Reset, "就绪");
        pushSessionState();
        return;
    }

    hostGrantedPermissions_ = granted;
    settings_.recordRecentPeer(callerId);

    if (legacyV1Mode_) {
        stateMachine_.apply(SessionEvent::ConsentGranted, "已授权连接");
        if (startHostSession({}, callerId, granted, settings_.iceConfig())
            && host_ && !pendingLegacyOfferSdp_.empty()) {
            const std::string sdp = std::move(pendingLegacyOfferSdp_);
            pendingLegacyOfferSdp_.clear();
            host_->handleRemoteSdp("offer", sdp);
        }
        return;
    }

    stateMachine_.apply(SessionEvent::ConsentGranted, "已授权，正在通知主控端");
    presence_.client().sendMessage(
        remote::signaling::msg::makeAccept(callerId, inviteId, granted));
}

remote::rtc::IceServerConfig SessionManager::resolveEffectiveIceConfig(
    const nlohmann::json &acceptedMessage) const
{
    auto cfg = settings_.iceConfig();
    if (!acceptedMessage.contains("iceServers") || !acceptedMessage["iceServers"].is_array()) {
        return cfg;
    }

    for (const auto &entry : acceptedMessage["iceServers"]) {
        if (!entry.is_object()) continue;
        std::string url;
        if (entry.contains("urls")) {
            if (entry["urls"].is_string()) {
                url = entry["urls"].get<std::string>();
            } else if (entry["urls"].is_array() && !entry["urls"].empty()
                       && entry["urls"][0].is_string()) {
                url = entry["urls"][0].get<std::string>();
            }
        }
        if (url.empty()) continue;

        if ((url.rfind("stun:", 0) == 0 || url.rfind("stuns:", 0) == 0)
            && (cfg.stunUrl.empty() || cfg.stunUrl == "stun:stun.l.google.com:19302")) {
            cfg.stunUrl = url;
        } else if ((url.rfind("turn:", 0) == 0 || url.rfind("turns:", 0) == 0)
                   && (cfg.turnUrl.empty() || cfg.turnUsername.empty() || cfg.turnPassword.empty())) {
            cfg.turnUrl = url;
            cfg.turnUsername = entry.value("username", std::string{});
            cfg.turnPassword = entry.value("credential", std::string{});
        }
    }
    return cfg;
}

bool SessionManager::startControllerSession(
    const std::string &sessionId,
    const std::string &peerId,
    const remote::signaling::SessionPermissions & /*permissions*/,
    const remote::rtc::IceServerConfig &iceConfig)
{
    if (!initializeRuntime()) return false;
    controller_ = std::make_unique<ControllerSession>(
        loop_, logger_, factory_, videoSink_, audioPipeline_,
        sessionId, peerId, iceConfig, makeChildCallbacks());
    if (!controller_->start()) {
        controller_.reset();
        return false;
    }
    armNegotiateTimeout();
    flushEarlySignaling(sessionId);
    pushSessionState();
    return true;
}

bool SessionManager::startHostSession(
    const std::string &sessionId,
    const std::string &peerId,
    const remote::signaling::SessionPermissions &permissions,
    const remote::rtc::IceServerConfig &iceConfig)
{
    if (!initializeRuntime()) return false;
    if (host_) return true;
    host_ = std::make_unique<HostSession>(
        loop_, logger_, factory_, capturePipeline_, audioPipeline_,
        sessionId, peerId, permissions, iceConfig,
        makeChildCallbacks());
    if (!host_->start()) {
        host_.reset();
        return false;
    }
    armNegotiateTimeout();
    flushEarlySignaling(sessionId);
    pushSessionState();
    return true;
}

SessionCallbacks SessionManager::makeChildCallbacks()
{
    SessionCallbacks cbs;
    cbs.onLocalSdp = [this](const std::string &kind, const std::string &sdp) {
        sendSignalingSdp(kind, sdp);
    };
    cbs.onLocalIce = [this](const std::string &mid, int mline, const std::string &cand) {
        sendSignalingIce(mid, mline, cand);
    };
    cbs.onConnectionState = [this](libwebrtc::RTCPeerConnectionState st) {
        handlePeerConnectionState(st);
    };
    cbs.onIceState = [this](libwebrtc::RTCIceConnectionState st) {
        handleIceState(st);
    };
    cbs.onError = [this](const std::string &err) {
        logger_.error("RTC", "媒体协商错误", err);
    };
    cbs.onStateUpdated = [this]() {
        pushSessionState();
    };
    cbs.onStatsUpdated = [this](const nlohmann::json &stats) {
        lastStats_ = stats;
        if (onEventPush_) {
            onEventPush_("event.stats.updated", stats);
        }
    };
    cbs.onFileProgress = [this](const nlohmann::json &ev) {
        if (onEventPush_) {
            onEventPush_("event.file.progress", ev);
        }
    };
    cbs.onChatMessage = [this](const nlohmann::json &entry) {
        appendChatEntry(entry);
    };
    cbs.onRemoteBye = [this](const std::string &reason) {
        disconnectSession(reason.empty() ? "对方已结束远程会话" : reason, false);
    };
    return cbs;
}

void SessionManager::handleIceState(libwebrtc::RTCIceConnectionState state)
{
    if (state == libwebrtc::RTCIceConnectionStateConnected
        || state == libwebrtc::RTCIceConnectionStateCompleted) {
        loop_.cancelTimer(negotiateTimer_);
        negotiateTimer_ = 0;
        loop_.cancelTimer(reconnectTimer_);
        reconnectTimer_ = 0;
        if (stateMachine_.state() == SessionState::Negotiating) {
            stateMachine_.apply(SessionEvent::TransportConnected, "远控媒体通道已建立");
        } else if (stateMachine_.state() == SessionState::Reconnecting) {
            stateMachine_.apply(SessionEvent::IceRestored, "网络已恢复连接");
        }
    } else if (state == libwebrtc::RTCIceConnectionStateDisconnected) {
        if (stateMachine_.state() == SessionState::Connected) {
            stateMachine_.apply(SessionEvent::IceDisconnected, "网络波动，正在尝试无感重连...");
            if (controller_) {
                controller_->triggerIceRestart();
            }
            loop_.cancelTimer(reconnectTimer_);
            reconnectTimer_ = loop_.postDelayed(15'000, [this]() {
                reconnectTimer_ = 0;
                if (stateMachine_.state() == SessionState::Reconnecting) {
                    disconnectSession("网络中断超过 15 秒，会话已结束", true);
                }
            });
        }
    } else if (state == libwebrtc::RTCIceConnectionStateFailed) {
        disconnectSession("ICE 传输协商失败，请检查防火墙或 TURN 配置", true);
    }
}

void SessionManager::handlePeerConnectionState(libwebrtc::RTCPeerConnectionState state)
{
    if (state == libwebrtc::RTCPeerConnectionStateConnected) {
        loop_.cancelTimer(negotiateTimer_);
        negotiateTimer_ = 0;
        if (stateMachine_.state() == SessionState::Negotiating) {
            stateMachine_.apply(SessionEvent::TransportConnected, "远控连接已就绪");
        }
    } else if (state == libwebrtc::RTCPeerConnectionStateFailed) {
        disconnectSession("对等传输连接失败", true);
    } else if (state == libwebrtc::RTCPeerConnectionStateClosed) {
        if (!SessionStateMachine::isTerminalOrIdle(stateMachine_.state())) {
            disconnectSession("远端连接已关闭", false);
        }
    }
}

void SessionManager::sendSignalingSdp(const std::string &kind, const std::string &sdp)
{
    if (remotePeerId_.empty() || !presence_.client().connected()) return;
    if (legacyV1Mode_) {
        presence_.client().sendMessage({
            {"type", kind == "offer" ? "offer" : "answer"},
            {"toUserId", remotePeerId_},
            {"sdp", sdp}
        });
    } else {
        presence_.client().sendMessage(remote::signaling::msg::makeSdp(
            kind == "offer" ? "webrtc.offer" : "webrtc.answer",
            remotePeerId_,
            activeSessionId_,
            sdp));
    }
}

void SessionManager::sendSignalingIce(
    const std::string &mid, int mlineIndex, const std::string &candidate)
{
    if (remotePeerId_.empty() || !presence_.client().connected()) return;
    if (legacyV1Mode_) {
        presence_.client().sendMessage({
            {"type", "ice-candidate"},
            {"toUserId", remotePeerId_},
            {"sdpMid", mid},
            {"sdpMLineIndex", mlineIndex},
            {"candidate", candidate}
        });
    } else {
        presence_.client().sendMessage(remote::signaling::msg::makeIce(
            remotePeerId_, activeSessionId_, mid, mlineIndex, candidate));
    }
}

void SessionManager::flushEarlySignaling(const std::string &sessionId)
{
    auto sdps = std::exchange(earlySdps_, {});
    for (const auto &item : sdps) {
        if (!sessionId.empty() && !item.sessionId.empty() && item.sessionId != sessionId) {
            continue;
        }
        if (controller_) controller_->handleRemoteSdp(item.kind, item.sdp);
        if (host_) host_->handleRemoteSdp(item.kind, item.sdp);
    }

    auto ices = std::exchange(earlyIces_, {});
    for (const auto &item : ices) {
        if (!sessionId.empty() && !item.sessionId.empty() && item.sessionId != sessionId) {
            continue;
        }
        if (controller_) controller_->handleRemoteIce(item.mid, item.mlineIndex, item.candidate);
        if (host_) host_->handleRemoteIce(item.mid, item.mlineIndex, item.candidate);
    }
}

void SessionManager::armNegotiateTimeout()
{
    loop_.cancelTimer(negotiateTimer_);
    negotiateTimer_ = loop_.postDelayed(25'000, [this]() {
        negotiateTimer_ = 0;
        if (stateMachine_.state() == SessionState::Negotiating) {
            logger_.error("RTC", "媒体流协商超时 (25s)，自动重置会话");
            disconnectSession("建立加密媒体流超时，请检查网络或重试", true);
        }
    });
}

void SessionManager::teardownActivePeer()
{
    loop_.cancelTimer(negotiateTimer_);
    negotiateTimer_ = 0;
    earlySdps_.clear();
    earlyIces_.clear();
    if (controller_) {
        controller_->stop();
        controller_.reset();
    }
    if (host_) {
        host_->stop();
        host_.reset();
    }
    role_ = SessionRole::None;
    activeSessionId_.clear();
    activeInviteId_.clear();
    remotePeerId_.clear();
    pendingLegacyOfferSdp_.clear();
    legacyV1Mode_ = false;
    lastStats_ = nlohmann::json::object();
}

void SessionManager::pushSessionState()
{
    if (onEventPush_) {
        onEventPush_("event.session.stateChanged", snapshotJson());
    }
}

void SessionManager::appendChatEntry(const nlohmann::json &entry)
{
    chatHistory_.push_back(entry);
    while (chatHistory_.size() > 100) {
        chatHistory_.pop_front();
    }
    if (onEventPush_) {
        onEventPush_("event.chat.message", entry);
    }
}

} // namespace remote::session
