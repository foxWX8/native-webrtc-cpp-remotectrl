#include "signaling/Protocol.h"
#include "signaling/SignalingClient.h"
#include "signaling/SignalingServer.h"

#include <boost/asio/connect.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/strand.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/beast/websocket.hpp>

#include <atomic>
#include <chrono>
#include <deque>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

namespace net = boost::asio;
namespace beast = boost::beast;
namespace http = beast::http;
namespace websocket = beast::websocket;
using tcp = net::ip::tcp;

bool waitUntil(int timeoutMs, const std::function<bool()> &pred)
{
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (std::chrono::steady_clock::now() < deadline) {
        if (pred()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return pred();
}

bool verifyHttpHealthEndpoint(uint16_t port)
{
    net::io_context io;
    tcp::resolver resolver(io);
    beast::tcp_stream stream(io);
    stream.connect(resolver.resolve("127.0.0.1", std::to_string(port)));

    http::request<http::empty_body> req{http::verb::get, "/health", 11};
    req.set(http::field::host, "127.0.0.1");
    http::write(stream, req);

    beast::flat_buffer buffer;
    http::response<http::string_body> res;
    http::read(stream, buffer, res);

    beast::error_code ec;
    stream.socket().shutdown(tcp::socket::shutdown_both, ec);

    if (res.result() != http::status::ok) return false;
    const auto body = nlohmann::json::parse(res.body(), nullptr, false);
    if (!body.is_object() || body.value("status", "") != "ok") return false;

    beast::tcp_stream rcStream(io);
    rcStream.connect(resolver.resolve("127.0.0.1", std::to_string(port)));
    http::request<http::empty_body> rcReq{http::verb::get, "/rc", 11};
    rcReq.set(http::field::host, "127.0.0.1");
    http::write(rcStream, rcReq);

    beast::flat_buffer rcBuf;
    http::response<http::string_body> rcRes;
    http::read(rcStream, rcBuf, rcRes);
    rcStream.socket().shutdown(tcp::socket::shutdown_both, ec);

    if (rcRes.result() != http::status::ok) return false;
    const std::string &html = rcRes.body();
    return html.find("muted autoplay playsinline") != std::string::npos
        && html.find("pingTimer") != std::string::npos
        && html.find("video.request_frame") != std::string::npos
        && html.find("session.bye") != std::string::npos;
}

// High-concurrency async WebSocket stress benchmark across multi-threaded IOCP/epoll server
bool runConcurrentWebSocketStressTest(uint16_t port, const std::string &secret)
{
    constexpr int kPairCount = 150; // 300 simultaneous WebSocket clients!
    constexpr int kTotalClients = kPairCount * 2;
    constexpr int kClientIoThreads = 4;

    net::io_context clientIo(kClientIoThreads);
    auto work = net::make_work_guard(clientIo);

    const tcp::endpoint ep(net::ip::make_address("127.0.0.1"), port);
    std::atomic<int> registeredCount{0};
    std::atomic<int> completedHandshakes{0};

    struct LightWsPeer : std::enable_shared_from_this<LightWsPeer>
    {
        net::io_context &io;
        websocket::stream<beast::tcp_stream> ws;
        beast::flat_buffer buf;
        std::string myId;
        std::string partnerId;
        bool isController = false;
        std::string secretKey;
        std::atomic<int> &regCounter;
        std::atomic<int> &doneCounter;
        std::string sessionId;
        std::deque<std::shared_ptr<std::string>> outQueue;
        bool writing = false;

        LightWsPeer(
            net::io_context &ioc,
            std::string id,
            std::string partner,
            bool ctrl,
            std::string sec,
            std::atomic<int> &rc,
            std::atomic<int> &dc)
            : io(ioc),
              ws(net::make_strand(ioc)),
              myId(std::move(id)),
              partnerId(std::move(partner)),
              isController(ctrl),
              secretKey(std::move(sec)),
              regCounter(rc),
              doneCounter(dc)
        {
        }

        void start(const tcp::endpoint &endpoint)
        {
            auto self = shared_from_this();
            beast::get_lowest_layer(ws).async_connect(
                endpoint,
                [self](beast::error_code ec) {
                    if (ec) return;
                    self->ws.async_handshake(
                        "127.0.0.1", "/ws",
                        [self](beast::error_code hsEc) {
                            if (hsEc) return;
                            self->ws.text(true);
                            const auto reg = remote::signaling::msg::makeRegister(
                                self->myId, self->secretKey, {self->partnerId});
                            self->send(reg);
                            self->readLoop();
                        });
                });
        }

        void send(const nlohmann::json &j)
        {
            auto text = std::make_shared<std::string>(j.dump());
            auto self = shared_from_this();
            net::post(ws.get_executor(), [self, text]() mutable {
                self->outQueue.push_back(std::move(text));
                if (!self->writing) {
                    self->flushNext();
                }
            });
        }

        void flushNext()
        {
            if (outQueue.empty()) {
                writing = false;
                return;
            }
            writing = true;
            auto front = outQueue.front();
            auto self = shared_from_this();
            ws.async_write(
                net::buffer(*front),
                [self, front](beast::error_code ec, std::size_t) {
                    if (!self->outQueue.empty()) self->outQueue.pop_front();
                    if (ec) {
                        self->writing = false;
                        return;
                    }
                    self->flushNext();
                });
        }

        void beginInvite()
        {
            if (!isController) return;
            send(remote::signaling::msg::makeInvite(
                partnerId, "inv-" + myId, myId));
        }

        void readLoop()
        {
            auto self = shared_from_this();
            ws.async_read(
                buf,
                [self](beast::error_code ec, std::size_t) {
                    if (ec) return;
                    const std::string raw = beast::buffers_to_string(self->buf.data());
                    self->buf.consume(self->buf.size());
                    const auto m = nlohmann::json::parse(raw, nullptr, false);
                    if (m.is_object()) {
                        const std::string t = m.value("type", "");
                        if (t == "registered") {
                            self->regCounter.fetch_add(1, std::memory_order_relaxed);
                        } else if (t == "session.invite" && !self->isController) {
                            remote::signaling::SessionPermissions perms;
                            self->send(remote::signaling::msg::makeAccept(
                                self->partnerId, m.value("inviteId", ""), perms));
                        } else if (t == "session.accepted" && self->isController) {
                            self->sessionId = m.value("sessionId", "");
                            self->send(remote::signaling::msg::makeSdp(
                                "webrtc.offer", self->partnerId, self->sessionId, "v=0\r\n"));
                        } else if (t == "webrtc.offer" && !self->isController) {
                            const std::string sid = m.value("sessionId", "");
                            self->send(remote::signaling::msg::makeSdp(
                                "webrtc.answer", self->partnerId, sid, "v=0\r\n"));
                        } else if (t == "webrtc.answer" && self->isController) {
                            self->doneCounter.fetch_add(1, std::memory_order_relaxed);
                        }
                    }
                    self->readLoop();
                });
        }

        void closeNow()
        {
            auto self = shared_from_this();
            net::post(ws.get_executor(), [self]() {
                beast::error_code ec;
                beast::get_lowest_layer(self->ws).socket().close(ec);
            });
        }
    };

    std::vector<std::shared_ptr<LightWsPeer>> peers;
    peers.reserve(kTotalClients);
    for (int i = 0; i < kPairCount; ++i) {
        const std::string cId = "stress-ctrl-" + std::to_string(i);
        const std::string hId = "stress-host-" + std::to_string(i);
        peers.push_back(std::make_shared<LightWsPeer>(
            clientIo, cId, hId, true, secret, registeredCount, completedHandshakes));
        peers.push_back(std::make_shared<LightWsPeer>(
            clientIo, hId, cId, false, secret, registeredCount, completedHandshakes));
    }

    std::vector<std::thread> ioThreads;
    ioThreads.reserve(kClientIoThreads);
    for (int i = 0; i < kClientIoThreads; ++i) {
        ioThreads.emplace_back([&]() { clientIo.run(); });
    }

    const auto t0 = std::chrono::steady_clock::now();
    for (auto &p : peers) {
        p->start(ep);
    }

    const bool allReg = waitUntil(5000, [&]() {
        return registeredCount.load(std::memory_order_relaxed) == kTotalClients;
    });
    if (!allReg) {
        std::cerr << "[FAIL] Stress registered only " << registeredCount.load()
                  << "/" << kTotalClients << "\n";
    } else {
        for (auto &p : peers) {
            p->beginInvite();
        }
    }

    const bool allDone = allReg && waitUntil(5000, [&]() {
        return completedHandshakes.load(std::memory_order_relaxed) == kPairCount;
    });
    const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0).count();

    for (auto &p : peers) {
        p->closeNow();
    }
    work.reset();
    clientIo.stop();
    for (auto &t : ioThreads) {
        if (t.joinable()) t.join();
    }

    if (!allDone) {
        std::cerr << "[FAIL] Stress completed only " << completedHandshakes.load()
                  << "/" << kPairCount << " full invite+SDP sessions\n";
        return false;
    }

    std::cout << "Concurrent WebSocket stress passed: " << kTotalClients
              << " simultaneous WS clients (" << kPairCount
              << " full v2 invite+accept+SDP pairs) completed in "
              << elapsedMs << " ms\n";
    return true;
}

} // namespace

int main()
{
    // Regression check: connecting to an offline 127.0.0.1 port must NEVER throw
    // invalid UTF-8 (GBK FormatMessageA) or crash during auto-reconnect!
    {
        std::atomic_bool sawReconnectState{false};
        std::atomic_bool utf8Valid{true};
        remote::signaling::SignalingClient offlineProbe;
        offlineProbe.setCallbacks(
            [&](bool /*connected*/, std::string st, std::string det) {
                try {
                    // Strict UTF-8 dump test (reproduces previous Chinese Windows GBK crash)
                    const nlohmann::json j = {{"state", st}, {"detail", det}};
                    (void)j.dump();
                } catch (...) {
                    utf8Valid.store(false);
                }
                if (st == "reconnecting" || st == "disconnected") {
                    sawReconnectState.store(true);
                }
            },
            {},
            {});
        offlineProbe.connectToServer("127.0.0.1", 19997, "offline-test-client", {}, true);
        const bool handledGracefully = waitUntil(4000, [&]() {
            return sawReconnectState.load();
        });
        offlineProbe.disconnectFromServer();
        if (!handledGracefully || !utf8Valid.load()) {
            std::cerr << "[FAIL] Offline 127.0.0.1 fault-tolerance / UTF-8 check failed\n";
            return 1;
        }
        std::cout << "Offline 127.0.0.1 fault-tolerance & UTF-8 check passed\n";
    }

    const std::string kSecret = "unit-test-hmac-secret";

    remote::signaling::SignalingServerOptions opts;
    opts.workerThreads = 8;
    opts.autoBroadcastThreshold = 32; // Force C10K O(W) subscription mode during 300-client stress test!
    opts.secretKey = kSecret;

    remote::signaling::SignalingServer server(opts);
    if (!server.listen("127.0.0.1", 0)) {
        std::cerr << "Failed to bind test server: " << server.errorString() << "\n";
        return 1;
    }
    server.startWorkers(8);
    const uint16_t port = server.boundPort();

    std::cout << "Testing SignalingServer (" << remote::signaling::SignalingServer::ioBackendName()
              << ", " << server.workerThreadCount() << " workers) on port " << port << "\n";

    // 0. Verify HTTP /health probe on the exact same port
    if (!verifyHttpHealthEndpoint(port)) {
        std::cerr << "[FAIL] HTTP /health probe check failed\n";
        server.close();
        return 1;
    }

    std::mutex mu;
    std::vector<nlohmann::json> ctrlInbox;
    std::vector<nlohmann::json> hostInbox;
    std::atomic_bool ctrlOnline{false};
    std::atomic_bool hostOnline{false};
    std::atomic_bool refreshFoundHost{false};

    remote::signaling::SignalingClient controller;
    controller.setCallbacks(
        [&](bool connected, std::string, std::string) { ctrlOnline.store(connected); },
        [](std::vector<remote::signaling::PeerPresence>) {},
        [&](nlohmann::json msg) {
            std::lock_guard lock(mu);
            ctrlInbox.push_back(std::move(msg));
        });

    remote::signaling::SignalingClient host;
    host.setCallbacks(
        [&](bool connected, std::string, std::string) { hostOnline.store(connected); },
        [](std::vector<remote::signaling::PeerPresence>) {},
        [&](nlohmann::json msg) {
            std::lock_guard lock(mu);
            hostInbox.push_back(std::move(msg));
        });

    controller.connectToServer("127.0.0.1", port, "ctrl-node-01", kSecret, false);
    host.connectToServer("127.0.0.1", port, "host-node-02", kSecret, false);

    bool ok = waitUntil(3000, [&]() {
        return ctrlOnline.load() && hostOnline.load()
            && controller.negotiatedProtocolVersion() == 2
            && controller.transportMode() == "websocket"
            && host.transportMode() == "websocket";
    });
    if (!ok) {
        std::cerr << "[FAIL] Clients failed to connect via Boost.Beast WebSocket v2\n";
    }

    if (ok) {
        // Queue an empty targeted snapshot before refreshing. Only the refresh
        // reply should complete the request and include the discovered LAN peer.
        controller.setWatchPeers({"offline-contact"});
        ok = controller.refreshPresence({"offline-contact"}, [&](const auto &peers) {
            refreshFoundHost.store(peers.size() == 1 && peers.front().userId == "host-node-02");
        }) && waitUntil(1500, [&] { return refreshFoundHost.load(); });
        if (!ok) std::cerr << "[FAIL] Refresh did not return the current online contacts\n";
    }

    const std::string inviteId = "inv-test-001";
    if (ok) {
        controller.sendMessage(remote::signaling::msg::makeInvite(
            "host-node-02", inviteId, "ctrl-node-01"));
        ok = waitUntil(1500, [&]() {
            std::lock_guard lock(mu);
            for (const auto &m : hostInbox) {
                if (m.value("type", "") == "session.invite"
                    && m.value("inviteId", "") == inviteId) {
                    return true;
                }
            }
            return false;
        });
        if (!ok) std::cerr << "[FAIL] Host did not receive WebSocket session.invite\n";
    }

    std::string serverSessionId;
    if (ok) {
        remote::signaling::SessionPermissions perms;
        host.sendMessage(remote::signaling::msg::makeAccept(
            "ctrl-node-01", inviteId, perms));

        ok = waitUntil(1500, [&]() {
            std::lock_guard lock(mu);
            for (const auto &m : ctrlInbox) {
                if (m.value("type", "") == "session.accepted") {
                    serverSessionId = m.value("sessionId", "");
                    return !serverSessionId.empty();
                }
            }
            return false;
        });
        if (!ok) std::cerr << "[FAIL] Controller did not receive session.accepted\n";
    }

    if (ok) {
        controller.sendMessage(remote::signaling::msg::makeSdp(
            "webrtc.offer", "host-node-02", "forged-session-id", "v=0..."));

        ok = waitUntil(1500, [&]() {
            std::lock_guard lock(mu);
            for (const auto &m : ctrlInbox) {
                if (m.value("type", "") == "error"
                    && m.value("code", "") == "session_mismatch") {
                    return true;
                }
            }
            return false;
        });
        if (!ok) std::cerr << "[FAIL] Server did not reject forged sessionId\n";
    }

    if (ok) {
        controller.sendMessage(remote::signaling::msg::makeSdp(
            "webrtc.offer", "host-node-02", serverSessionId, "v=0\r\no=- 1 1 IN IP4 127.0.0.1\r\n"));

        ok = waitUntil(1500, [&]() {
            std::lock_guard lock(mu);
            for (const auto &m : hostInbox) {
                if (m.value("type", "") == "webrtc.offer"
                    && m.value("sessionId", "") == serverSessionId) {
                    return true;
                }
            }
            return false;
        });
        if (!ok) std::cerr << "[FAIL] Valid webrtc.offer did not reach host\n";
    }

    controller.disconnectFromServer();
    host.disconnectFromServer();

    // Run high-concurrency multi-worker WebSocket stress test!
    if (ok) {
        ok = runConcurrentWebSocketStressTest(port, kSecret);
    }

    server.close();

    if (ok) {
        std::cout << "All WebSocket Protocol v2 & IOCP/epoll concurrency checks passed!\n";
        return 0;
    }
    return 1;
}
