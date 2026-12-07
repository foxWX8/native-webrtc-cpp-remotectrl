#pragma once

#include "rtc_audio_device.h"
#include "rtc_audio_source.h"
#include "rtc_audio_track.h"
#include "rtc_media_track.h"
#include "rtc_peerconnection.h"
#include "rtc_peerconnection_factory.h"

#include <memory>
#include <string>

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

    bool setSourceMode(const std::string &mode); // "off", "microphone", "system"
    const std::string &sourceMode() const noexcept { return sourceMode_; }
    bool remoteMuted() const noexcept { return remoteMuted_; }
    void setRemoteMuted(bool muted);

    void attachToPeer(
        const libwebrtc::scoped_refptr<libwebrtc::RTCPeerConnectionFactory> &factory,
        const libwebrtc::scoped_refptr<libwebrtc::RTCPeerConnection> &pc);
    void attachRemoteAudioTrack(
        const libwebrtc::scoped_refptr<libwebrtc::RTCMediaTrack> &track);
    void detachAll();

    bool remoteAudioActive() const noexcept { return remoteTrack_ != nullptr; }
    bool loopbackRunning() const noexcept { return loopbackRunning_; }

private:
    MediaCapabilities caps_{};
    std::string sourceMode_ = "off";
    bool remoteMuted_ = false;
    bool loopbackRunning_ = false;

    libwebrtc::scoped_refptr<libwebrtc::RTCAudioSource> micSource_;
    libwebrtc::scoped_refptr<libwebrtc::RTCAudioTrack> micTrack_;
    libwebrtc::scoped_refptr<libwebrtc::RTCRtpSender> micSender_;

    libwebrtc::scoped_refptr<libwebrtc::RTCAudioSource> sysSource_;
    libwebrtc::scoped_refptr<libwebrtc::RTCAudioTrack> sysTrack_;
    libwebrtc::scoped_refptr<libwebrtc::RTCRtpSender> sysSender_;
    std::unique_ptr<WasapiLoopbackCapture> loopback_;

    libwebrtc::scoped_refptr<libwebrtc::RTCAudioTrack> remoteTrack_;
};

} // namespace remote::media
