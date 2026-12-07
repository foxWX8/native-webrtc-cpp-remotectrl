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
    std::lock_guard lock(lifecycleMutex_);
    if (threadStarted_) return true;
    stopRequested_.store(false);
    threadStarted_ = true;
    worker_ = std::thread(&WasapiAudioPlayout::playoutLoop, this);
    return true;
}

void WasapiAudioPlayout::stop()
{
    std::thread toJoin;
    {
        std::lock_guard lock(lifecycleMutex_);
        stopRequested_.store(true);
        if (worker_.joinable()) {
            toJoin = std::move(worker_);
        }
        threadStarted_ = false;
    }
    if (toJoin.joinable()) {
        toJoin.join();
    }
    running_.store(false);
    std::lock_guard lock(queueMutex_);
    fifo_.clear();
    primed_ = false;
    lastL_ = 0.0f;
    lastR_ = 0.0f;
}

void WasapiAudioPlayout::pushPcm(
    const int16_t *interleaved, int sampleRate, int channels, size_t frames)
{
    if (!interleaved || frames == 0 || sampleRate <= 0 || muted_.load(std::memory_order_relaxed)) {
        return;
    }
    start();

    const int dstRate = (std::max)(8000, deviceSampleRate_.load(std::memory_order_relaxed));
    const double ratio = static_cast<double>(sampleRate) / static_cast<double>(dstRate);
    const size_t outFrames = (std::max)(size_t{1}, static_cast<size_t>(std::lround(frames / ratio)));

    std::lock_guard lock(queueMutex_);
    // Cap jitter buffer at ~200ms so audio stays lip-synced during video editing.
    // Always trim an EVEN count of floats so Left/Right stereo channels never swap!
    const size_t maxFloats = (static_cast<size_t>(dstRate) * 2 * 200 / 1000) & ~size_t{1};
    const size_t targetFloats = (static_cast<size_t>(dstRate) * 2 * 60 / 1000) & ~size_t{1};
    if (fifo_.size() > maxFloats) {
        const size_t trimCount = (fifo_.size() - targetFloats) & ~size_t{1};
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
            600'000, // 60 ms shared buffer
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
        const int rate = (std::max)(8000, static_cast<int>(mixFmt->nSamplesPerSec));
        const size_t prefillFloats = (static_cast<size_t>(rate) * 2 * 40 / 1000) & ~size_t{1}; // 40ms jitter buffer
        const UINT32 lowWaterFrames = static_cast<UINT32>((std::max)(120, rate / 100)); // 10ms

        while (!stopRequested_.load()) {
            UINT32 padding = 0;
            if (FAILED(client->GetCurrentPadding(&padding))) {
                Sleep(5);
                continue;
            }
            const UINT32 avail = (bufferFrames > padding) ? (bufferFrames - padding) : 0;
            if (avail < 120) {
                Sleep(3);
                continue;
            }

            const bool muteNow = muted_.load(std::memory_order_relaxed);
            std::vector<float> chunk;
            UINT32 framesToWrite = 0;
            bool fadeOutUnderrun = false;

            {
                std::lock_guard lock(queueMutex_);
                if (muteNow) {
                    fifo_.clear();
                    primed_ = false;
                } else {
                    if (!primed_ && fifo_.size() >= prefillFloats) {
                        primed_ = true;
                    }
                    const size_t availFifoFrames = fifo_.size() / 2;
                    if (primed_ && availFifoFrames > 0) {
                        framesToWrite = static_cast<UINT32>(
                            (std::min)(static_cast<size_t>(avail), availFifoFrames));
                        // If hardware still has >10ms queued and we only have a tiny fragment, wait for next packet
                        if (framesToWrite < 120 && padding >= lowWaterFrames) {
                            framesToWrite = 0;
                        } else {
                            chunk.resize(static_cast<size_t>(framesToWrite) * 2);
                            for (size_t i = 0; i < chunk.size(); ++i) {
                                chunk[i] = fifo_.front();
                                fifo_.pop_front();
                            }
                            lastL_ = chunk[chunk.size() - 2];
                            lastR_ = chunk[chunk.size() - 1];
                        }
                    } else if (padding < lowWaterFrames) {
                        // Hardware buffer is nearly empty & no packet ready: write a short smooth
                        // fade-to-zero slice instead of hard zero-padding the whole buffer!
                        framesToWrite = (std::min)(avail, lowWaterFrames);
                        fadeOutUnderrun = true;
                        primed_ = false;
                    }
                }
            }

            if (framesToWrite == 0) {
                Sleep(3);
                continue;
            }

            BYTE *dst = nullptr;
            if (FAILED(render->GetBuffer(framesToWrite, &dst)) || !dst) {
                Sleep(3);
                continue;
            }

            if (muteNow) {
                std::memset(dst, 0, static_cast<size_t>(framesToWrite) * mixFmt->nBlockAlign);
            } else if (fadeOutUnderrun) {
                if (isFloat && bits == 32) {
                    auto *fDst = reinterpret_cast<float *>(dst);
                    const UINT32 ramp = (std::min)(framesToWrite, UINT32{96});
                    for (UINT32 f = 0; f < framesToWrite; ++f) {
                        const float g = (f < ramp) ? (1.0f - static_cast<float>(f + 1) / static_cast<float>(ramp)) : 0.0f;
                        const float l = lastL_ * g;
                        const float r = lastR_ * g;
                        for (int ch = 0; ch < outChannels; ++ch) {
                            fDst[f * outChannels + ch] = (ch == 0) ? l : (ch == 1 ? r : 0.0f);
                        }
                    }
                } else {
                    std::memset(dst, 0, static_cast<size_t>(framesToWrite) * mixFmt->nBlockAlign);
                }
                lastL_ = 0.0f;
                lastR_ = 0.0f;
            } else if (isFloat && bits == 32) {
                auto *fDst = reinterpret_cast<float *>(dst);
                for (UINT32 f = 0; f < framesToWrite; ++f) {
                    const float l = chunk[f * 2];
                    const float r = chunk[f * 2 + 1];
                    for (int ch = 0; ch < outChannels; ++ch) {
                        fDst[f * outChannels + ch] = (ch == 0) ? l : (ch == 1 ? r : 0.0f);
                    }
                }
            } else if (bits == 16) {
                auto *sDst = reinterpret_cast<int16_t *>(dst);
                for (UINT32 f = 0; f < framesToWrite; ++f) {
                    const int16_t l = static_cast<int16_t>(std::clamp(chunk[f * 2] * 32767.0f, -32768.0f, 32767.0f));
                    const int16_t r = static_cast<int16_t>(std::clamp(chunk[f * 2 + 1] * 32767.0f, -32768.0f, 32767.0f));
                    for (int ch = 0; ch < outChannels; ++ch) {
                        sDst[f * outChannels + ch] = (ch == 0) ? l : (ch == 1 ? r : 0);
                    }
                }
            } else {
                std::memset(dst, 0, static_cast<size_t>(framesToWrite) * mixFmt->nBlockAlign);
            }

            render->ReleaseBuffer(framesToWrite, 0);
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
