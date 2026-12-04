#include "Compositor.h"

namespace remote::host {

Compositor::~Compositor()
{
    shutdown();
}

bool Compositor::initialize(
    HWND hwnd, ID3D11Device *d3dDevice, IDXGISwapChain1 *videoSwapChain)
{
    shutdown();
    if (!hwnd || !d3dDevice || !videoSwapChain) {
        return false;
    }

    Microsoft::WRL::ComPtr<IDXGIDevice> dxgiDevice;
    if (FAILED(d3dDevice->QueryInterface(IID_PPV_ARGS(&dxgiDevice)))) {
        return false;
    }
    if (FAILED(DCompositionCreateDevice(
            dxgiDevice.Get(), IID_PPV_ARGS(&dcompDevice_)))
        || !dcompDevice_) {
        return false;
    }
    if (FAILED(dcompDevice_->CreateTargetForHwnd(hwnd, TRUE, &target_))
        || !target_) {
        shutdown();
        return false;
    }
    if (FAILED(dcompDevice_->CreateVisual(&rootVisual_))
        || FAILED(dcompDevice_->CreateVisual(&videoVisual_))
        || FAILED(dcompDevice_->CreateVisual(&webVisual_))) {
        shutdown();
        return false;
    }

    videoSwapChain_ = videoSwapChain;
    videoVisual_->SetContent(nullptr);
    videoAttached_ = false;

    // Layering order: videoVisual at bottom, webVisual on top!
    rootVisual_->AddVisual(videoVisual_.Get(), FALSE, nullptr);
    rootVisual_->AddVisual(webVisual_.Get(), TRUE, videoVisual_.Get());

    target_->SetRoot(rootVisual_.Get());
    dcompDevice_->Commit();
    return true;
}

void Compositor::shutdown()
{
    if (rootVisual_) {
        rootVisual_->RemoveAllVisuals();
    }
    if (target_) {
        target_->SetRoot(nullptr);
    }
    if (dcompDevice_) {
        dcompDevice_->Commit();
    }
    webVisual_.Reset();
    videoVisual_.Reset();
    rootVisual_.Reset();
    target_.Reset();
    dcompDevice_.Reset();
    videoSwapChain_ = nullptr;
    videoAttached_ = false;
}

void Compositor::setVideoBounds(
    int x, int y, int width, int height, bool visible)
{
    if (!videoVisual_ || !dcompDevice_) return;

    const bool shouldAttach = visible && width > 4 && height > 4 && videoSwapChain_;
    if (shouldAttach) {
        videoVisual_->SetOffsetX(static_cast<float>(x));
        videoVisual_->SetOffsetY(static_cast<float>(y));
        if (!videoAttached_) {
            videoVisual_->SetContent(videoSwapChain_);
            videoAttached_ = true;
        }
    } else if (videoAttached_) {
        videoVisual_->SetContent(nullptr);
        videoAttached_ = false;
    }
    dcompDevice_->Commit();
}

void Compositor::commit()
{
    if (dcompDevice_) {
        dcompDevice_->Commit();
    }
}

} // namespace remote::host
