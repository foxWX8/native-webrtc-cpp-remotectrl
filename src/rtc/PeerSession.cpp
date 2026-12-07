#include "PeerSession.h"
#include "core/Types.h"

#include <utility>

namespace remote::rtc {
namespace {

bool equalsIgnoreCase(const std::string &a, const char *b)
{
    return remote::core::toLowerAscii(a) == remote::core::toLowerAscii(b);
}

} // namespace

PeerSession::PeerSession(
    remote::core::EventLoop &loop,
    libwebrtc::scoped_refptr<libwebrtc::RTCPeerConnectionFactory> factory,
    bool polite,
    const IceServerConfig &iceConfig,
    PeerSessionCallbacks callbacks)
    : loop_(loop),
      factory_(std::move(factory)),
      polite_(polite),
      iceConfig_(iceConfig),
      callbacks_(std::move(callbacks))
{
}

PeerSession::~PeerSession()
{
    close();
}

bool PeerSession::initialize()
{
    if (pc_) return true;
    if (!factory_) return false;

    libwebrtc::RTCConfiguration config;
    config.sdp_semantics = libwebrtc::SdpSemantics::kUnifiedPlan;
    config.srtp_type = libwebrtc::MediaSecurityType::kDTLS_SRTP;
    config.offer_to_receive_audio = true;
    config.offer_to_receive_video = true;
    config.local_audio_bandwidth = 256;
    config.ice_candidate_pool_size = 2;

    int idx = 0;
    auto pushStun = [&](const std::string &raw) {
        const std::string u = remote::core::trim(raw);
        if (idx >= libwebrtc::kMaxIceServerSize) return;
        if (u.rfind("stun:", 0) != 0 && u.rfind("stuns:", 0) != 0) return;
        for (int i = 0; i < idx; ++i) {
            if (config.ice_servers[i].uri.std_string() == u) return;
        }
        config.ice_servers[idx++].uri = libwebrtc::string(u);
    };

    // Support comma-separated STUN URLs in user config
    size_t pos = 0;
    while (pos < iceConfig_.stunUrl.size()) {
        const size_t comma = iceConfig_.stunUrl.find(',', pos);
        if (comma == std::string::npos) {
            pushStun(iceConfig_.stunUrl.substr(pos));
            break;
        }
        pushStun(iceConfig_.stunUrl.substr(pos, comma - pos));
        pos = comma + 1;
    }

    // Add fast domestic backup STUN servers if slots remain (avoids Google STUN timeout in CN)
    pushStun("stun:stun.miwifi.com:3478");
    pushStun("stun:stun.qq.com:3478");

    if (!iceConfig_.turnUrl.empty()
        && (iceConfig_.turnUrl.rfind("turn:", 0) == 0
            || iceConfig_.turnUrl.rfind("turns:", 0) == 0)
        && !iceConfig_.turnUsername.empty()
        && !iceConfig_.turnPassword.empty()
        && idx < libwebrtc::kMaxIceServerSize) {
        auto &srv = config.ice_servers[idx++];
        srv.uri = libwebrtc::string(iceConfig_.turnUrl);
        srv.username = libwebrtc::string(iceConfig_.turnUsername);
        srv.password = libwebrtc::string(iceConfig_.turnPassword);
    }

    pc_ = factory_->Create(config, libwebrtc::RTCMediaConstraints::Create());
    if (!pc_) return false;
    pc_->RegisterRTCPeerConnectionObserver(this);
    return true;
}

void PeerSession::close()
{
    alive_->store(false);
    ++generation_;
    negotiationEnabled_ = false;
    makingOffer_ = false;
    applyingRemoteSdp_ = false;
    ignoreOffer_ = false;
    remoteDescriptionSet_ = false;
    pendingCandidates_.clear();

    if (pc_) {
        pc_->DeRegisterRTCPeerConnectionObserver();
        pc_->Close();
        pc_ = nullptr;
    }
}

void PeerSession::startNegotiation()
{
    negotiationEnabled_ = true;
    makeOffer(false);
}

void PeerSession::triggerIceRestart()
{
    if (!pc_) return;
    pc_->RestartIce();
    negotiationEnabled_ = true;
    makeOffer(true);
}

void PeerSession::makeOffer(bool iceRestart)
{
    if (!pc_ || makingOffer_) return;
    if (!iceRestart
        && (applyingRemoteSdp_
            || signalingState_ != libwebrtc::RTCSignalingStateStable)) {
        return;
    }

    makingOffer_ = true;
    const uint64_t gen = ++generation_;
    const auto alive = alive_;
    const auto pc = pc_;

    auto constraints = libwebrtc::RTCMediaConstraints::Create();
    if (iceRestart && constraints) {
        constraints->AddMandatoryConstraint(
            libwebrtc::string("IceRestart"), libwebrtc::string("true"));
    }

    pc->CreateOffer(
        [this, alive, gen, pc](
            const libwebrtc::string &sdp, const libwebrtc::string &type) {
            const std::string offerSdp = sdp.std_string();
            pc->SetLocalDescription(
                sdp, type,
                [this, alive, gen, offerSdp]() {
                    loop_.post([this, alive, gen, offerSdp]() {
                        if (!alive->load()) return;
                        makingOffer_ = false;
                        if (gen != generation_) return;
                        if (callbacks_.onLocalSdp) {
                            callbacks_.onLocalSdp("offer", offerSdp);
                        }
                    });
                },
                [this, alive, gen](const char *err) {
                    const std::string msg = err ? err : "SetLocalDescription failed";
                    loop_.post([this, alive, gen, msg]() {
                        if (!alive->load()) return;
                        makingOffer_ = false;
                        if (gen == generation_ && callbacks_.onNegotiationError) {
                            callbacks_.onNegotiationError(msg);
                        }
                    });
                });
        },
        [this, alive, gen](const char *err) {
            const std::string msg = err ? err : "CreateOffer failed";
            loop_.post([this, alive, gen, msg]() {
                if (!alive->load()) return;
                makingOffer_ = false;
                if (gen == generation_ && callbacks_.onNegotiationError) {
                    callbacks_.onNegotiationError(msg);
                }
            });
        },
        constraints);
}

void PeerSession::handleRemoteSdp(
    const std::string &type, const std::string &sdp)
{
    if (!pc_ || sdp.empty()) return;

    const bool isOffer = (type == "offer" || type == "webrtc.offer");
    const bool offerCollision =
        isOffer
        && (makingOffer_ || signalingState_ != libwebrtc::RTCSignalingStateStable);

    ignoreOffer_ = !polite_ && offerCollision;
    if (ignoreOffer_) {
        // Impolite controller ignores colliding offer; its own in-flight offer wins.
        return;
    }

    applyingRemoteSdp_ = true;
    remoteDescriptionSet_ = false;
    const uint64_t gen = ++generation_;
    const auto alive = alive_;
    const auto pc = pc_;
    const std::string sdpKind = isOffer ? "offer" : "answer";

    auto applyRemote = [this, alive, gen, pc, isOffer, sdp, sdpKind]() {
        pc->SetRemoteDescription(
            libwebrtc::string(sdp), libwebrtc::string(sdpKind),
            [this, alive, gen, pc, isOffer]() {
                loop_.post([this, alive, gen, pc, isOffer]() {
                    if (!alive->load() || gen != generation_) return;
                    remoteDescriptionSet_ = true;
                    flushPendingCandidates();

                    // Also check transceivers in case tracks arrived during SetRemoteDescription
                    const auto transceivers = pc->transceivers();
                    for (size_t i = 0; i < transceivers.size(); ++i) {
                        if (transceivers[i] && transceivers[i]->receiver()) {
                            auto tr = transceivers[i]->receiver()->track();
                            if (tr && callbacks_.onRemoteTrack) {
                                callbacks_.onRemoteTrack(tr);
                            }
                        }
                    }

                    if (!isOffer) {
                        applyingRemoteSdp_ = false;
                        negotiationEnabled_ = true;
                        return;
                    }

                    pc->CreateAnswer(
                        [this, alive, gen, pc](
                            const libwebrtc::string &ansSdp,
                            const libwebrtc::string &ansType) {
                            const std::string localAns = ansSdp.std_string();
                            pc->SetLocalDescription(
                                ansSdp, ansType,
                                [this, alive, gen, localAns]() {
                                    loop_.post([this, alive, gen, localAns]() {
                                        if (!alive->load() || gen != generation_) return;
                                        applyingRemoteSdp_ = false;
                                        negotiationEnabled_ = true;
                                        if (callbacks_.onLocalSdp) {
                                            callbacks_.onLocalSdp("answer", localAns);
                                        }
                                    });
                                },
                                [this, alive, gen](const char *err) {
                                    const std::string msg =
                                        err ? err : "SetLocalDescription(answer) failed";
                                    loop_.post([this, alive, gen, msg]() {
                                        if (alive->load() && gen == generation_) {
                                            applyingRemoteSdp_ = false;
                                            if (callbacks_.onNegotiationError) {
                                                callbacks_.onNegotiationError(msg);
                                            }
                                        }
                                    });
                                });
                        },
                        [this, alive, gen](const char *err) {
                            const std::string msg =
                                err ? err : "CreateAnswer failed";
                            loop_.post([this, alive, gen, msg]() {
                                if (alive->load() && gen == generation_) {
                                    applyingRemoteSdp_ = false;
                                    if (callbacks_.onNegotiationError) {
                                        callbacks_.onNegotiationError(msg);
                                    }
                                }
                            });
                        },
                        libwebrtc::RTCMediaConstraints::Create());
                });
            },
            [this, alive, gen](const char *err) {
                const std::string msg =
                    err ? err : "SetRemoteDescription failed";
                loop_.post([this, alive, gen, msg]() {
                    if (alive->load() && gen == generation_) {
                        applyingRemoteSdp_ = false;
                        if (callbacks_.onNegotiationError) {
                            callbacks_.onNegotiationError(msg);
                        }
                    }
                });
            });
    };

    // Polite peer rolls back local offer before applying colliding remote offer
    if (offerCollision
        && signalingState_ == libwebrtc::RTCSignalingStateHaveLocalOffer) {
        auto sharedApply = std::make_shared<std::function<void()>>(std::move(applyRemote));
        pc->SetLocalDescription(
            libwebrtc::string(""), libwebrtc::string("rollback"),
            [sharedApply]() { (*sharedApply)(); },
            [sharedApply](const char *) { (*sharedApply)(); });
    } else {
        applyRemote();
    }
}

void PeerSession::handleRemoteIce(
    const std::string &mid, int mlineIndex, const std::string &candidate)
{
    if (!pc_ || candidate.empty() || ignoreOffer_) return;
    if (!remoteDescriptionSet_) {
        pendingCandidates_.push_back({mid, mlineIndex, candidate});
        return;
    }
    pc_->AddCandidate(
        libwebrtc::string(mid), mlineIndex, libwebrtc::string(candidate));
}

void PeerSession::flushPendingCandidates()
{
    if (!pc_) return;
    auto batch = std::exchange(pendingCandidates_, {});
    for (const auto &c : batch) {
        pc_->AddCandidate(
            libwebrtc::string(c.mid), c.mlineIndex, libwebrtc::string(c.candidate));
    }
}

void PeerSession::preferCodec(
    libwebrtc::RTCMediaType mediaType, const char *mimeType)
{
    if (!mimeType) return;
    preferCodecs(mediaType, {mimeType});
}

void PeerSession::preferCodecs(
    libwebrtc::RTCMediaType mediaType,
    const std::vector<std::string> &orderedMimeTypes)
{
    if (!pc_ || !factory_ || orderedMimeTypes.empty()) return;

    auto buildOrdered = [&](const libwebrtc::scoped_refptr<libwebrtc::RTCRtpCapabilities> &caps) {
        std::vector<libwebrtc::scoped_refptr<libwebrtc::RTCRtpCodecCapability>> ordered;
        if (!caps) return ordered;
        const auto codecs = caps->codecs();
        std::vector<bool> picked(codecs.size(), false);
        for (const auto &targetMime : orderedMimeTypes) {
            for (size_t i = 0; i < codecs.size(); ++i) {
                if (!picked[i] && codecs[i]
                    && equalsIgnoreCase(codecs[i]->mime_type().std_string(), targetMime.c_str())) {
                    ordered.push_back(codecs[i]);
                    picked[i] = true;
                }
            }
        }
        if (ordered.empty()) return ordered;
        for (size_t i = 0; i < codecs.size(); ++i) {
            if (!picked[i] && codecs[i]) {
                ordered.push_back(codecs[i]);
            }
        }
        return ordered;
    };

    const auto senderOrdered = buildOrdered(factory_->GetRtpSenderCapabilities(mediaType));
    const auto recvOrdered = buildOrdered(factory_->GetRtpReceiverCapabilities(mediaType));
    const auto transceivers = pc_->transceivers();
    for (size_t i = 0; i < transceivers.size(); ++i) {
        if (!transceivers[i] || transceivers[i]->media_type() != mediaType) continue;
        const bool isRecvOnly =
            transceivers[i]->direction() == libwebrtc::RTCRtpTransceiverDirection::kRecvOnly;
        const auto &chosen = (isRecvOnly && !recvOrdered.empty()) ? recvOrdered : senderOrdered;
        if (chosen.empty()) continue;
        const libwebrtc::vector<
            libwebrtc::scoped_refptr<libwebrtc::RTCRtpCodecCapability>> prefs(chosen);
        transceivers[i]->SetCodecPreferences(prefs);
    }
}

void PeerSession::OnSignalingState(libwebrtc::RTCSignalingState state)
{
    const auto alive = alive_;
    loop_.post([this, alive, state]() {
        if (alive->load()) signalingState_ = state;
    });
}

void PeerSession::OnPeerConnectionState(libwebrtc::RTCPeerConnectionState state)
{
    const auto alive = alive_;
    loop_.post([this, alive, state]() {
        if (alive->load() && callbacks_.onConnectionState) {
            callbacks_.onConnectionState(state);
        }
    });
}

void PeerSession::OnIceConnectionState(libwebrtc::RTCIceConnectionState state)
{
    const auto alive = alive_;
    loop_.post([this, alive, state]() {
        if (alive->load() && callbacks_.onIceState) {
            callbacks_.onIceState(state);
        }
    });
}

void PeerSession::OnIceCandidate(
    libwebrtc::scoped_refptr<libwebrtc::RTCIceCandidate> candidate)
{
    if (!candidate) return;
    libwebrtc::string text;
    if (!candidate->ToString(text)) return;
    const std::string mid = candidate->sdp_mid().std_string();
    const int mline = candidate->sdp_mline_index();
    const std::string cand = text.std_string();
    const auto alive = alive_;
    loop_.post([this, alive, mid, mline, cand]() {
        if (alive->load() && callbacks_.onLocalIce) {
            callbacks_.onLocalIce(mid, mline, cand);
        }
    });
}

void PeerSession::OnDataChannel(
    libwebrtc::scoped_refptr<libwebrtc::RTCDataChannel> dataChannel)
{
    const auto alive = alive_;
    loop_.post([this, alive, dataChannel]() {
        if (alive->load() && callbacks_.onDataChannel) {
            callbacks_.onDataChannel(dataChannel);
        }
    });
}

void PeerSession::OnRenegotiationNeeded()
{
    const auto alive = alive_;
    loop_.post([this, alive]() {
        if (alive->load() && negotiationEnabled_ && !applyingRemoteSdp_
            && signalingState_ == libwebrtc::RTCSignalingStateStable) {
            makeOffer(false);
        }
    });
}

void PeerSession::OnTrack(
    libwebrtc::scoped_refptr<libwebrtc::RTCRtpTransceiver> transceiver)
{
    if (!transceiver || !transceiver->receiver()) return;
    const auto track = transceiver->receiver()->track();
    const auto alive = alive_;
    loop_.post([this, alive, track]() {
        if (alive->load() && track && callbacks_.onRemoteTrack) {
            callbacks_.onRemoteTrack(track);
        }
    });
}

void PeerSession::OnAddTrack(
    libwebrtc::vector<libwebrtc::scoped_refptr<libwebrtc::RTCMediaStream>>,
    libwebrtc::scoped_refptr<libwebrtc::RTCRtpReceiver> receiver)
{
    if (!receiver) return;
    const auto track = receiver->track();
    const auto alive = alive_;
    loop_.post([this, alive, track]() {
        if (alive->load() && track && callbacks_.onRemoteTrack) {
            callbacks_.onRemoteTrack(track);
        }
    });
}

void PeerSession::OnRemoveTrack(
    libwebrtc::scoped_refptr<libwebrtc::RTCRtpReceiver> receiver)
{
    const auto track = receiver ? receiver->track() : nullptr;
    const auto alive = alive_;
    loop_.post([this, alive, track]() {
        if (alive->load() && callbacks_.onRemoteTrackRemoved) {
            callbacks_.onRemoteTrackRemoved(track);
        }
    });
}

} // namespace remote::rtc
