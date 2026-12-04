#pragma once

#include "core/Types.h"

#include <nlohmann/json.hpp>

#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace remote::core {

struct LogEntry
{
    std::string time;
    std::string level;   // "info", "success", "warning", "error"
    std::string module;
    std::string title;
    std::string detail;

    nlohmann::json toJson() const
    {
        return {
            {"time", time},
            {"level", level},
            {"module", module},
            {"title", title},
            {"detail", detail}
        };
    }
};

class Logger final
{
public:
    using Listener = std::function<void(const LogEntry &)>;

    void setListener(Listener listener)
    {
        std::lock_guard lock(mutex_);
        listener_ = std::move(listener);
    }

    void log(
        std::string level,
        std::string module,
        std::string title,
        std::string detail = {})
    {
        LogEntry entry{
            formatLocalTime("%H:%M:%S"),
            std::move(level),
            std::move(module),
            std::move(title),
            std::move(detail)
        };
        Listener cb;
        {
            std::lock_guard lock(mutex_);
            entries_.push_front(entry);
            while (entries_.size() > kMaxEntries) {
                entries_.pop_back();
            }
            cb = listener_;
        }
        if (cb) {
            cb(entry);
        }
    }

    void info(std::string module, std::string title, std::string detail = {})
    {
        log("info", std::move(module), std::move(title), std::move(detail));
    }

    void success(std::string module, std::string title, std::string detail = {})
    {
        log("success", std::move(module), std::move(title), std::move(detail));
    }

    void warn(std::string module, std::string title, std::string detail = {})
    {
        log("warning", std::move(module), std::move(title), std::move(detail));
    }

    void error(std::string module, std::string title, std::string detail = {})
    {
        log("error", std::move(module), std::move(title), std::move(detail));
    }

    nlohmann::json recentJson(size_t limit = 100) const
    {
        std::lock_guard lock(mutex_);
        nlohmann::json arr = nlohmann::json::array();
        const size_t n = (std::min)(limit, entries_.size());
        for (size_t i = 0; i < n; ++i) {
            arr.push_back(entries_[i].toJson());
        }
        return arr;
    }

private:
    static constexpr size_t kMaxEntries = 200;
    mutable std::mutex mutex_;
    std::deque<LogEntry> entries_;
    Listener listener_;
};

} // namespace remote::core
