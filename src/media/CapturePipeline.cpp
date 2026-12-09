#include "CapturePipeline.h"

#include "platform/InputInjector.h"
#include "rtc/CaptureQualityCatalog.h"

#include <algorithm>
#include <vector>

namespace remote::media {

CapturePipeline::CapturePipeline(remote::core::EventLoop &loop)
    : loop_(loop)
{
}

CapturePipeline::~CapturePipeline()
{
    alive_->store(false);
    stop(nullptr);
    mediaList_ = nullptr;
    desktopDevice_ = nullptr;
}

void CapturePipeline::setFactory(
    libwebrtc::scoped_refptr<libwebrtc::RTCPeerConnectionFactory> factory)
{
    factory_ = std::move(factory);
}

bool CapturePipeline::refreshDisplays()
{
    displays_.clear();
    if (!factory_) return false;

    desktopDevice_ = factory_->GetDesktopDevice();
    if (!desktopDevice_) return false;

    mediaList_ = desktopDevice_->GetDesktopMediaList(libwebrtc::kScreen);
    if (!mediaList_ || mediaList_->UpdateSourceList(true, false) < 0) {
        return false;
    }

    remote::platform::InputInjector probe;
    for (int i = 0; i < mediaList_->GetSourceCount(); ++i) {
        const auto src = mediaList_->GetSource(i);
        if (!src) continue;
        DisplayInfo info;
        info.index = i;
        info.id = src->id().std_string();
        info.name = src->name().std_string();
        info.primary = (i == 0);
        if (probe.setTargetDisplay(i)) {
            info.geometry = probe.targetDisplayGeometry();
        }
        displays_.push_back(std::move(info));
    }

    if (displays_.empty()) {
        selectedDisplay_ = -1;
    } else if (selectedDisplay_ < 0
               || selectedDisplay_ >= static_cast<int>(displays_.size())) {
        selectedDisplay_ = 0;
    }
    return true;
}

nlohmann::json CapturePipeline::displaysJson() const
{
    nlohmann::json arr = nlohmann::json::array();
    for (const auto &d : displays_) {
        arr.push_back(d.toJson());
    }
    return arr;
}

bool CapturePipeline::selectDisplay(int index)
{
    if (index < 0 || index >= static_cast<int>(displays_.size())) {
        return false;
    }
    selectedDisplay_ = index;
    return true;
}

bool CapturePipeline::switchLiveDisplay(int index, std::string &errorOut)
{
    if (!selectDisplay(index)) {
        errorOut = "目标显示器索引无效";
        return false;
    }
    if (!capturing_ || !sender_ || !factory_) {
        return true;
    }
    if (!mediaList_ || selectedDisplay_ >= mediaList_->GetSourceCount()) {
        if (!refreshDisplays() || !selectDisplay(index)) {
            errorOut = "刷新显示器列表失败";
            return false;
        }
    }

    const auto src = mediaList_->GetSource(selectedDisplay_);
    // Moonlight-style zero-latency cursor: do not bake host cursor into video stream;
    // controller renders 0ms native hardware cursor with real-time synced cursor shapes.
    auto nextCapturer = desktopDevice_->CreateDesktopCapturer(src, false);
    if (!nextCapturer) {
        errorOut = "切换显示器采集器失败";
        return false;
    }

    const auto &profile = CaptureQualityCatalog::profile(qualityPreset_);
    nextCapturer->RegisterDesktopCapturerObserver(this);

    auto constraints = libwebrtc::RTCMediaConstraints::Create();
    constraints->AddOptionalConstraint(
        libwebrtc::string(libwebrtc::RTCMediaConstraints::kScreencastMinBitrate),
        libwebrtc::string(
            std::to_string((std::max)(profile.minBitrateBps / 1000, 1500))));

    auto nextSource = factory_->CreateDesktopSource(
        nextCapturer, libwebrtc::string("desktop-source"), constraints);
    if (!nextSource) {
        nextCapturer->DeRegisterDesktopCapturerObserver();
        errorOut = "创建新显示器视频源失败";
        return false;
    }

    // Stop previous DXGI capturer BEFORE starting the new one so Windows
    // DXGI Desktop Duplication never has two competing duplicators on the same monitor.
    if (capturer_) {
        if (capturer_->IsRunning()) {
            capturer_->Stop();
        }
        capturer_->DeRegisterDesktopCapturerObserver();
    }

    auto nextTrack = factory_->CreateVideoTrack(
        nextSource, libwebrtc::string("desktop-video"));
    if (!nextTrack
        || nextCapturer->Start(profile.fps) != libwebrtc::RTCDesktopCapturer::CS_RUNNING) {
        nextCapturer->DeRegisterDesktopCapturerObserver();
        errorOut = "启动新显示器采集失败";
        return false;
    }

    sender_->set_track(nextTrack);
    capturer_ = std::move(nextCapturer);
    videoSource_ = std::move(nextSource);
    videoTrack_ = std::move(nextTrack);
    applyEncodingProfile();
    return true;
}

remote::core::Rect CapturePipeline::activeDisplayGeometry() const
{
    if (selectedDisplay_ >= 0
        && selectedDisplay_ < static_cast<int>(displays_.size())) {
        return displays_[static_cast<size_t>(selectedDisplay_)].geometry;
    }
    return {};
}

bool CapturePipeline::setQualityPreset(const std::string &preset)
{
    const std::string normalized =
        remote::core::toLowerAscii(remote::core::trim(preset));
    if (!CaptureQualityCatalog::contains(normalized)) {
        return false;
    }
    const int prevFps = CaptureQualityCatalog::profile(qualityPreset_).fps;
    const int nextFps = CaptureQualityCatalog::profile(normalized).fps;
    qualityPreset_ = normalized;

    if (capturing_) {
        if (prevFps != nextFps && selectedDisplay_ >= 0) {
            // RTCDesktopCapturer locks its capture timer interval at Start(fps) time.
            // Hot-swap the live desktop capturer & track so 30 <-> 60 fps takes effect immediately.
            std::string err;
            if (switchLiveDisplay(selectedDisplay_, err)) {
                return true;
            }
        }
        applyEncodingProfile();
    }
    return true;
}

bool CapturePipeline::startAndAttach(
    const libwebrtc::scoped_refptr<libwebrtc::RTCPeerConnection> &pc,
    bool /*preferHardwareH264*/,
    std::string &errorOut)
{
    if (capturing_) return true;
    if (!factory_ || !pc) {
        errorOut = "WebRTC 尚未初始化";
        return false;
    }
    if (!mediaList_ || selectedDisplay_ < 0
        || selectedDisplay_ >= mediaList_->GetSourceCount()) {
        if (!refreshDisplays() || selectedDisplay_ < 0) {
            errorOut = "未检测到可共享的显示器";
            return false;
        }
    }

    const auto src = mediaList_->GetSource(selectedDisplay_);
    // Moonlight-style zero-latency cursor: render 0ms local hardware cursor on controller
    capturer_ = desktopDevice_->CreateDesktopCapturer(src, false);
    if (!capturer_) {
        errorOut = "创建桌面采集器失败";
        return false;
    }

    const auto &profile = CaptureQualityCatalog::profile(qualityPreset_);
    capturer_->RegisterDesktopCapturerObserver(this);

    auto constraints = libwebrtc::RTCMediaConstraints::Create();
    constraints->AddOptionalConstraint(
        libwebrtc::string(libwebrtc::RTCMediaConstraints::kScreencastMinBitrate),
        libwebrtc::string(
            std::to_string((std::max)(profile.minBitrateBps / 1000, 1500))));

    videoSource_ = factory_->CreateDesktopSource(
        capturer_, libwebrtc::string("desktop-source"), constraints);
    if (!videoSource_) {
        stop(pc);
        errorOut = "创建桌面视频源失败";
        return false;
    }

    videoTrack_ = factory_->CreateVideoTrack(
        videoSource_, libwebrtc::string("desktop-video"));
    if (!videoTrack_) {
        stop(pc);
        errorOut = "创建桌面视频轨道失败";
        return false;
    }

    if (capturer_->Start(profile.fps)
        != libwebrtc::RTCDesktopCapturer::CS_RUNNING) {
        stop(pc);
        errorOut = "启动桌面采集失败";
        return false;
    }

    const std::vector<libwebrtc::string> streamIds{
        libwebrtc::string("desktop-stream")
    };
    sender_ = pc->AddTrack(
        videoTrack_, libwebrtc::vector<libwebrtc::string>(streamIds));
    if (!sender_) {
        stop(pc);
        errorOut = "向连接添加视频轨道失败";
        return false;
    }

    capturing_ = true;
    applyEncodingProfile();
    return true;
}

void CapturePipeline::stop(
    const libwebrtc::scoped_refptr<libwebrtc::RTCPeerConnection> &pc)
{
    if (capturer_) {
        if (capturer_->IsRunning()) {
            capturer_->Stop();
        }
        capturer_->DeRegisterDesktopCapturerObserver();
    }
    if (sender_) {
        sender_->set_track(nullptr);
        if (pc) {
            pc->RemoveTrack(sender_);
        }
        sender_ = nullptr;
    }
    videoTrack_ = nullptr;
    videoSource_ = nullptr;
    capturer_ = nullptr;
    capturing_ = false;
}

void CapturePipeline::requestFrameRefresh()
{
    if (!capturing_) return;
    applyEncodingProfile();

    // Gently refresh Windows cursor coordinates in-place (zero pixel displacement)
    // so DXGI Desktop Duplication wakes immediately even on a 100% static screen.
    POINT pt{};
    if (::GetCursorPos(&pt)) {
        ::SetCursorPos(pt.x, pt.y);
    }
}

void CapturePipeline::applyEncodingProfile()
{
    if (!sender_) return;
    const auto params = sender_->parameters();
    if (!params) return;

    const auto &profile = CaptureQualityCatalog::profile(qualityPreset_);
    const auto geom = activeDisplayGeometry();
    const double wScale =
        geom.width > 0 ? static_cast<double>(geom.width) / profile.width : 1.0;
    const double hScale =
        geom.height > 0 ? static_cast<double>(geom.height) / profile.height : 1.0;
    const double downscale = (std::max)((std::max)(1.0, wScale), hScale);

    auto encodings = params->encodings();
    for (size_t i = 0; i < encodings.size(); ++i) {
        if (!encodings[i]) continue;
        encodings[i]->set_max_framerate(profile.fps);
        encodings[i]->set_min_bitrate_bps(profile.minBitrateBps);
        encodings[i]->set_max_bitrate_bps(profile.maxBitrateBps);
        encodings[i]->set_bitrate_priority(2.0);
        encodings[i]->set_network_priority(libwebrtc::RTCPriority::kHigh);
        encodings[i]->set_scale_resolution_down_by(downscale);
    }
    params->set_encodings(encodings);
    params->SetDegradationPreference(
        profile.fps >= 60
            ? libwebrtc::RTCDegradationPreference::MAINTAIN_FRAMERATE
            : libwebrtc::RTCDegradationPreference::MAINTAIN_RESOLUTION);
    sender_->set_parameters(params);
}

void CapturePipeline::OnError(libwebrtc::scoped_refptr<libwebrtc::RTCDesktopCapturer>)
{
    const auto alive = alive_;
    loop_.post([this, alive]() {
        if (alive->load() && onError_) {
            onError_("桌面采集发生硬件或权限异常");
        }
    });
}

} // namespace remote::media
