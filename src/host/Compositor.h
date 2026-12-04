#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <d3d11.h>
#include <dcomp.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

namespace remote::host {

// DirectComposition visual tree owning:
//   RootVisual
//    ├─ VideoVisual   (bottom: D3D11 SwapChainForComposition)
//    └─ WebViewVisual (top: WebView2 CompositionController, transparent background)
// This allows floating UI bars, menus, and dialogs to render smoothly over 60fps video!
class Compositor final
{
public:
    Compositor() = default;
    ~Compositor();

    Compositor(const Compositor &) = delete;
    Compositor &operator=(const Compositor &) = delete;

    bool initialize(
        HWND hwnd, ID3D11Device *d3dDevice, IDXGISwapChain1 *videoSwapChain);
    void shutdown();

    IDCompositionVisual *webViewVisual() const noexcept { return webVisual_.Get(); }

    void setVideoBounds(int x, int y, int width, int height, bool visible);
    void commit();

private:
    Microsoft::WRL::ComPtr<IDCompositionDevice> dcompDevice_;
    Microsoft::WRL::ComPtr<IDCompositionTarget> target_;
    Microsoft::WRL::ComPtr<IDCompositionVisual> rootVisual_;
    Microsoft::WRL::ComPtr<IDCompositionVisual> videoVisual_;
    Microsoft::WRL::ComPtr<IDCompositionVisual> webVisual_;
    IDXGISwapChain1 *videoSwapChain_ = nullptr;
    bool videoAttached_ = false;
};

} // namespace remote::host
