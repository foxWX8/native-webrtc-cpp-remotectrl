#include "ConsentService.h"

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
    const remote::signaling::SessionPermissions &requested)
{
    cancelPending();

    remote::signaling::SessionPermissions effective = requested;
    effective.input = effective.input && settings_.allowInputByDefault();
    effective.clipboard =
        effective.clipboard && settings_.allowClipboardByDefault();

    // Auto-approve if caller is in trusted whitelist or unattended mode is on
    if (settings_.unattendedAutoAccept() || settings_.isTrustedDevice(callerId)) {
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

} // namespace remote::services
