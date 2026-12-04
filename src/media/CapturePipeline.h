#pragma once

#include "core/EventLoop.h"
#include "core/Types.h"
#include "rtc_desktop_capturer.h"
#include "rtc_desktop_device.h"
#include "rtc_desktop_media_list.h"
#include "rtc_peerconnection.h"
#include "rtc_peerconnection_factory.h"
#include "rtc_video_source.h"
#include "rtc_video_track.h"

#include <nlohmann/json.hpp>

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace remote::media {

struct DisplayInfo
{
    int index = 0;
    std::string id;
    std::string name;
    bool primary = false;
    remote::core::Rect geometry;

    nlohmann::json toJson() const
    {
        return {
            {"index", index},
            {"id", id},
            {"name", name},
            {"primary", primary},
            {"x", geometry.x},
            {"y", geometry.y},
            {"width", geometry.width},
            {"height", geometry.height}
        };
    }
};

class CapturePipeline final : private libwebrtc::DesktopCapturerObserver
{
public:
    using ErrorCallback = std::function<void(const std::string &error)>;

    explicit CapturePipeline(remote::core::EventLoop &loop);
    ~CapturePipeline();

    CapturePipeline(const CapturePipeline &) = delete;
    CapturePipeline &operator=(const CapturePipeline &) = delete;

    void setFactory(
        libwebrtc::scoped_refptr<libwebrtc::RTCPeerConnectionFactory> factory);
    void setErrorCallback(ErrorCallback cb) { onError_ = std::move(cb); }

    bool refreshDisplays();
    const std::vector<DisplayInfo> &displays() const noexcept { return displays_; }
    nlohmann::json displaysJson() const;

    int selectedDisplay() const noexcept { return selectedDisplay_; }
    bool selectDisplay(int index);
    bool switchLiveDisplay(int index, std::string &errorOut);
    remote::core::Rect activeDisplayGeometry() const;

    const std::string &qualityPreset() const noexcept { return qualityPreset_; }
    bool setQualityPreset(const std::string &preset);

    bool startAndAttach(
        const libwebrtc::scoped_refptr<libwebrtc::RTCPeerConnection> &pc,
        bool preferHardwareH264,
        std::string &errorOut);
    void stop(const libwebrtc::scoped_refptr<libwebrtc::RTCPeerConnection> &pc = nullptr);
    void requestFrameRefresh();
    bool capturing() const noexcept { return capturing_; }

private:
    void applyEncodingProfile();

    void OnStart(libwebrtc::scoped_refptr<libwebrtc::RTCDesktopCapturer>) override {}
    void OnPaused(libwebrtc::scoped_refptr<libwebrtc::RTCDesktopCapturer>) override {}
    void OnStop(libwebrtc::scoped_refptr<libwebrtc::RTCDesktopCapturer>) override {}
    void OnError(libwebrtc::scoped_refptr<libwebrtc::RTCDesktopCapturer>) override;

    remote::core::EventLoop &loop_;
    std::shared_ptr<std::atomic_bool> alive_ =
        std::make_shared<std::atomic_bool>(true);

    libwebrtc::scoped_refptr<libwebrtc::RTCPeerConnectionFactory> factory_;
    libwebrtc::scoped_refptr<libwebrtc::RTCDesktopDevice> desktopDevice_;
    libwebrtc::scoped_refptr<libwebrtc::RTCDesktopMediaList> mediaList_;
    libwebrtc::scoped_refptr<libwebrtc::RTCDesktopCapturer> capturer_;
    libwebrtc::scoped_refptr<libwebrtc::RTCVideoSource> videoSource_;
    libwebrtc::scoped_refptr<libwebrtc::RTCVideoTrack> videoTrack_;
    libwebrtc::scoped_refptr<libwebrtc::RTCRtpSender> sender_;

    std::vector<DisplayInfo> displays_;
    int selectedDisplay_ = -1;
    std::string qualityPreset_ = "2k30";
    bool capturing_ = false;
    ErrorCallback onError_;
};

} // namespace remote::media
