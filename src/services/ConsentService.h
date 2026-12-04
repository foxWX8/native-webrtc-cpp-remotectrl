#pragma once

#include "core/EventLoop.h"
#include "services/SettingsService.h"
#include "signaling/Protocol.h"

#include <nlohmann/json.hpp>

#include <functional>
#include <optional>
#include <string>

namespace remote::services {

struct PendingConsentRequest
{
    std::string inviteId;
    std::string callerId;
    std::string controllerName;
    remote::signaling::SessionPermissions requestedPermissions;
    int64_t expiresAtMs = 0;

    nlohmann::json toJson() const
    {
        const int64_t rem = (std::max)(
            int64_t{0}, (expiresAtMs - remote::core::nowMs() + 999) / 1000);
        return {
            {"inviteId", inviteId},
            {"callerId", callerId},
            {"controllerName", controllerName},
            {"permissions", requestedPermissions.toJson()},
            {"remainingSeconds", rem}
        };
    }
};

class ConsentService final
{
public:
    using DecisionCallback = std::function<void(
        bool approved,
        const std::string &inviteId,
        const std::string &callerId,
        const remote::signaling::SessionPermissions &granted,
        const std::string &rejectReason)>;
    using PromptCallback = std::function<void(const nlohmann::json &promptOrNull)>;

    ConsentService(remote::core::EventLoop &loop, SettingsService &settings);

    void setCallbacks(PromptCallback onPrompt, DecisionCallback onDecision);

    void requestConsent(
        const std::string &inviteId,
        const std::string &callerId,
        const std::string &controllerName,
        const remote::signaling::SessionPermissions &requested,
        const std::string &accessKey = {});

    std::string generateWebAccessKey(int64_t ttlMs = 30 * 60 * 1000);
    bool verifyWebAccessKey(const std::string &candidate) const;

    bool respond(
        const std::string &inviteId,
        bool approved,
        bool rememberTrustedDevice);

    void cancelPending();
    bool hasPending() const noexcept { return pending_.has_value(); }
    nlohmann::json pendingJson() const;

private:
    remote::core::EventLoop &loop_;
    SettingsService &settings_;
    PromptCallback onPrompt_;
    DecisionCallback onDecision_;
    std::optional<PendingConsentRequest> pending_;
    remote::core::EventLoop::TaskId timeoutTimer_ = 0;
    std::string webAccessKey_;
    int64_t webAccessExpiresAtMs_ = 0;
};

} // namespace remote::services
