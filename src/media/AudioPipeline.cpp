#include "AudioPipeline.h"

#include "core/Types.h"
#include "platform/AudioCodec.h"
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

void AudioPipeline::setOutgoingAudioPacketCallback(OutgoingAudioPacketCallback cb)
{
    std::lock_guard lock(packetCbMutex_);
    onOutgoingPacket_ = std::move(cb);
}

void AudioPipeline::handleIncomingSystemAudio(const uint8_t *data, size_t size)
{
    if (remoteMuted_ || !data || size == 0) return;
    remote::platform::adpcm::DecodedPacket pkt;
    if (remote::platform::adpcm::decodePacket(data, size, pkt) && !pkt.pcm.empty()) {
        const size_t frames = pkt.pcm.size() / static_cast<size_t>(pkt.channels);
        playout_.pushPcm(pkt.pcm.data(), pkt.sampleRate, pkt.channels, frames);
    }
}

bool AudioPipeline::setSourceMode(const std::string &mode)
{
    const std::string norm = remote::core::toLowerAscii(remote::core::trim(mode));
    if (norm != "off" && norm != "microphone" && norm != "system" && norm != "both") {
        return false;
    }
    if (norm == "microphone" && !caps_.microphoneAvailable) return false;
    if (norm == "system" && !caps_.speakerAvailable) return false;
    if (norm == "both" && !caps_.speakerAvailable && !caps_.microphoneAvailable) return false;
    sourceMode_ = norm;
    userExplicitMode_ = true;
    return true;
}

void AudioPipeline::setRemoteMuted(bool muted)
{
    remoteMuted_ = muted;
    playout_.setMuted(muted);
    for (auto &tr : remoteTracks_) {
        if (tr) tr->set_enabled(!remoteMuted_);
    }
}

void AudioPipeline::syncOutgoingTracks(
    const libwebrtc::scoped_refptr<libwebrtc::RTCPeerConnectionFactory> &factory,
    const libwebrtc::scoped_refptr<libwebrtc::RTCPeerConnection> &pc)
{
    if (!factory || !pc) return;

    const bool wantMic =
        (sourceMode_ == "microphone" || sourceMode_ == "both") && caps_.microphoneAvailable;
    const bool wantSys =
        (sourceMode_ == "system" || sourceMode_ == "both") && caps_.speakerAvailable;

    // 1. Microphone Voice Chat uses WebRTC's native ADM-driven kMicrophone track (zero race!)
    if (wantMic && !micTrack_) {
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
            const std::vector<libwebrtc::string> sids{libwebrtc::string("voice-audio")};
            micSender_ = pc->AddTrack(
                micTrack_, libwebrtc::vector<libwebrtc::string>(sids));
        }
    } else if (!wantMic && (micSender_ || micTrack_)) {
        if (micTrack_) micTrack_->set_enabled(false);
        if (micSender_) {
            micSender_->set_track(nullptr);
            pc->RemoveTrack(micSender_);
            micSender_ = nullptr;
        }
        micTrack_ = nullptr;
        micSource_ = nullptr;
    }

    // 2. Stereo System Audio uses WASAPI Loopback -> IMA-ADPCM over the dedicated
    //    unordered "audio" DataChannel (bypasses libwebrtc kCustom audio_send_stream race bug!)
    if (wantSys && !loopback_) {
        loopback_ = std::make_unique<WasapiLoopbackCapture>(
            [this](const int16_t *pcm, int sampleRate, int channels, size_t frames) {
                auto encoded = remote::platform::adpcm::encodePacket(
                    pcm, sampleRate, channels, frames);
                if (encoded.empty()) return;
                OutgoingAudioPacketCallback cb;
                {
                    std::lock_guard lock(packetCbMutex_);
                    cb = onOutgoingPacket_;
                }
                if (cb) {
                    cb(std::move(encoded));
                }
            });
        loopbackRunning_ = loopback_->start();
    } else if (!wantSys && loopback_) {
        loopback_->stop();
        loopback_.reset();
        loopbackRunning_ = false;
    }
}

void AudioPipeline::attachToPeer(
    const libwebrtc::scoped_refptr<libwebrtc::RTCPeerConnectionFactory> &factory,
    const libwebrtc::scoped_refptr<libwebrtc::RTCPeerConnection> &pc,
    bool isHost)
{
    if (!factory || !pc) return;

    // Smart role defaults:
    // - Host automatically streams high-fidelity stereo System Audio (WASAPI Loopback)!
    // - Controller defaults to outgoing off (receives Host audio cleanly without echo)
    //   until user turns on microphone for two-way voice chat.
    if (!userExplicitMode_) {
        sourceMode_ = isHost
            ? (caps_.speakerAvailable ? "system" : "off")
            : "off";
    }

    syncOutgoingTracks(factory, pc);

    // Only the offerer (Controller) needs to pre-create a RecvOnly audio transceiver;
    // Host receives the audio m-line from Controller's SDP offer (avoids duplicate m=audio & extra renegotiation).
    if (!isHost) {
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
}

bool AudioPipeline::applyLiveMode(
    const libwebrtc::scoped_refptr<libwebrtc::RTCPeerConnectionFactory> &factory,
    const libwebrtc::scoped_refptr<libwebrtc::RTCPeerConnection> &pc,
    const std::string &mode)
{
    if (!setSourceMode(mode)) return false;
    if (factory && pc) {
        syncOutgoingTracks(factory, pc);
    }
    return true;
}

void AudioPipeline::attachRemoteAudioTrack(
    const libwebrtc::scoped_refptr<libwebrtc::RTCMediaTrack> &track)
{
    if (!track || track->kind().std_string() != "audio") return;
    auto *audio = static_cast<libwebrtc::RTCAudioTrack *>(track.get());
    if (!audio) return;
    for (const auto &existing : remoteTracks_) {
        if (existing.get() == audio) return;
    }
    libwebrtc::scoped_refptr<libwebrtc::RTCAudioTrack> ref(audio);
    ref->set_enabled(!remoteMuted_);
    remoteTracks_.push_back(std::move(ref));
}

void AudioPipeline::detachAll(
    const libwebrtc::scoped_refptr<libwebrtc::RTCPeerConnection> &pc)
{
    {
        std::lock_guard lock(packetCbMutex_);
        onOutgoingPacket_ = nullptr;
    }
    if (loopback_) {
        loopback_->stop();
        loopback_.reset();
    }
    loopbackRunning_ = false;
    playout_.stop();

    if (micSender_) {
        micSender_->set_track(nullptr);
        if (pc) pc->RemoveTrack(micSender_);
        micSender_ = nullptr;
    }
    if (micTrack_) {
        micTrack_->set_enabled(false);
        micTrack_ = nullptr;
    }
    micSource_ = nullptr;

    for (auto &tr : remoteTracks_) {
        if (tr) tr->set_enabled(false);
    }
    remoteTracks_.clear();
    userExplicitMode_ = false;
}

} // namespace remote::media
