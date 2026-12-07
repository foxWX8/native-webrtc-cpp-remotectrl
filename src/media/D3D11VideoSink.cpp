#include "D3D11VideoSink.h"

#include <d3d10.h>
#include <d3dcompiler.h>

#include <algorithm>
#include <cstring>

namespace remote::media {
namespace {

constexpr const char *kVsHlsl = R"(
struct VSOut {
    float4 pos : SV_POSITION;
    float2 uv  : TEXCOORD0;
};
VSOut main(uint vid : SV_VertexID) {
    VSOut o;
    float2 pos = float2((vid << 1) & 2, vid & 2);
    o.pos = float4(pos * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    o.uv = pos;
    return o;
}
)";

constexpr const char *kPsHlsl = R"(
Texture2D tex0 : register(t0);
SamplerState samp0 : register(s0);
float4 main(float4 pos : SV_POSITION, float2 uv : TEXCOORD0) : SV_TARGET {
    float4 c = tex0.Sample(samp0, uv);
    return float4(c.rgb, 1.0);
}
)";

inline uint8_t clampU8(int v)
{
    return static_cast<uint8_t>(std::clamp(v, 0, 255));
}

} // namespace

D3D11VideoSink::D3D11VideoSink() = default;

D3D11VideoSink::~D3D11VideoSink()
{
    shutdown();
}

bool D3D11VideoSink::initialize(int initialWidth, int initialHeight)
{
    shutdown();
    targetWidth_ = (std::max)(16, initialWidth);
    targetHeight_ = (std::max)(16, initialHeight);

    if (!createDeviceAndCompositionSwapChain(targetWidth_, targetHeight_)
        || !createShadersAndSamplers()
        || !ensureRenderTarget()) {
        shutdown();
        return false;
    }

    stopping_ = false;
    clearRequested_ = true;
    worker_ = std::thread(&D3D11VideoSink::workerLoop, this);
    return true;
}

void D3D11VideoSink::shutdown()
{
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
        pendingFrame_ = nullptr;
    }
    cv_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }

    foreignStaging_.Reset();
    foreignContext_.Reset();
    foreignDevice_.Reset();
    uploadSrv_.Reset();
    uploadTex_.Reset();
    linearSampler_.Reset();
    pointSampler_.Reset();
    ps_.Reset();
    vs_.Reset();
    rtv_.Reset();
    swapChain_.Reset();
    context_.Reset();
    device_.Reset();
    uploadWidth_ = 0;
    uploadHeight_ = 0;
    frameWidth_.store(0);
    frameHeight_.store(0);
    firstFrameSeen_.store(false);
}

void D3D11VideoSink::OnFrame(Frame frame)
{
    if (!frame || frame->width() <= 0 || frame->height() <= 0
        || frame->width() > 8192 || frame->height() > 8192) {
        return;
    }
    {
        std::lock_guard lock(mutex_);
        if (stopping_) return;
        pendingFrame_ = std::move(frame);
        clearRequested_ = false;
    }
    cv_.notify_one();
}

void D3D11VideoSink::clear()
{
    {
        std::lock_guard lock(mutex_);
        pendingFrame_ = nullptr;
        hasFrame_ = false;
        clearRequested_ = true;
    }
    frameWidth_.store(0);
    frameHeight_.store(0);
    firstFrameSeen_.store(false);
    cv_.notify_one();
}

void D3D11VideoSink::resizeSwapChain(int width, int height)
{
    if (width <= 0 || height <= 0) return;
    {
        std::lock_guard lock(mutex_);
        pendingWidth_ = (std::max)(16, width);
        pendingHeight_ = (std::max)(16, height);
        resizeRequested_ = true;
    }
    cv_.notify_one();
}

void D3D11VideoSink::setStretchToFill(bool stretch)
{
    if (stretchToFill_.exchange(stretch) != stretch) {
        cv_.notify_one();
    }
}

void D3D11VideoSink::setSmoothScaling(bool smooth)
{
    if (smoothScaling_.exchange(smooth) != smooth) {
        cv_.notify_one();
    }
}

bool D3D11VideoSink::mapPointToNormalized(
    int px, int py, int viewW, int viewH,
    bool clampOutside, double &nxOut, double &nyOut) const
{
    if (viewW <= 0 || viewH <= 0) return false;
    double vx = 0.0;
    double vy = 0.0;
    double vw = static_cast<double>(viewW);
    double vh = static_cast<double>(viewH);

    const int fw = frameWidth_.load();
    const int fh = frameHeight_.load();
    if (!stretchToFill_.load() && fw > 0 && fh > 0) {
        const double srcAspect = static_cast<double>(fw) / static_cast<double>(fh);
        const double dstAspect = vw / vh;
        if (srcAspect > dstAspect) {
            vh = vw / srcAspect;
            vy = (static_cast<double>(viewH) - vh) * 0.5;
        } else {
            vw = vh * srcAspect;
            vx = (static_cast<double>(viewW) - vw) * 0.5;
        }
    }

    const bool inside =
        px >= vx && px <= vx + vw && py >= vy && py <= vy + vh;
    if (!inside && !clampOutside) {
        return false;
    }
    nxOut = std::clamp((px - vx) / vw, 0.0, 1.0);
    nyOut = std::clamp((py - vy) / vh, 0.0, 1.0);
    return true;
}

bool D3D11VideoSink::createDeviceAndCompositionSwapChain(int width, int height)
{
    const UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    const D3D_FEATURE_LEVEL levels[] = {
        D3D_FEATURE_LEVEL_11_1,
        D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_1
    };
    D3D_FEATURE_LEVEL chosen{};
    HRESULT hr = D3D11CreateDevice(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
        levels, ARRAYSIZE(levels), D3D11_SDK_VERSION,
        &device_, &chosen, &context_);
    if (FAILED(hr)) {
        hr = D3D11CreateDevice(
            nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags,
            levels, ARRAYSIZE(levels), D3D11_SDK_VERSION,
            &device_, &chosen, &context_);
        if (FAILED(hr)) return false;
    }

    // Protect D3D11 device & immediate context across UI thread (DirectComposition)
    // and render worker thread (Map / Draw / Present / ResizeBuffers).
    Microsoft::WRL::ComPtr<ID3D10Multithread> mt;
    if (SUCCEEDED(device_.As(&mt)) && mt) {
        mt->SetMultithreadProtected(TRUE);
    }

    Microsoft::WRL::ComPtr<IDXGIDevice> dxgiDevice;
    Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
    Microsoft::WRL::ComPtr<IDXGIFactory2> factory;
    if (FAILED(device_.As(&dxgiDevice))
        || FAILED(dxgiDevice->GetAdapter(&adapter))
        || FAILED(adapter->GetParent(IID_PPV_ARGS(&factory)))) {
        return false;
    }

    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = static_cast<UINT>(width);
    desc.Height = static_cast<UINT>(height);
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;

    hr = factory->CreateSwapChainForComposition(
        device_.Get(), &desc, nullptr, &swapChain_);
    if (FAILED(hr)) {
        desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
        hr = factory->CreateSwapChainForComposition(
            device_.Get(), &desc, nullptr, &swapChain_);
    }
    return SUCCEEDED(hr) && swapChain_;
}

bool D3D11VideoSink::createShadersAndSamplers()
{
    Microsoft::WRL::ComPtr<ID3DBlob> vsBlob;
    Microsoft::WRL::ComPtr<ID3DBlob> psBlob;
    if (FAILED(D3DCompile(
            kVsHlsl, std::strlen(kVsHlsl), nullptr,
            nullptr, nullptr, "main", "vs_4_0", 0, 0, &vsBlob, nullptr))) {
        return false;
    }
    if (FAILED(D3DCompile(
            kPsHlsl, std::strlen(kPsHlsl), nullptr,
            nullptr, nullptr, "main", "ps_4_0", 0, 0, &psBlob, nullptr))) {
        return false;
    }
    if (FAILED(device_->CreateVertexShader(
            vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &vs_))
        || FAILED(device_->CreatePixelShader(
            psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &ps_))) {
        return false;
    }

    D3D11_SAMPLER_DESC samp{};
    samp.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    samp.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    samp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    samp.ComparisonFunc = D3D11_COMPARISON_NEVER;
    samp.MaxLOD = D3D11_FLOAT32_MAX;

    samp.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    if (FAILED(device_->CreateSamplerState(&samp, &linearSampler_))) {
        return false;
    }
    samp.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    return SUCCEEDED(device_->CreateSamplerState(&samp, &pointSampler_));
}

bool D3D11VideoSink::ensureRenderTarget()
{
    rtv_.Reset();
    Microsoft::WRL::ComPtr<ID3D11Texture2D> backBuffer;
    if (FAILED(swapChain_->GetBuffer(0, IID_PPV_ARGS(&backBuffer)))) {
        return false;
    }
    return SUCCEEDED(
        device_->CreateRenderTargetView(backBuffer.Get(), nullptr, &rtv_));
}

bool D3D11VideoSink::ensureUploadTexture(int width, int height)
{
    if (uploadTex_ && uploadWidth_ == width && uploadHeight_ == height) {
        return true;
    }
    uploadSrv_.Reset();
    uploadTex_.Reset();

    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = static_cast<UINT>(width);
    desc.Height = static_cast<UINT>(height);
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DYNAMIC;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;

    if (FAILED(device_->CreateTexture2D(&desc, nullptr, &uploadTex_))
        || FAILED(device_->CreateShaderResourceView(
            uploadTex_.Get(), nullptr, &uploadSrv_))) {
        uploadSrv_.Reset();
        uploadTex_.Reset();
        uploadWidth_ = 0;
        uploadHeight_ = 0;
        return false;
    }
    uploadWidth_ = width;
    uploadHeight_ = height;
    return true;
}

bool D3D11VideoSink::uploadFrame(const Frame &frame)
{
    const int width = frame->width();
    const int height = frame->height();
    if (!ensureUploadTexture(width, height)) return false;

    D3D11_MAPPED_SUBRESOURCE dst{};
    if (FAILED(context_->Map(
            uploadTex_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &dst))) {
        return false;
    }

    bool ok = frame->ConvertToARGB(
                  libwebrtc::RTCVideoFrame::Type::kARGB,
                  static_cast<uint8_t *>(dst.pData),
                  static_cast<int>(dst.RowPitch),
                  width, height)
              >= 0;

    if (!ok && frame->IsD3D11Texture()) {
        auto *srcDev = static_cast<ID3D11Device *>(frame->D3D11Device());
        auto *srcTex = static_cast<ID3D11Texture2D *>(frame->D3D11Texture());
        if (srcDev && srcTex) {
            D3D11_TEXTURE2D_DESC srcDesc{};
            srcTex->GetDesc(&srcDesc);
            if (srcDesc.Width >= static_cast<UINT>(width)
                && srcDesc.Height >= static_cast<UINT>(height)) {
                if (foreignDevice_.Get() != srcDev
                    || !foreignStaging_
                    || foreignDesc_.Width != srcDesc.Width
                    || foreignDesc_.Height != srcDesc.Height
                    || foreignDesc_.Format != srcDesc.Format) {
                    foreignStaging_.Reset();
                    foreignContext_.Reset();
                    foreignDevice_ = srcDev;
                    foreignDevice_->GetImmediateContext(&foreignContext_);
                    foreignDesc_ = srcDesc;
                    foreignDesc_.MipLevels = 1;
                    foreignDesc_.ArraySize = 1;
                    foreignDesc_.SampleDesc.Count = 1;
                    foreignDesc_.SampleDesc.Quality = 0;
                    foreignDesc_.Usage = D3D11_USAGE_STAGING;
                    foreignDesc_.BindFlags = 0;
                    foreignDesc_.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                    foreignDesc_.MiscFlags = 0;
                    if (foreignContext_) {
                        Microsoft::WRL::ComPtr<ID3D10Multithread> mt;
                        if (SUCCEEDED(foreignContext_.As(&mt)) && mt) {
                            mt->SetMultithreadProtected(TRUE);
                        }
                        foreignDevice_->CreateTexture2D(
                            &foreignDesc_, nullptr, &foreignStaging_);
                    }
                }
                if (foreignContext_ && foreignStaging_) {
                    const UINT sub = D3D11CalcSubresource(
                        0, static_cast<UINT>(frame->D3D11TextureSubresource()),
                        srcDesc.MipLevels);
                    foreignContext_->CopySubresourceRegion(
                        foreignStaging_.Get(), 0, 0, 0, 0, srcTex, sub, nullptr);
                    D3D11_MAPPED_SUBRESOURCE src{};
                    if (SUCCEEDED(foreignContext_->Map(
                            foreignStaging_.Get(), 0, D3D11_MAP_READ, 0, &src))) {
                        const auto *base = static_cast<const uint8_t *>(src.pData);
                        auto *dstBase = static_cast<uint8_t *>(dst.pData);
                        if (srcDesc.Format == DXGI_FORMAT_NV12
                            && src.RowPitch >= static_cast<UINT>(((width + 1) / 2) * 2)) {
                            const auto *yPlane = base;
                            const auto *uvPlane =
                                base + static_cast<size_t>(src.RowPitch) * srcDesc.Height;
                            for (int y = 0; y < height; ++y) {
                                const auto *sy = yPlane + static_cast<size_t>(y) * src.RowPitch;
                                const auto *suv = uvPlane + static_cast<size_t>(y / 2) * src.RowPitch;
                                auto *dpx = reinterpret_cast<uint32_t *>(
                                    dstBase + static_cast<size_t>(y) * dst.RowPitch);
                                int x = 0;
                                for (; x < width - 1; x += 2) {
                                    const int u = static_cast<int>(suv[x]) - 128;
                                    const int v = static_cast<int>(suv[x + 1]) - 128;
                                    const int c0 = (std::max)(0, static_cast<int>(sy[x]) - 16);
                                    const int yp0 = 298 * c0;
                                    dpx[x] = 0xFF000000u
                                        | (static_cast<uint32_t>(clampU8((yp0 + 409 * v + 128) >> 8)) << 16)
                                        | (static_cast<uint32_t>(clampU8((yp0 - 100 * u - 208 * v + 128) >> 8)) << 8)
                                        | static_cast<uint32_t>(clampU8((yp0 + 516 * u + 128) >> 8));
                                    const int c1 = (std::max)(0, static_cast<int>(sy[x + 1]) - 16);
                                    const int yp1 = 298 * c1;
                                    dpx[x + 1] = 0xFF000000u
                                        | (static_cast<uint32_t>(clampU8((yp1 + 409 * v + 128) >> 8)) << 16)
                                        | (static_cast<uint32_t>(clampU8((yp1 - 100 * u - 208 * v + 128) >> 8)) << 8)
                                        | static_cast<uint32_t>(clampU8((yp1 + 516 * u + 128) >> 8));
                                }
                                for (; x < width; ++x) {
                                    const int u = static_cast<int>(suv[(x / 2) * 2]) - 128;
                                    const int v = static_cast<int>(suv[(x / 2) * 2 + 1]) - 128;
                                    const int c = (std::max)(0, static_cast<int>(sy[x]) - 16);
                                    const int yp = 298 * c;
                                    dpx[x] = 0xFF000000u
                                        | (static_cast<uint32_t>(clampU8((yp + 409 * v + 128) >> 8)) << 16)
                                        | (static_cast<uint32_t>(clampU8((yp - 100 * u - 208 * v + 128) >> 8)) << 8)
                                        | static_cast<uint32_t>(clampU8((yp + 516 * u + 128) >> 8));
                                }
                            }
                            ok = true;
                        } else if ((srcDesc.Format == DXGI_FORMAT_B8G8R8A8_UNORM
                                    || srcDesc.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB)
                                   && src.RowPitch >= static_cast<UINT>(width * 4)) {
                            const size_t rowBytes = static_cast<size_t>(width) * 4;
                            for (int y = 0; y < height; ++y) {
                                std::memcpy(
                                    dstBase + static_cast<size_t>(y) * dst.RowPitch,
                                    base + static_cast<size_t>(y) * src.RowPitch,
                                    rowBytes);
                            }
                            ok = true;
                        }
                        foreignContext_->Unmap(foreignStaging_.Get(), 0);
                    }
                }
            }
        }
    }

    context_->Unmap(uploadTex_.Get(), 0);
    if (!ok) return false;

    const int prevW = frameWidth_.exchange(width);
    const int prevH = frameHeight_.exchange(height);
    if (!firstFrameSeen_.exchange(true) || prevW != width || prevH != height) {
        FrameGeometryCallback cb;
        {
            std::lock_guard lock(cbMutex_);
            cb = onFrameGeometry_;
        }
        if (cb) {
            cb(width, height, frame->IsD3D11Texture());
        }
    }
    return true;
}

void D3D11VideoSink::drawAndPresent()
{
    if (!context_ || !swapChain_ || !rtv_) return;

    // When idle/cleared, clear to transparent (0,0,0,0) so DWM backdrop shows through;
    // when rendering active video, clear letterbox bars to deep neutral (#0B0C0E).
    const float idleClear[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    const float videoClear[4] = {0.043f, 0.047f, 0.055f, 1.0f};
    context_->OMSetRenderTargets(1, rtv_.GetAddressOf(), nullptr);
    context_->ClearRenderTargetView(rtv_.Get(), hasFrame_ ? videoClear : idleClear);

    if (hasFrame_ && uploadSrv_ && uploadWidth_ > 0 && uploadHeight_ > 0) {
        D3D11_VIEWPORT vp{};
        vp.MinDepth = 0.0f;
        vp.MaxDepth = 1.0f;
        if (stretchToFill_.load()) {
            vp.TopLeftX = 0.0f;
            vp.TopLeftY = 0.0f;
            vp.Width = static_cast<float>(targetWidth_);
            vp.Height = static_cast<float>(targetHeight_);
        } else {
            const float srcAspect =
                static_cast<float>(uploadWidth_) / static_cast<float>(uploadHeight_);
            const float dstAspect =
                static_cast<float>(targetWidth_) / static_cast<float>(targetHeight_);
            if (srcAspect > dstAspect) {
                vp.Width = static_cast<float>(targetWidth_);
                vp.Height = vp.Width / srcAspect;
                vp.TopLeftX = 0.0f;
                vp.TopLeftY = (static_cast<float>(targetHeight_) - vp.Height) * 0.5f;
            } else {
                vp.Height = static_cast<float>(targetHeight_);
                vp.Width = vp.Height * srcAspect;
                vp.TopLeftX = (static_cast<float>(targetWidth_) - vp.Width) * 0.5f;
                vp.TopLeftY = 0.0f;
            }
        }
        context_->RSSetViewports(1, &vp);
        context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context_->IASetInputLayout(nullptr);
        context_->VSSetShader(vs_.Get(), nullptr, 0);
        context_->PSSetShader(ps_.Get(), nullptr, 0);
        ID3D11ShaderResourceView *srvs[] = {uploadSrv_.Get()};
        context_->PSSetShaderResources(0, 1, srvs);
        ID3D11SamplerState *samps[] = {
            smoothScaling_.load() ? linearSampler_.Get() : pointSampler_.Get()
        };
        context_->PSSetSamplers(0, 1, samps);
        context_->Draw(3, 0);
        ID3D11ShaderResourceView *nullSrv[] = {nullptr};
        context_->PSSetShaderResources(0, 1, nullSrv);
    }

    swapChain_->Present(0, 0);
}

void D3D11VideoSink::workerLoop()
{
    drawAndPresent();
    for (;;) {
        Frame frame;
        bool doResize = false;
        int nextW = 0;
        int nextH = 0;
        bool doClear = false;
        {
            std::unique_lock lock(mutex_);
            cv_.wait(lock, [this]() {
                return stopping_ || pendingFrame_ || resizeRequested_ || clearRequested_;
            });
            if (stopping_) return;
            if (resizeRequested_) {
                doResize = true;
                nextW = pendingWidth_;
                nextH = pendingHeight_;
                resizeRequested_ = false;
            }
            if (clearRequested_) {
                doClear = true;
                clearRequested_ = false;
            }
            if (pendingFrame_) {
                frame = std::move(pendingFrame_);
                pendingFrame_ = nullptr;
            }
        }

        if (doResize && (nextW != targetWidth_ || nextH != targetHeight_)) {
            targetWidth_ = nextW;
            targetHeight_ = nextH;
            if (context_) {
                context_->OMSetRenderTargets(0, nullptr, nullptr);
                context_->Flush();
            }
            rtv_.Reset();
            if (SUCCEEDED(swapChain_->ResizeBuffers(
                    0, static_cast<UINT>(nextW), static_cast<UINT>(nextH),
                    DXGI_FORMAT_UNKNOWN, 0))) {
                ensureRenderTarget();
            }
        }
        if (doClear) {
            hasFrame_ = false;
            foreignStaging_.Reset();
            foreignContext_.Reset();
            foreignDevice_.Reset();
        }
        if (frame) {
            try {
                if (uploadFrame(frame)) {
                    hasFrame_ = true;
                }
            } catch (...) {
            }
        }
        drawAndPresent();
    }
}

} // namespace remote::media
