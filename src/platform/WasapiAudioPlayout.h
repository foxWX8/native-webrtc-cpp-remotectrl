#pragma once

#include <atomic>
#include <cstdint>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

namespace remote::platform {

// Low-latency Windows WASAPI shared-mode PCM audio playout for remote system audio.
// Completely independent of libwebrtc's AudioSendStream so zero race conditions can occur.
class WasapiAudioPlayout final
{
public:
    WasapiAudioPlayout() = default;
    ~WasapiAudioPlayout();

    WasapiAudioPlayout(const WasapiAudioPlayout &) = delete;
    WasapiAudioPlayout &operator=(const WasapiAudioPlayout &) = delete;

    bool start();
    void stop();
    void setMuted(bool muted) noexcept { muted_.store(muted, std::memory_order_relaxed); }
    bool muted() const noexcept { return muted_.load(std::memory_order_relaxed); }

    void pushPcm(const int16_t *interleaved, int sampleRate, int channels, size_t frames);

private:
    void playoutLoop();

    std::mutex lifecycleMutex_;
    bool threadStarted_ = false;
    std::atomic_bool stopRequested_{false};
    std::atomic_bool running_{false};
    std::atomic_bool muted_{false};
    std::thread worker_;

    std::mutex queueMutex_;
    // Stereo float32 frames resampled to device mix rate (pairs of L, R)
    std::deque<float> fifo_;
    bool primed_ = false;
    float lastL_ = 0.0f;
    float lastR_ = 0.0f;
    std::atomic<int> deviceSampleRate_{48000};
};

} // namespace remote::platform
