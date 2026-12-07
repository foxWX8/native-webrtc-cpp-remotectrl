#include "WasapiLoopbackCapture.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <Windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <ks.h>
#include <ksmedia.h>
#endif

WasapiLoopbackCapture::WasapiLoopbackCapture(
    libwebrtc::scoped_refptr<libwebrtc::RTCAudioSource> source)
    : source_(std::move(source))
{
}

WasapiLoopbackCapture::WasapiLoopbackCapture(PcmCallback onPcm)
    : onPcm_(std::move(onPcm))
{
}

WasapiLoopbackCapture::~WasapiLoopbackCapture()
{
    stop();
}

bool WasapiLoopbackCapture::start()
{
    if (!source_ && !onPcm_) {
        return false;
    }
    if (captureThread_.joinable()) {
        if (running_.load()) {
            return true;
        }
        captureThread_.join();
    }
    {
        std::lock_guard lock(initializationMutex_);
        initializationComplete_ = false;
        initializationSucceeded_ = false;
    }
    stopRequested_.store(false);
    captureThread_ =
        std::thread(&WasapiLoopbackCapture::captureLoop, this);
    std::unique_lock lock(initializationMutex_);
    const bool initialized = initializationCondition_.wait_for(
        lock, std::chrono::seconds(2),
        [this]() { return initializationComplete_; });
    return initialized && initializationSucceeded_;
}

void WasapiLoopbackCapture::stop()
{
    stopRequested_.store(true);
    if (captureThread_.joinable()) {
        captureThread_.join();
    }
    running_.store(false);
}

bool WasapiLoopbackCapture::running() const
{
    return running_.load();
}

#ifdef _WIN32
namespace {

template<typename T>
void releaseCom(T *&object)
{
    if (object) {
        object->Release();
        object = nullptr;
    }
}

bool isFloatFormat(const WAVEFORMATEX *format)
{
    if (!format) {
        return false;
    }
    if (format->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) {
        return true;
    }
    if (format->wFormatTag == WAVE_FORMAT_EXTENSIBLE
        && format->cbSize >=
               sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX)) {
        const auto *extended =
            reinterpret_cast<const WAVEFORMATEXTENSIBLE *>(format);
        return IsEqualGUID(
            extended->SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT);
    }
    return false;
}

int16_t sampleToInt16(
    const BYTE *sample, int bitsPerSample, bool floatingPoint)
{
    if (floatingPoint && bitsPerSample == 32) {
        float value = 0.0f;
        std::memcpy(&value, sample, sizeof(value));
        value = std::clamp(value, -1.0f, 1.0f);
        return static_cast<int16_t>(
            std::lround(value * 32767.0f));
    }
    if (bitsPerSample == 16) {
        int16_t value = 0;
        std::memcpy(&value, sample, sizeof(value));
        return value;
    }
    if (bitsPerSample == 24) {
        int32_t value =
            static_cast<int32_t>(sample[0])
            | (static_cast<int32_t>(sample[1]) << 8)
            | (static_cast<int32_t>(sample[2]) << 16);
        if (value & 0x00800000) {
            value |= static_cast<int32_t>(0xFF000000);
        }
        return static_cast<int16_t>(value >> 8);
    }
    if (bitsPerSample == 32) {
        int32_t value = 0;
        std::memcpy(&value, sample, sizeof(value));
        return static_cast<int16_t>(value >> 16);
    }
    if (bitsPerSample == 8) {
        return static_cast<int16_t>(
            (static_cast<int>(sample[0]) - 128) << 8);
    }
    return 0;
}

} // namespace
#endif

void WasapiLoopbackCapture::captureLoop()
{
#ifndef _WIN32
    {
        std::lock_guard lock(initializationMutex_);
        initializationComplete_ = true;
        initializationSucceeded_ = false;
    }
    initializationCondition_.notify_all();
    return;
#else
    const HRESULT comResult =
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool uninitializeCom = SUCCEEDED(comResult);

    IMMDeviceEnumerator *enumerator = nullptr;
    IMMDevice *device = nullptr;
    IAudioClient *audioClient = nullptr;
    IAudioCaptureClient *captureClient = nullptr;
    WAVEFORMATEX *mixFormat = nullptr;
    HANDLE sampleEvent = nullptr;

    HRESULT result = CoCreateInstance(
        __uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
        __uuidof(IMMDeviceEnumerator),
        reinterpret_cast<void **>(&enumerator));
    if (SUCCEEDED(result)) {
        result = enumerator->GetDefaultAudioEndpoint(
            eRender, eConsole, &device);
    }
    if (SUCCEEDED(result)) {
        result = device->Activate(
            __uuidof(IAudioClient), CLSCTX_ALL, nullptr,
            reinterpret_cast<void **>(&audioClient));
    }
    if (SUCCEEDED(result)) {
        result = audioClient->GetMixFormat(&mixFormat);
    }
    bool useEventCallback = true;
    if (SUCCEEDED(result)) {
        result = audioClient->Initialize(
            AUDCLNT_SHAREMODE_SHARED,
            AUDCLNT_STREAMFLAGS_LOOPBACK
                | AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
            0, 0, mixFormat, nullptr);
        if (FAILED(result)) {
            useEventCallback = false;
            result = audioClient->Initialize(
                AUDCLNT_SHAREMODE_SHARED,
                AUDCLNT_STREAMFLAGS_LOOPBACK,
                200'000, 0, mixFormat, nullptr);
        }
    }
    if (SUCCEEDED(result) && useEventCallback) {
        sampleEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        result = sampleEvent
            ? audioClient->SetEventHandle(sampleEvent)
            : HRESULT_FROM_WIN32(GetLastError());
    }
    if (SUCCEEDED(result)) {
        result = audioClient->GetService(
            __uuidof(IAudioCaptureClient),
            reinterpret_cast<void **>(&captureClient));
    }
    if (SUCCEEDED(result)) {
        result = audioClient->Start();
    }

    const bool initialized =
        SUCCEEDED(result) && mixFormat && (source_ || onPcm_);
    {
        std::lock_guard lock(initializationMutex_);
        initializationComplete_ = true;
        initializationSucceeded_ = initialized;
    }
    initializationCondition_.notify_all();

    if (initialized) {
        running_.store(true);
        const int inputChannels =
            (std::max)(1, static_cast<int>(mixFormat->nChannels));
        const int outputChannels = (std::min)(inputChannels, 2);
        const int sampleRate = static_cast<int>(mixFormat->nSamplesPerSec);
        const size_t chunkFrames = static_cast<size_t>((std::max)(160, sampleRate / 50)); // 20ms chunk
        const int bitsPerSample = mixFormat->wBitsPerSample;
        const int bytesPerSample =
            (std::max)(1, bitsPerSample / 8);
        const int blockAlign =
            (std::max)(1, static_cast<int>(mixFormat->nBlockAlign));
        const int sampleContainerBytes =
            (std::max)(bytesPerSample, blockAlign / inputChannels);
        const bool floatingPoint = isFloatFormat(mixFormat);
        std::vector<int16_t> samples;
        std::vector<int16_t> chunkAccum;
        chunkAccum.reserve(chunkFrames * static_cast<size_t>(outputChannels) * 2);

        while (!stopRequested_.load()) {
            if (useEventCallback && sampleEvent) {
                const DWORD waitResult =
                    WaitForSingleObject(sampleEvent, 100);
                if (waitResult != WAIT_OBJECT_0) {
                    continue;
                }
            } else {
                Sleep(10);
            }

            UINT32 packetFrames = 0;
            while (!stopRequested_.load()
                   && SUCCEEDED(
                       captureClient->GetNextPacketSize(
                           &packetFrames))
                   && packetFrames > 0) {
                BYTE *data = nullptr;
                DWORD flags = 0;
                UINT64 devicePosition = 0;
                UINT64 performancePosition = 0;
                UINT32 frames = 0;
                if (FAILED(captureClient->GetBuffer(
                        &data, &frames, &flags,
                        &devicePosition, &performancePosition))) {
                    break;
                }

                const size_t requiredSamples =
                    static_cast<size_t>(frames)
                    * static_cast<size_t>(outputChannels);
                samples.assign(requiredSamples, 0);
                if (!(flags & AUDCLNT_BUFFERFLAGS_SILENT)
                    && data
                    && bitsPerSample > 0
                    && sampleContainerBytes > 0
                    && blockAlign >=
                           sampleContainerBytes * inputChannels) {
                    for (UINT32 frame = 0; frame < frames; ++frame) {
                        for (int channel = 0;
                             channel < outputChannels; ++channel) {
                            const size_t inputIndex =
                                static_cast<size_t>(frame)
                                    * static_cast<size_t>(blockAlign)
                                + static_cast<size_t>(channel)
                                      * static_cast<size_t>(
                                          sampleContainerBytes);
                            samples[
                                static_cast<size_t>(frame)
                                    * outputChannels
                                + channel] =
                                sampleToInt16(
                                    data + inputIndex,
                                    bitsPerSample,
                                    floatingPoint);
                        }
                    }
                }

                if (onPcm_) {
                    chunkAccum.insert(chunkAccum.end(), samples.begin(), samples.end());
                    const size_t chunkSamples = chunkFrames * static_cast<size_t>(outputChannels);
                    while (chunkAccum.size() >= chunkSamples) {
                        bool nonSilent = false;
                        for (size_t k = 0; k < chunkSamples; ++k) {
                            if (chunkAccum[k] > 8 || chunkAccum[k] < -8) {
                                nonSilent = true;
                                break;
                            }
                        }
                        if (nonSilent) {
                            onPcm_(chunkAccum.data(), sampleRate, outputChannels, chunkFrames);
                        }
                        chunkAccum.erase(
                            chunkAccum.begin(),
                            chunkAccum.begin() + static_cast<std::ptrdiff_t>(chunkSamples));
                    }
                } else if (source_) {
                    source_->CaptureFrame(
                        samples.data(), 16,
                        sampleRate,
                        static_cast<size_t>(outputChannels),
                        static_cast<size_t>(frames));
                }
                captureClient->ReleaseBuffer(frames);
                packetFrames = 0;
            }
        }
        audioClient->Stop();
    }

    running_.store(false);
    if (sampleEvent) {
        CloseHandle(sampleEvent);
    }
    if (mixFormat) {
        CoTaskMemFree(mixFormat);
    }
    releaseCom(captureClient);
    releaseCom(audioClient);
    releaseCom(device);
    releaseCom(enumerator);
    if (uninitializeCom) {
        CoUninitialize();
    }
#endif
}
