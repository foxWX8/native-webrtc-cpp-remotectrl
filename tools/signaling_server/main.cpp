#include "signaling/SignalingServer.h"

#include <atomic>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>

namespace {

std::atomic_bool gStop{false};

void handleSignal(int)
{
    gStop.store(true);
}

std::string readEnv(const char *name)
{
#if defined(_MSC_VER)
    char *buf = nullptr;
    size_t len = 0;
    if (_dupenv_s(&buf, &len, name) == 0 && buf) {
        std::string val(buf);
        std::free(buf);
        return val;
    }
    return {};
#else
    const char *v = std::getenv(name);
    return v ? std::string(v) : std::string{};
#endif
}

} // namespace

int main(int argc, char *argv[])
{
    std::string host = "0.0.0.0";
    uint16_t port = 8001;
    size_t threads = 0;
    size_t maxConns = 100'000;
    std::string secret = readEnv("REMOTE_SIGNAL_SECRET");
    std::string stunUrl = readEnv("REMOTE_STUN_URL");
    std::string turnUrl = readEnv("REMOTE_TURN_URL");
    std::string turnUser = readEnv("REMOTE_TURN_USERNAME");
    std::string turnPass = readEnv("REMOTE_TURN_PASSWORD");

    int positionalIdx = 0;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if ((arg == "--host" || arg == "-H") && i + 1 < argc) {
            host = argv[++i];
        } else if ((arg == "--port" || arg == "-p") && i + 1 < argc) {
            const int parsed = std::stoi(argv[++i]);
            if (parsed >= 1 && parsed <= 65'535) {
                port = static_cast<uint16_t>(parsed);
            }
        } else if ((arg == "--threads" || arg == "-t") && i + 1 < argc) {
            const int parsed = std::stoi(argv[++i]);
            if (parsed > 0 && parsed <= 512) {
                threads = static_cast<size_t>(parsed);
            }
        } else if (arg == "--max-conns" && i + 1 < argc) {
            maxConns = static_cast<size_t>(std::stoull(argv[++i]));
        } else if ((arg == "--secret" || arg == "-s") && i + 1 < argc) {
            secret = argv[++i];
        } else if (arg == "--stun-url" && i + 1 < argc) {
            stunUrl = argv[++i];
        } else if (arg == "--turn-url" && i + 1 < argc) {
            turnUrl = argv[++i];
        } else if (arg == "--turn-user" && i + 1 < argc) {
            turnUser = argv[++i];
        } else if (arg == "--turn-pass" && i + 1 < argc) {
            turnPass = argv[++i];
        } else if (!arg.empty() && arg[0] != '-') {
            if (positionalIdx == 0) {
                host = arg;
            } else if (positionalIdx == 1) {
                const int parsed = std::stoi(arg);
                if (parsed >= 1 && parsed <= 65'535) {
                    port = static_cast<uint16_t>(parsed);
                }
            }
            ++positionalIdx;
        }
    }

    std::signal(SIGINT, handleSignal);
    std::signal(SIGTERM, handleSignal);

    remote::signaling::SignalingServerOptions options;
    options.workerThreads = threads;
    options.maxActiveConnections = maxConns;
    options.secretKey = secret;
    options.stunUrl = stunUrl;
    options.turnUrl = turnUrl;
    options.turnUsername = turnUser;
    options.turnPassword = turnPass;

    remote::signaling::SignalingServer server(options);
    if (!server.listen(host, port)) {
        std::cerr << "Failed to start signaling server: "
                  << server.errorString() << "\n";
        return 1;
    }

    server.startWorkers(threads);
    std::cout << "RemoteCtrl High-Concurrency Boost.Beast WebSocket Server\n"
              << "  Endpoint   : ws://" << host << ":" << server.boundPort() << "/ws\n"
              << "  Health URL : http://" << host << ":" << server.boundPort() << "/health\n"
              << "  I/O Engine : " << remote::signaling::SignalingServer::ioBackendName() << "\n"
              << "  Workers    : " << server.workerThreadCount() << " threads\n"
              << "  Max Conns  : " << maxConns << "\n";

    while (!gStop.load(std::memory_order_relaxed)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    server.close();
    return 0;
}
