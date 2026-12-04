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
    config.local_audio_bandwidth = 128;
    config.ice_candidate_pool_size = 2;

    int idx = 0;
    if (iceConfig_.stunUrl.rfind("stun:", 0) == 0
        || iceConfig_.stunUrl.rfind("stuns:", 0) == 0) {
        config.ice_servers[idx++].uri = libwebrtc::string(iceConfig_.stunUrl);
    }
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

    negotiationEnabled_ = true;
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

                    if (!isOffer) return;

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
                                        if (callbacks_.onLocalSdp) {
                                            callbacks_.onLocalSdp("answer", localAns);
                                        }
                                    });
                                },
                                [this, alive, gen](const char *err) {
                                    const std::string msg =
                                        err ? err : "SetLocalDescription(answer) failed";
                                    loop_.post([this, alive, gen, msg]() {
                                        if (alive->load() && gen == generation_
                                            && callbacks_.onNegotiationError) {
                                            callbacks_.onNegotiationError(msg);
                                        }
                                    });
                                });
                        },
                        [this, alive, gen](const char *err) {
                            const std::string msg =
                                err ? err : "CreateAnswer failed";
                            loop_.post([this, alive, gen, msg]() {
                                if (alive->load() && gen == generation_
                                    && callbacks_.onNegotiationError) {
                                    callbacks_.onNegotiationError(msg);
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
                    if (alive->load() && gen == generation_
                        && callbacks_.onNegotiationError) {
                        callbacks_.onNegotiationError(msg);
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
    if (!pc_ || !factory_ || !mimeType) return;
    const auto caps = factory_->GetRtpSenderCapabilities(mediaType);
    if (!caps) return;
    const auto codecs = caps->codecs();
    std::vector<libwebrtc::scoped_refptr<libwebrtc::RTCRtpCodecCapability>> ordered;
    for (size_t i = 0; i < codecs.size(); ++i) {
        if (codecs[i] && equalsIgnoreCase(codecs[i]->mime_type().std_string(), mimeType)) {
            ordered.push_back(codecs[i]);
        }
    }
    if (ordered.empty()) return;
    for (size_t i = 0; i < codecs.size(); ++i) {
        if (!codecs[i] || !equalsIgnoreCase(codecs[i]->mime_type().std_string(), mimeType)) {
            ordered.push_back(codecs[i]);
        }
    }
    const libwebrtc::vector<
        libwebrtc::scoped_refptr<libwebrtc::RTCRtpCodecCapability>> prefs(ordered);
    const auto transceivers = pc_->transceivers();
    for (size_t i = 0; i < transceivers.size(); ++i) {
        if (transceivers[i] && transceivers[i]->media_type() == mediaType) {
            transceivers[i]->SetCodecPreferences(prefs);
        }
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
        if (alive->load() && negotiationEnabled_) {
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
