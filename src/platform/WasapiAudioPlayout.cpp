#include "WasapiAudioPlayout.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <audioclient.h>
#include <ks.h>
#include <ksmedia.h>
#include <mmdeviceapi.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstring>

namespace remote::platform {
namespace {

#ifdef _WIN32
template<typename T>
void safeRelease(T *&p)
{
    if (p) {
        p->Release();
        p = nullptr;
    }
}

bool isFloatMix(const WAVEFORMATEX *fmt)
{
    if (!fmt) return false;
    if (fmt->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) return true;
    if (fmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE
        && fmt->cbSize >= sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX)) {
        const auto *ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE *>(fmt);
        return IsEqualGUID(ext->SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT);
    }
    return false;
}
#endif

} // namespace

WasapiAudioPlayout::~WasapiAudioPlayout()
{
    stop();
}

bool WasapiAudioPlayout::start()
{
    if (running_.load()) return true;
    stop();
    stopRequested_.store(false);
    worker_ = std::thread(&WasapiAudioPlayout::playoutLoop, this);
    return true;
}

void WasapiAudioPlayout::stop()
{
    stopRequested_.store(true);
    if (worker_.joinable()) {
        worker_.join();
    }
    running_.store(false);
    std::lock_guard lock(queueMutex_);
    fifo_.clear();
}

void WasapiAudioPlayout::pushPcm(
    const int16_t *interleaved, int sampleRate, int channels, size_t frames)
{
    if (!interleaved || frames == 0 || sampleRate <= 0 || muted_.load(std::memory_order_relaxed)) {
        return;
    }
    if (!running_.load(std::memory_order_relaxed)) {
        start();
    }

    const int dstRate = (std::max)(8000, deviceSampleRate_.load(std::memory_order_relaxed));
    const double ratio = static_cast<double>(sampleRate) / static_cast<double>(dstRate);
    const size_t outFrames = (std::max)(size_t{1}, static_cast<size_t>(std::lround(frames / ratio)));

    std::lock_guard lock(queueMutex_);
    // Cap jitter buffer at ~160ms so audio never builds up lag during video editing!
    const size_t maxFloats = static_cast<size_t>(dstRate) * 2 * 160 / 1000;
    if (fifo_.size() > maxFloats) {
        const size_t trimCount = fifo_.size() - (maxFloats / 2);
        fifo_.erase(fifo_.begin(), fifo_.begin() + static_cast<std::ptrdiff_t>(trimCount));
    }

    constexpr float kScale = 1.0f / 32768.0f;
    for (size_t i = 0; i < outFrames; ++i) {
        const double srcPos = i * ratio;
        const size_t idx0 = (std::min)(frames - 1, static_cast<size_t>(srcPos));
        const size_t idx1 = (std::min)(frames - 1, idx0 + 1);
        const float frac = static_cast<float>(srcPos - static_cast<double>(idx0));

        float l0 = 0.0f, r0 = 0.0f, l1 = 0.0f, r1 = 0.0f;
        if (channels >= 2) {
            l0 = interleaved[idx0 * 2] * kScale;
            r0 = interleaved[idx0 * 2 + 1] * kScale;
            l1 = interleaved[idx1 * 2] * kScale;
            r1 = interleaved[idx1 * 2 + 1] * kScale;
        } else {
            l0 = r0 = interleaved[idx0] * kScale;
            l1 = r1 = interleaved[idx1] * kScale;
        }
        fifo_.push_back(l0 + (l1 - l0) * frac);
        fifo_.push_back(r0 + (r1 - r0) * frac);
    }
}

void WasapiAudioPlayout::playoutLoop()
{
#ifdef _WIN32
    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool uninitCom = SUCCEEDED(comHr);

    IMMDeviceEnumerator *enumerator = nullptr;
    IMMDevice *device = nullptr;
    IAudioClient *client = nullptr;
    IAudioRenderClient *render = nullptr;
    WAVEFORMATEX *mixFmt = nullptr;
    UINT32 bufferFrames = 0;

    HRESULT hr = CoCreateInstance(
        __uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
        __uuidof(IMMDeviceEnumerator), reinterpret_cast<void **>(&enumerator));
    if (SUCCEEDED(hr)) {
        hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device);
    }
    if (SUCCEEDED(hr)) {
        hr = device->Activate(
            __uuidof(IAudioClient), CLSCTX_ALL, nullptr,
            reinterpret_cast<void **>(&client));
    }
    if (SUCCEEDED(hr)) {
        hr = client->GetMixFormat(&mixFmt);
    }
    if (SUCCEEDED(hr) && mixFmt) {
        deviceSampleRate_.store(static_cast<int>(mixFmt->nSamplesPerSec), std::memory_order_relaxed);
        hr = client->Initialize(
            AUDCLNT_SHAREMODE_SHARED, 0,
            400'000, // 40 ms shared buffer
            0, mixFmt, nullptr);
    }
    if (SUCCEEDED(hr)) {
        hr = client->GetBufferSize(&bufferFrames);
    }
    if (SUCCEEDED(hr)) {
        hr = client->GetService(
            __uuidof(IAudioRenderClient), reinterpret_cast<void **>(&render));
    }
    if (SUCCEEDED(hr)) {
        hr = client->Start();
    }

    if (SUCCEEDED(hr) && mixFmt && render && bufferFrames > 0) {
        running_.store(true);
        const int outChannels = (std::max)(1, static_cast<int>(mixFmt->nChannels));
        const bool isFloat = isFloatMix(mixFmt);
        const int bits = mixFmt->wBitsPerSample;

        while (!stopRequested_.load()) {
            UINT32 padding = 0;
            if (FAILED(client->GetCurrentPadding(&padding))) {
                Sleep(10);
                continue;
            }
            const UINT32 avail = (bufferFrames > padding) ? (bufferFrames - padding) : 0;
            if (avail < 240) {
                Sleep(5);
                continue;
            }

            BYTE *dst = nullptr;
            if (FAILED(render->GetBuffer(avail, &dst)) || !dst) {
                Sleep(5);
                continue;
            }

            const bool muteNow = muted_.load(std::memory_order_relaxed);
            std::vector<float> chunk;
            {
                std::lock_guard lock(queueMutex_);
                const size_t wanted = static_cast<size_t>(avail) * 2;
                const size_t take = (std::min)(wanted, fifo_.size());
                chunk.reserve(wanted);
                for (size_t i = 0; i < take; ++i) {
                    chunk.push_back(fifo_.front());
                    fifo_.pop_front();
                }
                while (chunk.size() < wanted) {
                    chunk.push_back(0.0f);
                }
            }

            if (muteNow) {
                std::memset(dst, 0, static_cast<size_t>(avail) * mixFmt->nBlockAlign);
            } else if (isFloat && bits == 32) {
                auto *fDst = reinterpret_cast<float *>(dst);
                for (UINT32 f = 0; f < avail; ++f) {
                    const float l = chunk[f * 2];
                    const float r = chunk[f * 2 + 1];
                    for (int ch = 0; ch < outChannels; ++ch) {
                        fDst[f * outChannels + ch] = (ch == 0) ? l : (ch == 1 ? r : 0.0f);
                    }
                }
            } else if (bits == 16) {
                auto *sDst = reinterpret_cast<int16_t *>(dst);
                for (UINT32 f = 0; f < avail; ++f) {
                    const int16_t l = static_cast<int16_t>(std::clamp(chunk[f * 2] * 32767.0f, -32768.0f, 32767.0f));
                    const int16_t r = static_cast<int16_t>(std::clamp(chunk[f * 2 + 1] * 32767.0f, -32768.0f, 32767.0f));
                    for (int ch = 0; ch < outChannels; ++ch) {
                        sDst[f * outChannels + ch] = (ch == 0) ? l : (ch == 1 ? r : 0);
                    }
                }
            } else {
                std::memset(dst, 0, static_cast<size_t>(avail) * mixFmt->nBlockAlign);
            }

            render->ReleaseBuffer(avail, 0);
        }
        client->Stop();
    }

    running_.store(false);
    if (mixFmt) CoTaskMemFree(mixFmt);
    safeRelease(render);
    safeRelease(client);
    safeRelease(device);
    safeRelease(enumerator);
    if (uninitCom) CoUninitialize();
#endif
}

} // namespace remote::platform
