#include "ConsentService.h"
#include "signaling/PortableCrypto.h"

namespace remote::services {

ConsentService::ConsentService(
    remote::core::EventLoop &loop, SettingsService &settings)
    : loop_(loop), settings_(settings)
{
}

void ConsentService::setCallbacks(
    PromptCallback onPrompt, DecisionCallback onDecision)
{
    onPrompt_ = std::move(onPrompt);
    onDecision_ = std::move(onDecision);
}

void ConsentService::requestConsent(
    const std::string &inviteId,
    const std::string &callerId,
    const std::string &controllerName,
    const remote::signaling::SessionPermissions &requested,
    const std::string &accessKey)
{
    cancelPending();

    remote::signaling::SessionPermissions effective = requested;
    effective.input = effective.input && settings_.allowInputByDefault();
    effective.clipboard =
        effective.clipboard && settings_.allowClipboardByDefault();

    // If caller presented a valid temporary web share link key, grant session (including input if default or web link!)
    const bool validWebKey = verifyWebAccessKey(accessKey);
    if (validWebKey) {
        effective.screen = true;
        effective.input = requested.input;
        effective.clipboard = requested.clipboard;
        effective.file = requested.file;
    }

    // Auto-approve if valid web share link key, trusted whitelist, or unattended mode
    if (validWebKey || settings_.unattendedAutoAccept() || settings_.isTrustedDevice(callerId)) {
        if (onDecision_) {
            onDecision_(true, inviteId, callerId, effective, {});
        }
        return;
    }

    PendingConsentRequest req{
        inviteId,
        callerId,
        controllerName.empty() ? callerId : controllerName,
        effective,
        remote::core::nowMs() + remote::signaling::kInviteTimeoutMs
    };
    pending_ = req;

    if (onPrompt_) {
        onPrompt_(pending_->toJson());
    }

    timeoutTimer_ = loop_.postDelayed(
        remote::signaling::kInviteTimeoutMs,
        [this, inviteId]() {
            if (!pending_ || pending_->inviteId != inviteId) return;
            const std::string caller = pending_->callerId;
            pending_.reset();
            timeoutTimer_ = 0;
            if (onPrompt_) onPrompt_(nullptr);
            if (onDecision_) {
                onDecision_(false, inviteId, caller, {}, "timeout");
            }
        });
}

bool ConsentService::respond(
    const std::string &inviteId, bool approved, bool rememberTrustedDevice)
{
    if (!pending_ || (!inviteId.empty() && pending_->inviteId != inviteId)) {
        return false;
    }
    const auto req = *pending_;
    pending_.reset();
    if (timeoutTimer_ != 0) {
        loop_.cancelTimer(timeoutTimer_);
        timeoutTimer_ = 0;
    }
    if (onPrompt_) {
        onPrompt_(nullptr);
    }

    if (approved && rememberTrustedDevice) {
        settings_.addTrustedDevice(req.callerId);
    }

    if (onDecision_) {
        onDecision_(
            approved, req.inviteId, req.callerId,
            req.requestedPermissions,
            approved ? std::string{} : std::string{"declined"});
    }
    return true;
}

void ConsentService::cancelPending()
{
    if (timeoutTimer_ != 0) {
        loop_.cancelTimer(timeoutTimer_);
        timeoutTimer_ = 0;
    }
    if (pending_) {
        pending_.reset();
        if (onPrompt_) onPrompt_(nullptr);
    }
}

nlohmann::json ConsentService::pendingJson() const
{
    return pending_ ? pending_->toJson() : nlohmann::json(nullptr);
}

std::string ConsentService::generateWebAccessKey(int64_t ttlMs)
{
    std::string raw = remote::signaling::portable::generateUuidV4();
    raw.erase(std::remove(raw.begin(), raw.end(), '-'), raw.end());
    webAccessKey_ = raw.substr(0, 12);
    webAccessExpiresAtMs_ = remote::core::nowMs() + ttlMs;
    return webAccessKey_;
}

bool ConsentService::verifyWebAccessKey(const std::string &candidate) const
{
    if (candidate.empty() || webAccessKey_.empty()) {
        return false;
    }
    if (remote::core::nowMs() > webAccessExpiresAtMs_) {
        return false;
    }
    return remote::signaling::portable::constantTimeEquals(candidate, webAccessKey_);
}

} // namespace remote::services
