#pragma once

#include "core/EventLoop.h"

#include "libwebrtc.h"
#include "rtc_data_channel.h"
#include "rtc_ice_candidate.h"
#include "rtc_media_track.h"
#include "rtc_peerconnection.h"
#include "rtc_peerconnection_factory.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace remote::rtc {

struct IceServerConfig
{
    std::string stunUrl = "stun:stun.l.google.com:19302";
    std::string turnUrl;
    std::string turnUsername;
    std::string turnPassword;
};

struct PeerSessionCallbacks
{
    std::function<void(const std::string &type, const std::string &sdp)> onLocalSdp;
    std::function<void(const std::string &mid, int mlineIndex, const std::string &candidate)> onLocalIce;
    std::function<void(libwebrtc::RTCPeerConnectionState state)> onConnectionState;
    std::function<void(libwebrtc::RTCIceConnectionState state)> onIceState;
    std::function<void(libwebrtc::scoped_refptr<libwebrtc::RTCMediaTrack> track)> onRemoteTrack;
    std::function<void(libwebrtc::scoped_refptr<libwebrtc::RTCMediaTrack> track)> onRemoteTrackRemoved;
    std::function<void(libwebrtc::scoped_refptr<libwebrtc::RTCDataChannel> channel)> onDataChannel;
    std::function<void(const std::string &error)> onNegotiationError;
};

// Encapsulates a single RTCPeerConnection with W3C Perfect Negotiation
// (polite = Host, impolite = Controller) and automatic ICE restart support.
class PeerSession final : private libwebrtc::RTCPeerConnectionObserver
{
public:
    PeerSession(
        remote::core::EventLoop &loop,
        libwebrtc::scoped_refptr<libwebrtc::RTCPeerConnectionFactory> factory,
        bool polite,
        const IceServerConfig &iceConfig,
        PeerSessionCallbacks callbacks);
    ~PeerSession() override;

    PeerSession(const PeerSession &) = delete;
    PeerSession &operator=(const PeerSession &) = delete;

    bool initialize();
    void close();

    bool isOpen() const noexcept { return pc_ != nullptr; }
    const libwebrtc::scoped_refptr<libwebrtc::RTCPeerConnection> &pc() const noexcept
    {
        return pc_;
    }

    void startNegotiation();
    void triggerIceRestart();
    void handleRemoteSdp(const std::string &type, const std::string &sdp);
    void handleRemoteIce(
        const std::string &mid, int mlineIndex, const std::string &candidate);
    void preferCodec(libwebrtc::RTCMediaType mediaType, const char *mimeType);
    void preferCodecs(
        libwebrtc::RTCMediaType mediaType,
        const std::vector<std::string> &orderedMimeTypes);

private:
    void makeOffer(bool iceRestart);
    void flushPendingCandidates();

    // libwebrtc::RTCPeerConnectionObserver
    void OnSignalingState(libwebrtc::RTCSignalingState state) override;
    void OnPeerConnectionState(libwebrtc::RTCPeerConnectionState state) override;
    void OnIceGatheringState(libwebrtc::RTCIceGatheringState) override {}
    void OnIceConnectionState(libwebrtc::RTCIceConnectionState state) override;
    void OnIceCandidate(
        libwebrtc::scoped_refptr<libwebrtc::RTCIceCandidate> candidate) override;
    void OnAddStream(libwebrtc::scoped_refptr<libwebrtc::RTCMediaStream>) override {}
    void OnRemoveStream(libwebrtc::scoped_refptr<libwebrtc::RTCMediaStream>) override {}
    void OnDataChannel(
        libwebrtc::scoped_refptr<libwebrtc::RTCDataChannel> dataChannel) override;
    void OnRenegotiationNeeded() override;
    void OnTrack(
        libwebrtc::scoped_refptr<libwebrtc::RTCRtpTransceiver> transceiver) override;
    void OnAddTrack(
        libwebrtc::vector<libwebrtc::scoped_refptr<libwebrtc::RTCMediaStream>>,
        libwebrtc::scoped_refptr<libwebrtc::RTCRtpReceiver> receiver) override;
    void OnRemoveTrack(
        libwebrtc::scoped_refptr<libwebrtc::RTCRtpReceiver> receiver) override;

    struct PendingIce
    {
        std::string mid;
        int mlineIndex = 0;
        std::string candidate;
    };

    remote::core::EventLoop &loop_;
    libwebrtc::scoped_refptr<libwebrtc::RTCPeerConnectionFactory> factory_;
    libwebrtc::scoped_refptr<libwebrtc::RTCPeerConnection> pc_;
    bool polite_ = false;
    IceServerConfig iceConfig_;
    PeerSessionCallbacks callbacks_;

    std::shared_ptr<std::atomic_bool> alive_ =
        std::make_shared<std::atomic_bool>(true);
    uint64_t generation_ = 0;

    bool negotiationEnabled_ = false;
    bool makingOffer_ = false;
    bool applyingRemoteSdp_ = false;
    bool ignoreOffer_ = false;
    bool remoteDescriptionSet_ = false;
    libwebrtc::RTCSignalingState signalingState_ =
        libwebrtc::RTCSignalingStateStable;
    std::vector<PendingIce> pendingCandidates_;
};

} // namespace remote::rtc
