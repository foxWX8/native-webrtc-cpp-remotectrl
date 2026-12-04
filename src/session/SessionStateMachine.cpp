#include "SessionStateMachine.h"

namespace remote::session {

remote::core::Result<SessionState> SessionStateMachine::apply(
    SessionEvent event, std::string reason)
{
    const SessionState prev = state_;
    SessionState next = prev;
    bool valid = false;

    if (event == SessionEvent::Reset) {
        next = SessionState::Idle;
        valid = true;
    } else {
        switch (state_) {
        case SessionState::Idle:
        case SessionState::Closed:
            if (event == SessionEvent::SendInvite) {
                next = SessionState::Inviting;
                valid = true;
            } else if (event == SessionEvent::ReceiveInvite) {
                next = SessionState::AwaitingConsent;
                valid = true;
            } else if (event == SessionEvent::ConsentGranted
                       || event == SessionEvent::InviteAccepted) {
                // Direct legacy v1 fallback entry into Negotiating
                next = SessionState::Negotiating;
                valid = true;
            }
            break;

        case SessionState::Inviting:
            if (event == SessionEvent::InviteAccepted) {
                next = SessionState::Negotiating;
                valid = true;
            } else if (event == SessionEvent::InviteRejected
                       || event == SessionEvent::Timeout
                       || event == SessionEvent::Hangup
                       || event == SessionEvent::FatalError) {
                next = SessionState::Closed;
                valid = true;
            }
            break;

        case SessionState::AwaitingConsent:
            if (event == SessionEvent::ConsentGranted) {
                next = SessionState::Negotiating;
                valid = true;
            } else if (event == SessionEvent::ConsentDenied
                       || event == SessionEvent::Timeout
                       || event == SessionEvent::Hangup
                       || event == SessionEvent::FatalError) {
                next = SessionState::Closed;
                valid = true;
            }
            break;

        case SessionState::Negotiating:
            if (event == SessionEvent::TransportConnected) {
                next = SessionState::Connected;
                valid = true;
            } else if (event == SessionEvent::IceDisconnected) {
                next = SessionState::Reconnecting;
                valid = true;
            } else if (event == SessionEvent::Timeout
                       || event == SessionEvent::Hangup
                       || event == SessionEvent::FatalError) {
                next = SessionState::Closed;
                valid = true;
            }
            break;

        case SessionState::Connected:
            if (event == SessionEvent::IceDisconnected) {
                next = SessionState::Reconnecting;
                valid = true;
            } else if (event == SessionEvent::TransportConnected) {
                next = SessionState::Connected;
                valid = true;
            } else if (event == SessionEvent::Hangup
                       || event == SessionEvent::FatalError) {
                next = SessionState::Closed;
                valid = true;
            }
            break;

        case SessionState::Reconnecting:
            if (event == SessionEvent::IceRestored
                || event == SessionEvent::TransportConnected) {
                next = SessionState::Connected;
                valid = true;
            } else if (event == SessionEvent::Timeout
                       || event == SessionEvent::Hangup
                       || event == SessionEvent::FatalError) {
                next = SessionState::Closed;
                valid = true;
            }
            break;
        }
    }

    if (!valid) {
        return remote::core::Result<SessionState>::err(
            "invalid_transition",
            std::string("非法状态迁移，当前状态：") + std::string(toString(state_)));
    }

    state_ = next;
    reason_ = reason.empty() ? std::string(toDisplayText(next)) : std::move(reason);
    if (prev != next && onTransition_) {
        onTransition_(prev, next, event, reason_);
    }
    return remote::core::Result<SessionState>::ok(state_);
}

std::string_view SessionStateMachine::toString(SessionState state) noexcept
{
    switch (state) {
    case SessionState::Idle:            return "idle";
    case SessionState::Inviting:        return "inviting";
    case SessionState::AwaitingConsent: return "awaiting_consent";
    case SessionState::Negotiating:     return "negotiating";
    case SessionState::Connected:       return "connected";
    case SessionState::Reconnecting:    return "reconnecting";
    case SessionState::Closed:          return "closed";
    }
    return "idle";
}

std::string_view SessionStateMachine::toDisplayText(SessionState state) noexcept
{
    switch (state) {
    case SessionState::Idle:            return "就绪";
    case SessionState::Inviting:        return "正在等待对方确认…";
    case SessionState::AwaitingConsent: return "收到远程连接请求";
    case SessionState::Negotiating:     return "正在建立安全加密通道…";
    case SessionState::Connected:       return "远程会话已连接";
    case SessionState::Reconnecting:    return "网络波动，正在尝试恢复连接…";
    case SessionState::Closed:          return "会话已结束";
    }
    return "就绪";
}

std::string_view SessionStateMachine::roleToString(SessionRole role) noexcept
{
    switch (role) {
    case SessionRole::None:       return "none";
    case SessionRole::Controller: return "controller";
    case SessionRole::Host:       return "host";
    }
    return "none";
}

} // namespace remote::session
