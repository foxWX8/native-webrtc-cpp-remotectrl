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
#include <audioclientactivationparams.h>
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

// Agile COM completion handler required by Windows ActivateAudioInterfaceAsync
class ProcessLoopbackCompletionHandler final
    : public IActivateAudioInterfaceCompletionHandler
{
public:
    ProcessLoopbackCompletionHandler()
        : completedEvent_(CreateEventW(nullptr, TRUE, FALSE, nullptr))
    {
    }

    ~ProcessLoopbackCompletionHandler()
    {
        if (completedEvent_) CloseHandle(completedEvent_);
        releaseCom(audioClient_);
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) override
    {
        if (!ppv) return E_POINTER;
        if (riid == __uuidof(IUnknown)
            || riid == __uuidof(IActivateAudioInterfaceCompletionHandler)
            || riid == __uuidof(IAgileObject)) {
            *ppv = static_cast<IActivateAudioInterfaceCompletionHandler *>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override
    {
        return static_cast<ULONG>(refCount_.fetch_add(1) + 1);
    }

    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG next = static_cast<ULONG>(refCount_.fetch_sub(1) - 1);
        if (next == 0) delete this;
        return next;
    }

    HRESULT STDMETHODCALLTYPE ActivateCompleted(
        IActivateAudioInterfaceAsyncOperation *op) override
    {
        HRESULT activateHr = E_FAIL;
        IUnknown *activatedUnk = nullptr;
        if (op && SUCCEEDED(op->GetActivateResult(&activateHr, &activatedUnk))
            && SUCCEEDED(activateHr) && activatedUnk) {
            activateHr = activatedUnk->QueryInterface(
                __uuidof(IAudioClient), reinterpret_cast<void **>(&audioClient_));
        }
        releaseCom(activatedUnk);
        resultHr_ = activateHr;
        if (completedEvent_) SetEvent(completedEvent_);
        return S_OK;
    }

    bool wait(DWORD timeoutMs) const
    {
        return completedEvent_
            && WaitForSingleObject(completedEvent_, timeoutMs) == WAIT_OBJECT_0;
    }

    HRESULT resultHr() const noexcept { return resultHr_; }

    IAudioClient *detachAudioClient() noexcept
    {
        IAudioClient *out = audioClient_;
        audioClient_ = nullptr;
        return out;
    }

private:
    std::atomic<long> refCount_{1};
    HANDLE completedEvent_ = nullptr;
    HRESULT resultHr_ = E_FAIL;
    IAudioClient *audioClient_ = nullptr;
};

// OBS / Discord style Process-Exclude Loopback (Windows 10 Build 20348+ / Windows 11):
// Captures ALL system audio EXCEPT our own RemoteCtrl_rtc.exe process tree so
// incoming WebRTC voice chat played locally is NEVER looped back as echo!
bool activateProcessExcludeLoopback(
    IAudioClient *&outClient, WAVEFORMATEX &outFormat)
{
    outClient = nullptr;
    AUDIOCLIENT_ACTIVATION_PARAMS params{};
    params.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
    params.ProcessLoopbackParams.TargetProcessId = GetCurrentProcessId();
    params.ProcessLoopbackParams.ProcessLoopbackMode =
        PROCESS_LOOPBACK_MODE_EXCLUDE_TARGET_PROCESS_TREE;

    PROPVARIANT activateParams{};
    activateParams.vt = VT_BLOB;
    activateParams.blob.cbSize = sizeof(params);
    activateParams.blob.pBlobData = reinterpret_cast<BYTE *>(&params);

    auto *handler = new ProcessLoopbackCompletionHandler();
    IActivateAudioInterfaceAsyncOperation *asyncOp = nullptr;
    HRESULT hr = ActivateAudioInterfaceAsync(
        VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK,
        __uuidof(IAudioClient),
        &activateParams,
        handler,
        &asyncOp);

    bool ok = false;
    if (SUCCEEDED(hr) && handler->wait(1500) && SUCCEEDED(handler->resultHr())) {
        outClient = handler->detachAudioClient();
        if (outClient) {
            outFormat = {};
            outFormat.wFormatTag = WAVE_FORMAT_PCM;
            outFormat.nChannels = 2;
            outFormat.nSamplesPerSec = 48000;
            outFormat.wBitsPerSample = 16;
            outFormat.nBlockAlign = outFormat.nChannels * (outFormat.wBitsPerSample / 8);
            outFormat.nAvgBytesPerSec = outFormat.nSamplesPerSec * outFormat.nBlockAlign;
            outFormat.cbSize = 0;
            ok = true;
        }
    }
    releaseCom(asyncOp);
    handler->Release();
    return ok;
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
    WAVEFORMATEX processLoopbackFmt{};
    bool ownsMixFormat = false;
    HANDLE sampleEvent = nullptr;

    // 1. Prefer OBS-style Process-Exclude Loopback (excludes RemoteCtrl_rtc.exe's own
    //    voice-chat playback at the Windows kernel mixer level -> zero voice echo!).
    HRESULT result = E_FAIL;
    bool useEventCallback = true;
    if (activateProcessExcludeLoopback(audioClient, processLoopbackFmt)) {
        mixFormat = &processLoopbackFmt;
        ownsMixFormat = false;
        result = audioClient->Initialize(
            AUDCLNT_SHAREMODE_SHARED,
            AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
            200'000, 0, mixFormat, nullptr);
        if (FAILED(result)) {
            useEventCallback = false;
            result = audioClient->Initialize(
                AUDCLNT_SHAREMODE_SHARED,
                AUDCLNT_STREAMFLAGS_LOOPBACK,
                200'000, 0, mixFormat, nullptr);
        }
        if (FAILED(result)) {
            releaseCom(audioClient);
            mixFormat = nullptr;
        }
    }

    // 2. Graceful fallback to standard global WASAPI loopback on older Windows 10 builds
    if (FAILED(result)) {
        useEventCallback = true;
        result = CoCreateInstance(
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
            ownsMixFormat = SUCCEEDED(result) && (mixFormat != nullptr);
        }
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
    if (ownsMixFormat && mixFormat) {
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
