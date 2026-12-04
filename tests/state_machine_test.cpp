#include "session/SessionStateMachine.h"

#include <iostream>

namespace {

bool check(bool cond, const char *label)
{
    if (!cond) {
        std::cerr << "[FAIL] " << label << "\n";
        return false;
    }
    return true;
}

} // namespace

int main()
{
    using remote::session::SessionEvent;
    using remote::session::SessionState;
    using remote::session::SessionStateMachine;

    bool ok = true;

    // 1. Outbound Controller Happy Path + ICE Reconnect + Hangup + Reset
    {
        SessionStateMachine sm;
        ok &= check(sm.state() == SessionState::Idle, "initial state is Idle");
        ok &= check(!sm.apply(SessionEvent::TransportConnected).isOk(), "illegal Idle -> Connected rejected");

        ok &= check(sm.apply(SessionEvent::SendInvite, "inviting").isOk(), "Idle -> Inviting");
        ok &= check(sm.state() == SessionState::Inviting, "state is Inviting");

        ok &= check(sm.apply(SessionEvent::InviteAccepted, "accepted").isOk(), "Inviting -> Negotiating");
        ok &= check(sm.state() == SessionState::Negotiating, "state is Negotiating");

        ok &= check(sm.apply(SessionEvent::TransportConnected, "connected").isOk(), "Negotiating -> Connected");
        ok &= check(sm.state() == SessionState::Connected, "state is Connected");

        ok &= check(sm.apply(SessionEvent::IceDisconnected, "flaky net").isOk(), "Connected -> Reconnecting");
        ok &= check(sm.state() == SessionState::Reconnecting, "state is Reconnecting");

        ok &= check(sm.apply(SessionEvent::IceRestored, "recovered").isOk(), "Reconnecting -> Connected");
        ok &= check(sm.state() == SessionState::Connected, "state restored to Connected");

        ok &= check(sm.apply(SessionEvent::Hangup, "done").isOk(), "Connected -> Closed");
        ok &= check(sm.state() == SessionState::Closed, "state is Closed");

        ok &= check(sm.apply(SessionEvent::Reset).isOk(), "Closed -> Idle");
        ok &= check(sm.state() == SessionState::Idle, "reset back to Idle");
    }

    // 2. Inbound Host Consent Flow (Denied & Approved)
    {
        SessionStateMachine sm;
        ok &= check(sm.apply(SessionEvent::ReceiveInvite).isOk(), "Idle -> AwaitingConsent");
        ok &= check(sm.state() == SessionState::AwaitingConsent, "state is AwaitingConsent");

        ok &= check(sm.apply(SessionEvent::ConsentDenied, "user denied").isOk(), "AwaitingConsent -> Closed");
        ok &= check(sm.state() == SessionState::Closed, "state is Closed after denial");
        ok &= check(sm.apply(SessionEvent::Reset).isOk(), "reset after denial");

        ok &= check(sm.apply(SessionEvent::ReceiveInvite).isOk(), "second ReceiveInvite");
        ok &= check(sm.apply(SessionEvent::ConsentGranted).isOk(), "AwaitingConsent -> Negotiating");
        ok &= check(sm.state() == SessionState::Negotiating, "state is Negotiating after consent");
    }

    if (ok) {
        std::cout << "SessionStateMachine tests passed\n";
        return 0;
    }
    return 1;
}
