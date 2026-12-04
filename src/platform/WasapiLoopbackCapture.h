#pragma once

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>

#include "rtc_audio_source.h"

class WasapiLoopbackCapture
{
public:
    explicit WasapiLoopbackCapture(
        libwebrtc::scoped_refptr<libwebrtc::RTCAudioSource> source);
    ~WasapiLoopbackCapture();

    bool start();
    void stop();
    bool running() const;

private:
    void captureLoop();

    libwebrtc::scoped_refptr<libwebrtc::RTCAudioSource> source_;
    std::atomic_bool stopRequested_{false};
    std::atomic_bool running_{false};
    std::thread captureThread_;
    std::mutex initializationMutex_;
    std::condition_variable initializationCondition_;
    bool initializationComplete_ = false;
    bool initializationSucceeded_ = false;
};
