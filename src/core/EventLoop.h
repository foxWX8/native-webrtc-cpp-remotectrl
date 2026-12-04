#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>

#include "core/Types.h"

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <vector>

namespace remote::core {

inline constexpr UINT kWmEventLoopWake = WM_APP + 120;

// Unified main-thread event loop + delayed task scheduler.
// Works seamlessly with either a Win32 HWND message loop or headless tests.
class EventLoop final
{
public:
    using TaskId = uint64_t;

    void attachWindow(HWND hwnd)
    {
        std::lock_guard lock(mutex_);
        hwnd_ = hwnd;
        if (hwnd_ && (!immediate_.empty() || !timers_.empty())) {
            PostMessageW(hwnd_, kWmEventLoopWake, 0, 0);
        }
    }

    void post(std::function<void()> task)
    {
        if (!task) return;
        HWND target = nullptr;
        {
            std::lock_guard lock(mutex_);
            immediate_.push_back(std::move(task));
            target = hwnd_;
        }
        if (target) {
            PostMessageW(target, kWmEventLoopWake, 0, 0);
        } else {
            cv_.notify_one();
        }
    }

    TaskId postDelayed(int64_t delayMs, std::function<void()> task)
    {
        if (!task) return 0;
        TaskId id = 0;
        HWND target = nullptr;
        {
            std::lock_guard lock(mutex_);
            id = ++nextTimerId_;
            timers_.push_back({
                id,
                nowMs() + (std::max)(int64_t{0}, delayMs),
                0,
                std::move(task),
                false
            });
            target = hwnd_;
        }
        if (target) {
            PostMessageW(target, kWmEventLoopWake, 0, 0);
        } else {
            cv_.notify_one();
        }
        return id;
    }

    TaskId setInterval(int64_t intervalMs, std::function<void()> task)
    {
        if (!task || intervalMs <= 0) return 0;
        TaskId id = 0;
        {
            std::lock_guard lock(mutex_);
            id = ++nextTimerId_;
            timers_.push_back({
                id,
                nowMs() + intervalMs,
                intervalMs,
                std::move(task),
                false
            });
        }
        return id;
    }

    void cancelTimer(TaskId id)
    {
        if (id == 0) return;
        std::lock_guard lock(mutex_);
        for (auto &t : timers_) {
            if (t.id == id) {
                t.cancelled = true;
            }
        }
    }

    // Drain ready immediate tasks and expired timers on the owning thread.
    void poll()
    {
        std::deque<std::function<void()>> batch;
        std::vector<std::function<void()>> dueTimers;
        const int64_t now = nowMs();
        {
            std::lock_guard lock(mutex_);
            batch.swap(immediate_);
            for (auto it = timers_.begin(); it != timers_.end();) {
                if (it->cancelled) {
                    it = timers_.erase(it);
                    continue;
                }
                if (now >= it->dueMs) {
                    dueTimers.push_back(it->task);
                    if (it->intervalMs > 0) {
                        it->dueMs = now + it->intervalMs;
                        ++it;
                    } else {
                        it = timers_.erase(it);
                    }
                } else {
                    ++it;
                }
            }
        }

        while (!batch.empty()) {
            auto fn = std::move(batch.front());
            batch.pop_front();
            if (fn) {
                try {
                    fn();
                } catch (...) {
                }
            }
        }
        for (auto &fn : dueTimers) {
            if (fn) {
                try {
                    fn();
                } catch (...) {
                }
            }
        }
    }

    void waitAndPoll(int maxWaitMs)
    {
        {
            std::unique_lock lock(mutex_);
            cv_.wait_for(
                lock, std::chrono::milliseconds(maxWaitMs),
                [this]() { return !immediate_.empty(); });
        }
        poll();
    }

private:
    struct TimerItem
    {
        TaskId id = 0;
        int64_t dueMs = 0;
        int64_t intervalMs = 0;
        std::function<void()> task;
        bool cancelled = false;
    };

    std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<std::function<void()>> immediate_;
    std::vector<TimerItem> timers_;
    TaskId nextTimerId_ = 0;
    HWND hwnd_ = nullptr;
};

} // namespace remote::core
