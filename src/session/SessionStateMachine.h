#pragma once

#include "core/Result.h"

#include <functional>
#include <string>
#include <string_view>

namespace remote::session {

enum class SessionState
{
    Idle,
    Inviting,
    AwaitingConsent,
    Negotiating,
    Connected,
    Reconnecting,
    Closed
};

enum class SessionEvent
{
    SendInvite,
    ReceiveInvite,
    ConsentGranted,
    ConsentDenied,
    InviteAccepted,
    InviteRejected,
    TransportConnected,
    IceDisconnected,
    IceRestored,
    Timeout,
    Hangup,
    FatalError,
    Reset
};

enum class SessionRole
{
    None,
    Controller,
    Host
};

class SessionStateMachine final
{
public:
    using TransitionCallback =
        std::function<void(SessionState from, SessionState to, SessionEvent trigger, const std::string &reason)>;

    void setTransitionCallback(TransitionCallback cb)
    {
        onTransition_ = std::move(cb);
    }

    SessionState state() const noexcept { return state_; }
    const std::string &reason() const noexcept { return reason_; }

    remote::core::Result<SessionState> apply(
        SessionEvent event, std::string reason = {});

    static std::string_view toString(SessionState state) noexcept;
    static std::string_view toDisplayText(SessionState state) noexcept;
    static std::string_view roleToString(SessionRole role) noexcept;
    static bool isTerminalOrIdle(SessionState state) noexcept
    {
        return state == SessionState::Idle || state == SessionState::Closed;
    }

private:
    SessionState state_ = SessionState::Idle;
    std::string reason_ = "就绪";
    TransitionCallback onTransition_;
};

} // namespace remote::session
