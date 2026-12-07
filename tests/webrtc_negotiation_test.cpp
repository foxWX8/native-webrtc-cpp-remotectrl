#include "core/EventLoop.h"
#include "core/Logger.h"
#include "media/AudioPipeline.h"
#include "media/CapturePipeline.h"
#include "media/D3D11VideoSink.h"
#include "session/ControllerSession.h"
#include "session/HostSession.h"

#include "libwebrtc.h"
#include "rtc_peerconnection_factory.h"

#include <winsock2.h>
#include <atomic>
#include <chrono>
#include <iostream>
#include <memory>
#include <string>
#include <thread>

int main()
{
    using namespace remote;

    WSADATA wsaData{};
    WSAStartup(MAKEWORD(2, 2), &wsaData);

    if (!libwebrtc::LibWebRTC::Initialize()) {
        std::cerr << "[FAIL] LibWebRTC::Initialize failed\n";
        return 1;
    }

    auto factory = libwebrtc::LibWebRTC::CreateRTCPeerConnectionFactory();
    if (!factory || !factory->Initialize()) {
        std::cerr << "[FAIL] Factory Initialize failed\n";
        libwebrtc::LibWebRTC::Terminate();
        return 1;
    }

    // Print video sender & receiver capabilities
    auto printCaps = [&](const char *label,
                         libwebrtc::scoped_refptr<libwebrtc::RTCRtpCapabilities> caps) {
        std::cout << label << ": ";
        if (!caps) {
            std::cout << "(null)\n";
            return;
        }
        const auto codecs = caps->codecs();
        for (size_t i = 0; i < codecs.size(); ++i) {
            if (codecs[i]) {
                std::cout << codecs[i]->mime_type().std_string() << " ";
            }
        }
        std::cout << "\n";
    };
    printCaps("VIDEO SenderCaps", factory->GetRtpSenderCapabilities(libwebrtc::RTCMediaType::VIDEO));
    printCaps("VIDEO ReceiverCaps", factory->GetRtpReceiverCapabilities(libwebrtc::RTCMediaType::VIDEO));

    core::EventLoop loop;
    core::Logger logger;
    logger.setListener([](const core::LogEntry &e) {
        std::cout << "[" << e.module << "] " << e.title
                  << (e.detail.empty() ? "" : (" | " + e.detail)) << "\n";
    });

    media::D3D11VideoSink sink;
    media::CapturePipeline capture(loop);
    capture.setFactory(factory);
    capture.refreshDisplays();

    media::AudioPipeline hostAudio;
    hostAudio.detectCapabilities(factory);
    media::AudioPipeline ctrlAudio;
    ctrlAudio.detectCapabilities(factory);

    std::cout << "Caps: mic=" << hostAudio.capabilities().microphoneAvailable
              << " spk=" << hostAudio.capabilities().speakerAvailable
              << " hw264=" << hostAudio.capabilities().hardwareH264Available
              << " hw265=" << hostAudio.capabilities().hardwareH265Available << "\n";

    std::unique_ptr<session::ControllerSession> ctrl;
    std::unique_ptr<session::HostSession> host;

    std::atomic<bool> ctrlConnected{false};
    std::atomic<bool> hostConnected{false};
    std::atomic<bool> ctrlReady{false};
    std::atomic<bool> failed{false};

    rtc::IceServerConfig iceCfg;
    iceCfg.stunUrl = "stun:stun.miwifi.com:3478";

    auto dumpSdpSummary = [](const char *tag, const std::string &kind, const std::string &sdp) {
        std::cout << tag << " SDP " << kind << " len=" << sdp.size() << "\n";
        size_t pos = 0;
        while (pos < sdp.size()) {
            size_t end = sdp.find('\n', pos);
            if (end == std::string::npos) end = sdp.size();
            std::string line = sdp.substr(pos, end - pos);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.rfind("m=", 0) == 0 || line.rfind("a=mid:", 0) == 0
                || line.rfind("a=ice-ufrag:", 0) == 0 || line.rfind("a=candidate:", 0) == 0
                || line.rfind("a=send", 0) == 0 || line.rfind("a=recv", 0) == 0
                || line.rfind("a=inactive", 0) == 0) {
                std::cout << "  " << line << "\n";
            }
            pos = end + 1;
        }
    };

    session::SessionCallbacks ctrlCbs;
    ctrlCbs.onLocalSdp = [&](const std::string &kind, const std::string &sdp) {
        dumpSdpSummary("[CTRL -> HOST]", kind, sdp);
        if (host) host->handleRemoteSdp(kind, sdp);
    };
    ctrlCbs.onLocalIce = [&](const std::string &mid, int mline, const std::string &cand) {
        std::cout << "[CTRL -> HOST] ICE mid=" << mid << " mline=" << mline << " " << cand << "\n";
        if (host) host->handleRemoteIce(mid, mline, cand);
    };
    ctrlCbs.onConnectionState = [&](libwebrtc::RTCPeerConnectionState st) {
        std::cout << "[CTRL] PC state=" << static_cast<int>(st) << "\n";
        if (st == libwebrtc::RTCPeerConnectionStateConnected) ctrlConnected = true;
        if (st == libwebrtc::RTCPeerConnectionStateFailed) failed = true;
    };
    ctrlCbs.onIceState = [&](libwebrtc::RTCIceConnectionState st) {
        std::cout << "[CTRL] ICE state=" << static_cast<int>(st) << "\n";
        if (st == libwebrtc::RTCIceConnectionStateConnected
            || st == libwebrtc::RTCIceConnectionStateCompleted) {
            ctrlConnected = true;
        }
        if (st == libwebrtc::RTCIceConnectionStateFailed) failed = true;
    };
    ctrlCbs.onError = [&](const std::string &err) {
        std::cerr << "[CTRL ERROR] " << err << "\n";
        failed = true;
    };
    ctrlCbs.onStateUpdated = [&]() {
        if (ctrl && ctrl->controlReady()) ctrlReady = true;
    };

    session::SessionCallbacks hostCbs;
    hostCbs.onLocalSdp = [&](const std::string &kind, const std::string &sdp) {
        dumpSdpSummary("[HOST -> CTRL]", kind, sdp);
        if (ctrl) ctrl->handleRemoteSdp(kind, sdp);
    };
    hostCbs.onLocalIce = [&](const std::string &mid, int mline, const std::string &cand) {
        std::cout << "[HOST -> CTRL] ICE mid=" << mid << " mline=" << mline << " " << cand << "\n";
        if (ctrl) ctrl->handleRemoteIce(mid, mline, cand);
    };
    hostCbs.onConnectionState = [&](libwebrtc::RTCPeerConnectionState st) {
        std::cout << "[HOST] PC state=" << static_cast<int>(st) << "\n";
        if (st == libwebrtc::RTCPeerConnectionStateConnected) hostConnected = true;
        if (st == libwebrtc::RTCPeerConnectionStateFailed) failed = true;
    };
    hostCbs.onIceState = [&](libwebrtc::RTCIceConnectionState st) {
        std::cout << "[HOST] ICE state=" << static_cast<int>(st) << "\n";
        if (st == libwebrtc::RTCIceConnectionStateConnected
            || st == libwebrtc::RTCIceConnectionStateCompleted) {
            hostConnected = true;
        }
        if (st == libwebrtc::RTCIceConnectionStateFailed) failed = true;
    };
    hostCbs.onError = [&](const std::string &err) {
        std::cerr << "[HOST ERROR] " << err << "\n";
        failed = true;
    };

    signaling::SessionPermissions perms;
    perms.screen = true;
    perms.input = true;
    perms.clipboard = true;
    perms.file = true;

    host = std::make_unique<session::HostSession>(
        loop, logger, factory, capture, hostAudio,
        "test-sid-1", "ctrl-1", perms, iceCfg, hostCbs);
    ctrl = std::make_unique<session::ControllerSession>(
        loop, logger, factory, sink, ctrlAudio,
        "test-sid-1", "host-1", iceCfg, ctrlCbs);

    std::cout << "Starting host...\n";
    if (!host->start()) {
        std::cerr << "[FAIL] host->start() failed\n";
        return 1;
    }
    std::cout << "Starting ctrl...\n";
    if (!ctrl->start()) {
        std::cerr << "[FAIL] ctrl->start() failed\n";
        return 1;
    }

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(12);
    while (std::chrono::steady_clock::now() < deadline) {
        loop.poll();
        ctrl->tick();
        host->tick();
        if (ctrlConnected && hostConnected && ctrlReady && sink.frameWidth() > 0) {
            std::cout << "[PASS] Connected! Video=" << sink.frameWidth()
                      << "x" << sink.frameHeight() << "\n";
            break;
        }
        if (failed) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    const bool ok = ctrlConnected && hostConnected && ctrlReady;
    std::cout << "Summary: ctrlConnected=" << ctrlConnected.load()
              << " hostConnected=" << hostConnected.load()
              << " ctrlReady=" << ctrlReady.load()
              << " video=" << sink.frameWidth() << "x" << sink.frameHeight()
              << " failed=" << failed.load() << "\n";

    ctrl->stop();
    host->stop();
    ctrl.reset();
    host.reset();
    capture.stop(nullptr);
    capture.setFactory(nullptr);
    hostAudio.detachAll();
    ctrlAudio.detachAll();
    factory = nullptr;
    libwebrtc::LibWebRTC::Terminate();

    return ok ? 0 : 1;
}
