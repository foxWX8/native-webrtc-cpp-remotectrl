#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include "rtc_video_frame.h"
#include "rtc_video_renderer.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>

namespace remote::media {

// D3D11 composition swapchain video sink.
// Uses IDXGIFactory2::CreateSwapChainForComposition so DirectComposition can
// layer the transparent WebView2 visual directly above live 60fps remote video!
class D3D11VideoSink final
    : public libwebrtc::RTCVideoRenderer<
          libwebrtc::scoped_refptr<libwebrtc::RTCVideoFrame>>
{
public:
    using Frame = libwebrtc::scoped_refptr<libwebrtc::RTCVideoFrame>;
    using FrameGeometryCallback =
        std::function<void(int width, int height, bool hardwareDecoded)>;

    D3D11VideoSink();
    ~D3D11VideoSink() override;

    D3D11VideoSink(const D3D11VideoSink &) = delete;
    D3D11VideoSink &operator=(const D3D11VideoSink &) = delete;

    bool initialize(int initialWidth, int initialHeight);
    void shutdown();

    ID3D11Device *device() const noexcept { return device_.Get(); }
    IDXGISwapChain1 *swapChain() const noexcept { return swapChain_.Get(); }

    void setFrameGeometryCallback(FrameGeometryCallback cb)
    {
        std::lock_guard lock(cbMutex_);
        onFrameGeometry_ = std::move(cb);
    }

    void OnFrame(Frame frame) override;
    void clear();
    void resizeSwapChain(int width, int height);
    void setStretchToFill(bool stretch);
    void setSmoothScaling(bool smooth);

    int frameWidth() const noexcept { return frameWidth_.load(); }
    int frameHeight() const noexcept { return frameHeight_.load(); }
    bool stretchToFill() const noexcept { return stretchToFill_.load(); }
    bool smoothScaling() const noexcept { return smoothScaling_.load(); }

    // Maps client-pixel point inside [0..viewW, 0..viewH] to normalized [0..1]
    bool mapPointToNormalized(
        int px, int py, int viewW, int viewH,
        bool clampOutside, double &nxOut, double &nyOut) const;

private:
    bool createDeviceAndCompositionSwapChain(int width, int height);
    bool createShadersAndSamplers();
    bool ensureRenderTarget();
    bool ensureUploadTexture(int width, int height);
    bool uploadFrame(const Frame &frame);
    void drawAndPresent();
    void workerLoop();

    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
    Microsoft::WRL::ComPtr<IDXGISwapChain1> swapChain_;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv_;
    Microsoft::WRL::ComPtr<ID3D11VertexShader> vs_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> ps_;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> linearSampler_;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> pointSampler_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> uploadTex_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> uploadSrv_;
    int uploadWidth_ = 0;
    int uploadHeight_ = 0;

    Microsoft::WRL::ComPtr<ID3D11Device> foreignDevice_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> foreignContext_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> foreignStaging_;
    D3D11_TEXTURE2D_DESC foreignDesc_{};

    std::mutex mutex_;
    std::condition_variable cv_;
    Frame pendingFrame_;
    bool hasFrame_ = false;
    bool clearRequested_ = false;
    bool resizeRequested_ = false;
    int pendingWidth_ = 1;
    int pendingHeight_ = 1;
    int targetWidth_ = 1;
    int targetHeight_ = 1;
    bool stopping_ = false;
    std::thread worker_;

    std::mutex cbMutex_;
    FrameGeometryCallback onFrameGeometry_;

    std::atomic_int frameWidth_{0};
    std::atomic_int frameHeight_{0};
    std::atomic_bool stretchToFill_{false};
    std::atomic_bool smoothScaling_{true};
    std::atomic_bool firstFrameSeen_{false};
};

} // namespace remote::media
