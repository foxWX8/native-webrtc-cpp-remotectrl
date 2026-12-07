#include "AudioPipeline.h"

#include "core/Types.h"
#include "platform/WasapiLoopbackCapture.h"

#include <mfapi.h>
#include <mftransform.h>

#include <vector>

namespace remote::media {
namespace {

bool checkHardwareEncoder(const GUID &subtype)
{
    if (FAILED(MFStartup(MF_VERSION, MFSTARTUP_LITE))) {
        return false;
    }
    MFT_REGISTER_TYPE_INFO outputType{MFMediaType_Video, subtype};
    IMFActivate **acts = nullptr;
    UINT32 count = 0;
    const HRESULT hr = MFTEnumEx(
        MFT_CATEGORY_VIDEO_ENCODER,
        MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER,
        nullptr, &outputType, &acts, &count);
    for (UINT32 i = 0; i < count; ++i) {
        if (acts[i]) acts[i]->Release();
    }
    CoTaskMemFree(acts);
    MFShutdown();
    return SUCCEEDED(hr) && count > 0;
}

bool eqIgnoreCase(const std::string &a, const char *b)
{
    return remote::core::toLowerAscii(a) == remote::core::toLowerAscii(b);
}

} // namespace

AudioPipeline::AudioPipeline() = default;

AudioPipeline::~AudioPipeline()
{
    detachAll();
}

void AudioPipeline::detectCapabilities(
    const libwebrtc::scoped_refptr<libwebrtc::RTCPeerConnectionFactory> &factory)
{
    caps_ = {};
    if (!factory) return;

    const auto dev = factory->GetAudioDevice();
    caps_.microphoneAvailable = dev && dev->RecordingDevices() > 0;
    caps_.speakerAvailable = dev && dev->PlayoutDevices() > 0;

    if (const auto aCaps =
            factory->GetRtpSenderCapabilities(libwebrtc::RTCMediaType::AUDIO)) {
        const auto codecs = aCaps->codecs();
        for (size_t i = 0; i < codecs.size(); ++i) {
            if (codecs[i]
                && eqIgnoreCase(codecs[i]->mime_type().std_string(), "audio/opus")) {
                caps_.opusAvailable = true;
                break;
            }
        }
    }

    bool h264Codec = false;
    bool h265Codec = false;
    if (const auto vCaps =
            factory->GetRtpSenderCapabilities(libwebrtc::RTCMediaType::VIDEO)) {
        const auto codecs = vCaps->codecs();
        for (size_t i = 0; i < codecs.size(); ++i) {
            if (!codecs[i]) continue;
            const std::string mime = codecs[i]->mime_type().std_string();
            if (eqIgnoreCase(mime, "video/H264")) {
                h264Codec = true;
            } else if (eqIgnoreCase(mime, "video/H265") || eqIgnoreCase(mime, "video/HEVC")) {
                h265Codec = true;
            }
        }
    }
    caps_.hardwareH264Available = h264Codec && checkHardwareEncoder(MFVideoFormat_H264);
    caps_.hardwareH265Available = h265Codec && checkHardwareEncoder(MFVideoFormat_HEVC);
}

bool AudioPipeline::setSourceMode(const std::string &mode)
{
    const std::string norm = remote::core::toLowerAscii(remote::core::trim(mode));
    if (norm != "off" && norm != "microphone" && norm != "system") {
        return false;
    }
    if (norm == "microphone" && !caps_.microphoneAvailable) return false;
    if (norm == "system" && !caps_.speakerAvailable) return false;
    sourceMode_ = norm;
    return true;
}

void AudioPipeline::setRemoteMuted(bool muted)
{
    remoteMuted_ = muted;
    if (remoteTrack_) {
        remoteTrack_->set_enabled(!remoteMuted_);
    }
}

void AudioPipeline::attachToPeer(
    const libwebrtc::scoped_refptr<libwebrtc::RTCPeerConnectionFactory> &factory,
    const libwebrtc::scoped_refptr<libwebrtc::RTCPeerConnection> &pc)
{
    if (!factory || !pc) return;

    if (sourceMode_ == "microphone" && caps_.microphoneAvailable && !micTrack_) {
        libwebrtc::RTCAudioOptions opts;
        opts.echo_cancellation = true;
        opts.auto_gain_control = true;
        opts.noise_suppression = true;
        opts.highpass_filter = true;
        micSource_ = factory->CreateAudioSource(
            libwebrtc::string("mic-src"),
            libwebrtc::RTCAudioSource::SourceType::kMicrophone, opts);
        if (micSource_) {
            micTrack_ = factory->CreateAudioTrack(
                micSource_, libwebrtc::string("mic-track"));
        }
        if (micTrack_) {
            micTrack_->set_enabled(true);
            const std::vector<libwebrtc::string> sids{libwebrtc::string("audio")};
            micSender_ = pc->AddTrack(
                micTrack_, libwebrtc::vector<libwebrtc::string>(sids));
        }
    } else if (sourceMode_ == "system" && caps_.speakerAvailable && !sysTrack_) {
        libwebrtc::RTCAudioOptions opts;
        opts.echo_cancellation = false;
        opts.auto_gain_control = false;
        opts.noise_suppression = false;
        opts.highpass_filter = false;
        sysSource_ = factory->CreateAudioSource(
            libwebrtc::string("sys-src"),
            libwebrtc::RTCAudioSource::SourceType::kCustom, opts);
        if (sysSource_) {
            sysTrack_ = factory->CreateAudioTrack(
                sysSource_, libwebrtc::string("sys-track"));
        }
        if (sysTrack_) {
            sysTrack_->set_enabled(true);
            const std::vector<libwebrtc::string> sids{libwebrtc::string("sys-audio")};
            sysSender_ = pc->AddTrack(
                sysTrack_, libwebrtc::vector<libwebrtc::string>(sids));
            if (sysSender_) {
                loopback_ = std::make_unique<WasapiLoopbackCapture>(sysSource_);
                loopbackRunning_ = loopback_->start();
            }
        }
    }

    bool hasAudioTransceiver = false;
    const auto transceivers = pc->transceivers();
    for (size_t i = 0; i < transceivers.size(); ++i) {
        if (transceivers[i]
            && transceivers[i]->media_type() == libwebrtc::RTCMediaType::AUDIO) {
            hasAudioTransceiver = true;
            break;
        }
    }
    if (!hasAudioTransceiver) {
        const auto init = libwebrtc::RTCRtpTransceiverInit::Create(
            libwebrtc::RTCRtpTransceiverDirection::kRecvOnly,
            libwebrtc::vector<libwebrtc::string>(),
            libwebrtc::vector<
                libwebrtc::scoped_refptr<libwebrtc::RTCRtpEncodingParameters>>());
        if (init) {
            pc->AddTransceiver(libwebrtc::RTCMediaType::AUDIO, init);
        }
    }
}

void AudioPipeline::attachRemoteAudioTrack(
    const libwebrtc::scoped_refptr<libwebrtc::RTCMediaTrack> &track)
{
    if (!track || track->kind().std_string() != "audio") return;
    auto *audio = static_cast<libwebrtc::RTCAudioTrack *>(track.get());
    if (audio && remoteTrack_.get() != audio) {
        remoteTrack_ = audio;
        remoteTrack_->set_enabled(!remoteMuted_);
    }
}

void AudioPipeline::detachAll()
{
    if (loopback_) {
        loopback_->stop();
        loopback_.reset();
    }
    loopbackRunning_ = false;

    if (sysSender_) {
        sysSender_->set_track(nullptr);
        sysSender_ = nullptr;
    }
    if (sysTrack_) {
        sysTrack_->set_enabled(false);
        sysTrack_ = nullptr;
    }
    sysSource_ = nullptr;

    if (micSender_) {
        micSender_->set_track(nullptr);
        micSender_ = nullptr;
    }
    if (micTrack_) {
        micTrack_->set_enabled(false);
        micTrack_ = nullptr;
    }
    micSource_ = nullptr;

    if (remoteTrack_) {
        remoteTrack_->set_enabled(false);
        remoteTrack_ = nullptr;
    }
}

} // namespace remote::media
