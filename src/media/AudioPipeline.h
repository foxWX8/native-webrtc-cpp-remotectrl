#pragma once

#include "platform/WasapiAudioPlayout.h"
#include "rtc_audio_device.h"
#include "rtc_audio_source.h"
#include "rtc_audio_track.h"
#include "rtc_media_track.h"
#include "rtc_peerconnection.h"
#include "rtc_peerconnection_factory.h"

#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

class WasapiLoopbackCapture;

namespace remote::media {

struct MediaCapabilities
{
    bool microphoneAvailable = false;
    bool speakerAvailable = false;
    bool opusAvailable = false;
    bool hardwareH264Available = false;
    bool hardwareH265Available = false;
};

class AudioPipeline final
{
public:
    AudioPipeline();
    ~AudioPipeline();

    AudioPipeline(const AudioPipeline &) = delete;
    AudioPipeline &operator=(const AudioPipeline &) = delete;

    void detectCapabilities(
        const libwebrtc::scoped_refptr<libwebrtc::RTCPeerConnectionFactory> &factory);
    const MediaCapabilities &capabilities() const noexcept { return caps_; }

    using OutgoingAudioPacketCallback =
        std::function<void(std::vector<uint8_t> packet)>;

    void setOutgoingAudioPacketCallback(OutgoingAudioPacketCallback cb);
    void handleIncomingSystemAudio(const uint8_t *data, size_t size);

    bool setSourceMode(const std::string &mode); // "off", "microphone", "system", "both"
    const std::string &sourceMode() const noexcept { return sourceMode_; }
    bool remoteMuted() const noexcept { return remoteMuted_; }
    void setRemoteMuted(bool muted);

    void attachToPeer(
        const libwebrtc::scoped_refptr<libwebrtc::RTCPeerConnectionFactory> &factory,
        const libwebrtc::scoped_refptr<libwebrtc::RTCPeerConnection> &pc,
        bool isHost = false);
    bool applyLiveMode(
        const libwebrtc::scoped_refptr<libwebrtc::RTCPeerConnectionFactory> &factory,
        const libwebrtc::scoped_refptr<libwebrtc::RTCPeerConnection> &pc,
        const std::string &mode);
    void attachRemoteAudioTrack(
        const libwebrtc::scoped_refptr<libwebrtc::RTCMediaTrack> &track);
    void detachAll(
        const libwebrtc::scoped_refptr<libwebrtc::RTCPeerConnection> &pc = nullptr);

    bool remoteAudioActive() const noexcept { return !remoteTracks_.empty(); }
    bool loopbackRunning() const noexcept { return loopbackRunning_; }

private:
    void syncOutgoingTracks(
        const libwebrtc::scoped_refptr<libwebrtc::RTCPeerConnectionFactory> &factory,
        const libwebrtc::scoped_refptr<libwebrtc::RTCPeerConnection> &pc);

    MediaCapabilities caps_{};
    std::string sourceMode_ = "system";
    bool userExplicitMode_ = false;
    bool remoteMuted_ = false;
    bool loopbackRunning_ = false;

    libwebrtc::scoped_refptr<libwebrtc::RTCAudioSource> micSource_;
    libwebrtc::scoped_refptr<libwebrtc::RTCAudioTrack> micTrack_;
    libwebrtc::scoped_refptr<libwebrtc::RTCRtpSender> micSender_;

    std::unique_ptr<WasapiLoopbackCapture> loopback_;
    remote::platform::WasapiAudioPlayout playout_;
    std::mutex packetCbMutex_;
    OutgoingAudioPacketCallback onOutgoingPacket_;

    std::vector<libwebrtc::scoped_refptr<libwebrtc::RTCAudioTrack>> remoteTracks_;
};

} // namespace remote::media
