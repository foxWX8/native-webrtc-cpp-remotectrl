#include "core/EventLoop.h"
#include "core/Logger.h"
#include "media/D3D11VideoSink.h"
#include "services/ConsentService.h"
#include "services/PresenceService.h"
#include "services/SettingsService.h"
#include "session/SessionManager.h"
#include "signaling/SignalingServer.h"

#include <winsock2.h>

#include <chrono>
#include <iostream>
#include <string>
#include <thread>

int main(int argc, char **argv)
{
    using namespace remote;

    bool liveMode = false;
    std::string onlyRole;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--live") liveMode = true;
        else if (a == "--role" && i + 1 < argc) onlyRole = argv[++i];
    }

    WSADATA wsaData{};
    WSAStartup(MAKEWORD(2, 2), &wsaData);

    if (!onlyRole.empty()) {
        const bool isHost = (onlyRole == "host");
        core::EventLoop loop;
        core::Logger log;
        log.setListener([isHost](const core::LogEntry &e) {
            std::cout << (isHost ? "[PROC-HOST][" : "[PROC-CTRL][") << e.module << "] " << e.title
                      << (e.detail.empty() ? "" : (" | " + e.detail)) << std::endl;
        });
        services::SettingsService settings(isHost ? "proc-host-01" : "proc-ctrl-01");
        if (isHost) settings.setUnattendedAutoAccept(true);
        services::ConsentService consent(loop, settings);
        services::PresenceService presence(loop, log, settings);
        media::D3D11VideoSink sink;
        session::SessionManager mgr(loop, log, settings, consent, presence, sink);
        presence.connectSignaling();

        const auto connDl = std::chrono::steady_clock::now() + std::chrono::seconds(6);
        while (std::chrono::steady_clock::now() < connDl) {
            loop.poll();
            if (presence.client().connected()) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        if (!presence.client().connected()) {
            std::cerr << "[FAIL] " << onlyRole << " did not connect to signaling\n";
            return 1;
        }
        if (!isHost) {
            std::this_thread::sleep_for(std::chrono::milliseconds(800));
            std::string err;
            if (!mgr.connectToPeer("proc-host-01", err)) {
                std::cerr << "[FAIL] connectToPeer: " << err << "\n";
                return 1;
            }
        }
        bool ok = false;
        const auto dl = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (std::chrono::steady_clock::now() < dl) {
            loop.poll();
            mgr.tick();
            const auto st = mgr.snapshotJson();
            if (st.value("state", "") == "connected" && st.value("controlReady", false)) {
                std::cout << "[PASS] " << onlyRole << " Connected! stats="
                          << mgr.statsSnapshotJson().dump() << std::endl;
                ok = true;
                std::this_thread::sleep_for(std::chrono::milliseconds(1500));
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        if (!ok) {
            std::cout << "[FAIL] " << onlyRole << " timeout! state="
                      << mgr.snapshotJson().dump() << std::endl;
        }
        mgr.shutdown();
        WSACleanup();
        return ok ? 0 : 1;
    }

    signaling::SignalingServerOptions srvOpts;
    srvOpts.workerThreads = 4;
    signaling::SignalingServer server(srvOpts);
    uint16_t port = 0;
    if (!liveMode) {
        if (!server.listen("127.0.0.1", 0)) {
            std::cerr << "[FAIL] SignalingServer listen: " << server.errorString() << "\n";
            return 1;
        }
        server.startWorkers(4);
        port = server.boundPort();
        std::cout << "Local SignalingServer listening on 127.0.0.1:" << port << "\n";
    }

    core::EventLoop hostLoop;
    core::EventLoop ctrlLoop;
    core::Logger hostLog;
    core::Logger ctrlLog;
    hostLog.setListener([](const core::LogEntry &e) {
        std::cout << "[HOST][" << e.module << "] " << e.title
                  << (e.detail.empty() ? "" : (" | " + e.detail)) << "\n";
    });
    ctrlLog.setListener([](const core::LogEntry &e) {
        std::cout << "[CTRL][" << e.module << "] " << e.title
                  << (e.detail.empty() ? "" : (" | " + e.detail)) << "\n";
    });

    services::SettingsService hostSettings("e2e-host-01");
    services::SettingsService ctrlSettings("e2e-ctrl-01");
    if (!liveMode) {
        hostSettings.setSignalingEndpoint("127.0.0.1", port);
        ctrlSettings.setSignalingEndpoint("127.0.0.1", port);
    }
    hostSettings.setUnattendedAutoAccept(true);

    services::ConsentService hostConsent(hostLoop, hostSettings);
    services::ConsentService ctrlConsent(ctrlLoop, ctrlSettings);
    services::PresenceService hostPresence(hostLoop, hostLog, hostSettings);
    services::PresenceService ctrlPresence(ctrlLoop, ctrlLog, ctrlSettings);
    media::D3D11VideoSink hostSink;
    media::D3D11VideoSink ctrlSink;

    session::SessionManager hostMgr(
        hostLoop, hostLog, hostSettings, hostConsent, hostPresence, hostSink);
    session::SessionManager ctrlMgr(
        ctrlLoop, ctrlLog, ctrlSettings, ctrlConsent, ctrlPresence, ctrlSink);

    hostPresence.connectSignaling();
    ctrlPresence.connectSignaling();

    const auto connectDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < connectDeadline) {
        hostLoop.poll();
        ctrlLoop.poll();
        if (hostPresence.client().connected() && ctrlPresence.client().connected()) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    if (!hostPresence.client().connected() || !ctrlPresence.client().connected()) {
        std::cerr << "[FAIL] Signaling clients did not connect\n";
        server.close();
        return 1;
    }

    std::string connErr;
    if (!ctrlMgr.connectToPeer("e2e-host-01", connErr)) {
        std::cerr << "[FAIL] connectToPeer: " << connErr << "\n";
        server.close();
        return 1;
    }

    bool ok = false;
    const auto sessionDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    while (std::chrono::steady_clock::now() < sessionDeadline) {
        hostLoop.poll();
        ctrlLoop.poll();
        hostMgr.tick();
        ctrlMgr.tick();
        const auto cs = ctrlMgr.snapshotJson();
        const auto hs = hostMgr.snapshotJson();
        if (cs.value("state", "") == "connected"
            && hs.value("state", "") == "connected"
            && cs.value("controlReady", false)) {
            std::cout << "[PASS] Full E2E SessionManager Connected! ctrlRole="
                      << cs.value("role", "") << " hostRole=" << hs.value("role", "")
                      << " video=" << cs.value("frameWidth", 0) << "x" << cs.value("frameHeight", 0)
                      << "\n";
            ok = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    if (!ok) {
        std::cout << "[FAIL] Timeout! ctrl=" << ctrlMgr.snapshotJson().dump()
                  << "\nhost=" << hostMgr.snapshotJson().dump() << "\n";
    }

    ctrlMgr.shutdown();
    hostMgr.shutdown();
    server.close();
    WSACleanup();
    return ok ? 0 : 1;
}
