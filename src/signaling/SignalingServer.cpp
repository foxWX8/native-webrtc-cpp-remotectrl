#include "SignalingServer.h"
#include "signaling/WebPortalHtml.h"

#include <boost/asio/bind_executor.hpp>
#include <boost/asio/dispatch.hpp>
#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/write.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/beast/websocket.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace remote::signaling {
namespace {

namespace net = boost::asio;
namespace beast = boost::beast;
namespace http = beast::http;
namespace websocket = beast::websocket;
using tcp = net::ip::tcp;

constexpr size_t kShardCount = 64;
constexpr size_t kMaxWatchedPeersPerConn = 256;

size_t shardIndex(std::string_view key) noexcept
{
    // FNV-1a 64-bit hash for uniform shard distribution across threads
    uint64_t h = 14695981039346656037ULL;
    for (unsigned char c : key) {
        h ^= c;
        h *= 1099511628211ULL;
    }
    return static_cast<size_t>(h & (kShardCount - 1));
}

bool isValidUserId(const std::string &userId) noexcept
{
    if (userId.empty() || userId.size() > kMaxUserIdCharacters) {
        return false;
    }
    return std::all_of(
        userId.begin(), userId.end(),
        [](unsigned char ch) {
            return ch >= 0x20 && ch != '\n' && ch != '\r' && ch != 0x7F;
        });
}

} // namespace

class SignalingServer::Impl final : public std::enable_shared_from_this<Impl>
{
public:
    class Session : public std::enable_shared_from_this<Session>
    {
    public:
        Session(std::shared_ptr<Impl> server, tcp::socket socket, uint64_t connId)
            : server_(std::move(server)),
              strand_(net::make_strand(server_->ioContext_)),
              rawSocket_(std::move(socket)),
              idleTimer_(strand_),
              connId_(connId),
              lastActivityMs_(portable::nowMs())
        {
            boost::system::error_code ec;
            rawSocket_.set_option(tcp::no_delay(true), ec);
        }

        uint64_t connId() const noexcept { return connId_; }
        int64_t lastActivityMs() const noexcept
        {
            return lastActivityMs_.load(std::memory_order_relaxed);
        }

        void start()
        {
            armIdleTimer();
            auto self = shared_from_this();
            // Sniff initial bytes to distinguish HTTP/WebSocket upgrade vs legacy raw TCP NDJSON
            rawSocket_.async_read_some(
                buffer_.prepare(2048),
                net::bind_executor(
                    strand_,
                    [self](beast::error_code ec, std::size_t bytes) {
                        self->onInitialBytes(ec, bytes);
                    }));
        }

        void enqueueJson(const nlohmann::json &msg)
        {
            const std::string serialized =
                msg.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
            auto wsBuf = std::make_shared<const std::string>(serialized);
            auto tcpBuf = std::make_shared<const std::string>(serialized + "\n");
            enqueueShared(std::move(wsBuf), std::move(tcpBuf));
        }

        void enqueueShared(
            std::shared_ptr<const std::string> wsPayload,
            std::shared_ptr<const std::string> tcpLinePayload)
        {
            if (closing_.load(std::memory_order_relaxed)) return;
            auto self = shared_from_this();
            net::post(strand_, [self, ws = std::move(wsPayload), tcpLine = std::move(tcpLinePayload)]() mutable {
                if (self->closing_.load(std::memory_order_relaxed)) return;
                auto payload = (self->mode_ == Mode::WebSocket) ? std::move(ws) : std::move(tcpLine);
                if (!payload) return;

                if (self->writeQueue_.size() >= self->server_->options_.maxPendingWriteMessages
                    || (self->queuedBytes_ + payload->size()) > self->server_->options_.maxPendingWriteBytes) {
                    // Slow consumer backpressure protection
                    self->forceClose();
                    return;
                }
                self->queuedBytes_ += payload->size();
                self->writeQueue_.push_back(std::move(payload));
                if (!self->writing_) {
                    self->doWriteNext();
                }
            });
        }

        void forceClose()
        {
            bool expected = false;
            if (!closing_.compare_exchange_strong(expected, true)) {
                return;
            }
            auto self = shared_from_this();
            net::dispatch(strand_, [self]() {
                beast::error_code ec;
                self->idleTimer_.cancel();
                if (self->ws_) {
                    beast::get_lowest_layer(*self->ws_).socket().shutdown(tcp::socket::shutdown_both, ec);
                    beast::get_lowest_layer(*self->ws_).socket().close(ec);
                } else {
                    self->rawSocket_.shutdown(tcp::socket::shutdown_both, ec);
                    self->rawSocket_.close(ec);
                }
                self->cleanupRegistration();
            });
        }

    private:
        enum class Mode { Sniffing, WebSocket, RawTcp };

        void touchActivity() noexcept
        {
            lastActivityMs_.store(portable::nowMs(), std::memory_order_relaxed);
        }

        void armIdleTimer()
        {
            idleTimer_.expires_after(std::chrono::seconds(10));
            auto self = shared_from_this();
            idleTimer_.async_wait([self](beast::error_code ec) {
                if (ec || self->closing_.load(std::memory_order_relaxed)) return;
                const int64_t idle = portable::nowMs() - self->lastActivityMs();
                if (idle > self->server_->options_.heartbeatTimeoutMs) {
                    self->forceClose();
                    return;
                }
                self->armIdleTimer();
            });
        }

        void onInitialBytes(beast::error_code ec, std::size_t bytes)
        {
            if (ec || bytes == 0) {
                forceClose();
                return;
            }
            buffer_.commit(bytes);
            touchActivity();

            const auto data = buffer_.data();
            const std::string_view sv(
                static_cast<const char *>(data.data()),
                (std::min)(data.size(), std::size_t{8}));

            if (sv.rfind("GET ", 0) == 0 || sv.rfind("HEAD ", 0) == 0 || sv.rfind("POST ", 0) == 0) {
                readHttpUpgrade();
            } else {
                mode_ = Mode::RawTcp;
                drainRawTcpLines();
                doReadRawTcp();
            }
        }

        void readHttpUpgrade()
        {
            httpReq_ = std::make_shared<http::request<http::string_body>>();
            auto self = shared_from_this();
            http::async_read(
                rawSocket_,
                buffer_,
                *httpReq_,
                net::bind_executor(
                    strand_,
                    [self](beast::error_code ec, std::size_t) {
                        if (ec) {
                            self->forceClose();
                            return;
                        }
                        if (websocket::is_upgrade(*self->httpReq_)) {
                            self->upgradeToWebSocket();
                        } else {
                            self->serveHttpRequest();
                        }
                    }));
        }

        void serveHttpRequest()
        {
            const std::string target(httpReq_->target());
            const bool isHealth =
                (target == "/health" || target.rfind("/health?", 0) == 0
                 || target == "/metrics");

            auto res = std::make_shared<http::response<http::string_body>>(
                http::status::ok, httpReq_->version());
            res->set(http::field::server, "RemoteCtrl-BoostBeast-v2");
            res->keep_alive(false);

            if (isHealth) {
                const nlohmann::json health = {
                    {"status", "ok"},
                    {"protocol", kProtocolVersion},
                    {"ioBackend", SignalingServer::ioBackendName()},
                    {"workerThreads", server_->workers_.size()},
                    {"activeConnections", server_->activeConnections_.load(std::memory_order_relaxed)},
                    {"registeredUsers", server_->registeredUsers_.load(std::memory_order_relaxed)}
                };
                res->set(http::field::content_type, "application/json; charset=utf-8");
                res->body() = health.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
            } else {
                res->set(http::field::content_type, "text/html; charset=utf-8");
                res->set(http::field::cache_control, "no-store");
                res->body() = std::string(kWebPortalHtml);
            }
            res->prepare_payload();

            auto self = shared_from_this();
            http::async_write(
                rawSocket_,
                *res,
                net::bind_executor(strand_, [self, res](beast::error_code, std::size_t) {
                    self->forceClose();
                }));
        }

        void upgradeToWebSocket()
        {
            mode_ = Mode::WebSocket;
            ws_ = std::make_unique<websocket::stream<beast::tcp_stream>>(std::move(rawSocket_));
            ws_->text(true);
            ws_->read_message_max(kMaxMessageBytes);

            websocket::stream_base::timeout opt{};
            opt.handshake_timeout = std::chrono::seconds(15);
            opt.idle_timeout = std::chrono::milliseconds(server_->options_.heartbeatTimeoutMs);
            opt.keep_alive_pings = true;
            ws_->set_option(opt);

            ws_->set_option(websocket::stream_base::decorator(
                [](websocket::response_type &res) {
                    res.set(http::field::server, "RemoteCtrl-WS-v2");
                }));

            auto self = shared_from_this();
            ws_->control_callback(
                [self](websocket::frame_type, beast::string_view) {
                    self->touchActivity();
                });

            auto req = std::exchange(httpReq_, nullptr);
            ws_->async_accept(
                *req,
                net::bind_executor(strand_, [self](beast::error_code ec) {
                    if (ec) {
                        self->forceClose();
                        return;
                    }
                    // Process any leftover frames and begin async WebSocket read loop
                    self->buffer_.consume(self->buffer_.size());
                    self->doReadWebSocket();
                }));
        }

        void doReadWebSocket()
        {
            if (closing_.load(std::memory_order_relaxed) || !ws_) return;
            auto self = shared_from_this();
            ws_->async_read(
                buffer_,
                net::bind_executor(
                    strand_,
                    [self](beast::error_code ec, std::size_t) {
                        if (ec) {
                            self->forceClose();
                            return;
                        }
                        self->touchActivity();
                        std::string text = beast::buffers_to_string(self->buffer_.data());
                        self->buffer_.consume(self->buffer_.size());
                        if (!self->checkRateLimit()) {
                            self->sendErrorAndClose("rate_limited", "请求过于频繁");
                            return;
                        }
                        self->server_->handleIncomingMessage(self, text);
                        self->doReadWebSocket();
                    }));
        }

        void doReadRawTcp()
        {
            if (closing_.load(std::memory_order_relaxed)) return;
            auto self = shared_from_this();
            rawSocket_.async_read_some(
                buffer_.prepare(16 * 1024),
                net::bind_executor(
                    strand_,
                    [self](beast::error_code ec, std::size_t bytes) {
                        if (ec || bytes == 0) {
                            self->forceClose();
                            return;
                        }
                        self->touchActivity();
                        self->buffer_.commit(bytes);
                        if (self->buffer_.size() > kMaxMessageBytes) {
                            self->sendErrorAndClose("message_too_large", "单条消息超过上限");
                            return;
                        }
                        if (!self->drainRawTcpLines()) {
                            return;
                        }
                        self->doReadRawTcp();
                    }));
        }

        bool drainRawTcpLines()
        {
            while (buffer_.size() > 0 && !closing_.load(std::memory_order_relaxed)) {
                const auto data = buffer_.data();
                const char *begin = static_cast<const char *>(data.data());
                const void *nlPtr = std::memchr(begin, '\n', data.size());
                if (!nlPtr) break;

                const size_t lineLen = static_cast<const char *>(nlPtr) - begin;
                std::string line(begin, lineLen);
                buffer_.consume(lineLen + 1);

                while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) {
                    line.pop_back();
                }
                if (line.empty()) continue;

                if (!checkRateLimit()) {
                    sendErrorAndClose("rate_limited", "请求过于频繁");
                    return false;
                }
                server_->handleIncomingMessage(shared_from_this(), line);
            }
            return true;
        }

        bool checkRateLimit() noexcept
        {
            const int64_t now = portable::nowMs();
            if (now - rateWindowStartMs_ >= 1000) {
                rateWindowStartMs_ = now;
                msgsInWindow_ = 0;
            }
            return (++msgsInWindow_) <= server_->options_.maxMessagesPerSecond;
        }

        void doWriteNext()
        {
            if (writeQueue_.empty() || closing_.load(std::memory_order_relaxed)) {
                writing_ = false;
                return;
            }
            writing_ = true;
            auto front = writeQueue_.front();
            auto self = shared_from_this();

            if (mode_ == Mode::WebSocket && ws_) {
                ws_->async_write(
                    net::buffer(*front),
                    net::bind_executor(
                        strand_,
                        [self, front](beast::error_code ec, std::size_t) {
                            self->onWriteDone(ec, front->size());
                        }));
            } else if (mode_ == Mode::RawTcp) {
                net::async_write(
                    rawSocket_,
                    net::buffer(*front),
                    net::bind_executor(
                        strand_,
                        [self, front](beast::error_code ec, std::size_t) {
                            self->onWriteDone(ec, front->size());
                        }));
            } else {
                writing_ = false;
            }
        }

        void onWriteDone(beast::error_code ec, size_t bytesSent)
        {
            if (ec) {
                writing_ = false;
                forceClose();
                return;
            }
            if (!writeQueue_.empty()) {
                writeQueue_.pop_front();
            }
            queuedBytes_ = (queuedBytes_ >= bytesSent) ? (queuedBytes_ - bytesSent) : 0;
            if (closeAfterFlush_ && writeQueue_.empty()) {
                writing_ = false;
                forceClose();
                return;
            }
            doWriteNext();
        }

        void sendErrorAndClose(const std::string &code, const std::string &detail)
        {
            closeAfterFlush_ = true;
            enqueueJson({
                {"v", kProtocolVersion},
                {"type", "error"},
                {"code", code},
                {"detail", detail}
            });
        }

        void cleanupRegistration()
        {
            if (!closedCounted_.exchange(true)) {
                server_->onConnectionClosed(connId_, registeredUserId_, watchedPeers_);
            }
        }

    public:
        void setRegisteredUserId(std::string uid) { registeredUserId_ = std::move(uid); }
        const std::string &registeredUserId() const noexcept { return registeredUserId_; }

        std::vector<std::string> replaceWatchedPeers(const std::vector<std::string> &nextPeers)
        {
            std::vector<std::string> old(watchedPeers_.begin(), watchedPeers_.end());
            watchedPeers_.clear();
            for (const auto &p : nextPeers) {
                if (watchedPeers_.size() >= kMaxWatchedPeersPerConn) break;
                if (isValidUserId(p) && p != registeredUserId_) {
                    watchedPeers_.insert(p);
                }
            }
            return old;
        }

    private:
        std::shared_ptr<Impl> server_;
        net::strand<net::io_context::executor_type> strand_;
        tcp::socket rawSocket_;
        std::unique_ptr<websocket::stream<beast::tcp_stream>> ws_;
        std::shared_ptr<http::request<http::string_body>> httpReq_;
        beast::flat_buffer buffer_;
        net::steady_timer idleTimer_;

        uint64_t connId_ = 0;
        Mode mode_ = Mode::Sniffing;
        std::atomic<int64_t> lastActivityMs_{0};
        int64_t rateWindowStartMs_ = 0;
        int msgsInWindow_ = 0;

        std::deque<std::shared_ptr<const std::string>> writeQueue_;
        size_t queuedBytes_ = 0;
        bool writing_ = false;
        bool closeAfterFlush_ = false;
        std::atomic_bool closing_{false};
        std::atomic_bool closedCounted_{false};

        std::string registeredUserId_;
        std::unordered_set<std::string> watchedPeers_;
    };

    // ------------------------------------------------------------------------
    // 64-Way Cache-Line-Padded Sharded State Tables (Zero Global Lock!)
    // ------------------------------------------------------------------------
    struct UserRecord
    {
        std::shared_ptr<Session> session;
        uint64_t connId = 0;
        std::string deviceName;
        std::string state = "idle"; // "idle" | "connecting" | "busy"
        std::string peerId;
        std::string sessionId;
        std::string inviteId;
        int64_t stateChangedAtMs = 0;
    };

#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4324)
#endif
    struct alignas(64) UserShard
    {
        mutable std::shared_mutex mutex;
        std::unordered_map<std::string, UserRecord> users;
        // Reverse subscription map: targetUserId -> (subscriberConnId -> weak_ptr<Session>)
        std::unordered_map<std::string, std::unordered_map<uint64_t, std::weak_ptr<Session>>> watchers;
    };

    struct InviteEntry
    {
        std::string inviteId;
        std::string callerId;
        std::string calleeId;
        int64_t createdAtMs = 0;
    };

    struct alignas(64) InviteShard
    {
        mutable std::mutex mutex;
        std::unordered_map<std::string, InviteEntry> invites;
    };
#ifdef _MSC_VER
#pragma warning(pop)
#endif

    explicit Impl(SignalingServerOptions opts)
        : options_(std::move(opts)),
          ioContext_(static_cast<int>(
              options_.workerThreads > 0
                  ? options_.workerThreads
                  : (std::max)(size_t{2}, static_cast<size_t>(std::thread::hardware_concurrency())))),
          acceptor_(ioContext_),
          sweeperTimer_(ioContext_)
    {
    }

    ~Impl()
    {
        close();
    }

    bool listen(const std::string &bindAddress, uint16_t port)
    {
        close();
        if (ioContext_.stopped()) {
            ioContext_.restart();
        }

        beast::error_code ec;
        net::ip::address ipAddr = net::ip::address_v4::any();
        if (!bindAddress.empty() && bindAddress != "0.0.0.0") {
            ipAddr = net::ip::make_address(bindAddress, ec);
            if (ec) {
                setError("无效的监听地址: " + ec.message());
                return false;
            }
        }

        const tcp::endpoint endpoint(ipAddr, port);
        acceptor_.open(endpoint.protocol(), ec);
        if (ec) {
            setError("打开监听 Socket 失败: " + ec.message());
            return false;
        }

        acceptor_.set_option(net::socket_base::reuse_address(true), ec);
        acceptor_.bind(endpoint, ec);
        if (ec) {
            setError("绑定端口失败: " + ec.message());
            acceptor_.close(ec);
            return false;
        }

        acceptor_.listen(options_.maxPendingConnections, ec);
        if (ec) {
            setError("启动监听失败: " + ec.message());
            acceptor_.close(ec);
            return false;
        }

        boundPort_.store(acceptor_.local_endpoint(ec).port(), std::memory_order_relaxed);
        stopping_.store(false);
        workGuard_.emplace(net::make_work_guard(ioContext_));
        doAccept();
        armMaintenanceSweeper();
        return true;
    }

    void startWorkers(size_t threadCount)
    {
        std::lock_guard lock(workerMutex_);
        if (!workers_.empty()) return;

        const size_t n = threadCount > 0
            ? threadCount
            : (options_.workerThreads > 0
                   ? options_.workerThreads
                   : (std::max)(size_t{2}, static_cast<size_t>(std::thread::hardware_concurrency())));

        workers_.reserve(n);
        for (size_t i = 0; i < n; ++i) {
            workers_.emplace_back([this]() {
                ioContext_.run();
            });
        }
    }

    void pollOnce(int timeoutMs)
    {
        {
            std::lock_guard lock(workerMutex_);
            if (!workers_.empty()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(timeoutMs));
                return;
            }
        }
        if (ioContext_.stopped()) {
            ioContext_.restart();
        }
        ioContext_.run_for(std::chrono::milliseconds((std::max)(1, timeoutMs)));
    }

    void close()
    {
        bool expected = false;
        if (!stopping_.compare_exchange_strong(expected, true)) {
            std::lock_guard lock(workerMutex_);
            for (auto &t : workers_) {
                if (t.joinable()) t.join();
            }
            workers_.clear();
            return;
        }

        beast::error_code ec;
        acceptor_.close(ec);
        sweeperTimer_.cancel();

        // Snapshot all active sessions across shards and close cleanly
        std::vector<std::shared_ptr<Session>> sessionsToClose;
        for (auto &shard : userShards_) {
            std::unique_lock lock(shard.mutex);
            for (auto &[uid, rec] : shard.users) {
                if (rec.session) sessionsToClose.push_back(rec.session);
            }
            shard.users.clear();
            shard.watchers.clear();
        }
        for (auto &invShard : inviteShards_) {
            std::lock_guard lock(invShard.mutex);
            invShard.invites.clear();
        }
        for (auto &s : sessionsToClose) {
            s->forceClose();
        }

        workGuard_.reset();
        ioContext_.stop();

        {
            std::lock_guard lock(workerMutex_);
            for (auto &t : workers_) {
                if (t.joinable()) t.join();
            }
            workers_.clear();
        }

        activeConnections_.store(0, std::memory_order_relaxed);
        registeredUsers_.store(0, std::memory_order_relaxed);
    }

    void setSecretKey(const std::string &key)
    {
        std::unique_lock lock(secretMutex_);
        options_.secretKey = key;
    }

    std::string getSecretKey() const
    {
        std::shared_lock lock(secretMutex_);
        return options_.secretKey;
    }

    // ------------------------------------------------------------------------
    // Connection Accept & Maintenance
    // ------------------------------------------------------------------------
    void doAccept()
    {
        if (stopping_.load(std::memory_order_relaxed) || !acceptor_.is_open()) return;

        auto self = shared_from_this();
        acceptor_.async_accept(
            net::make_strand(ioContext_),
            [self](beast::error_code ec, tcp::socket socket) {
                if (!ec && !self->stopping_.load(std::memory_order_relaxed)) {
                    const size_t cur =
                        self->activeConnections_.fetch_add(1, std::memory_order_relaxed) + 1;
                    if (cur > self->options_.maxActiveConnections) {
                        self->activeConnections_.fetch_sub(1, std::memory_order_relaxed);
                        beast::error_code closeEc;
                        socket.close(closeEc);
                    } else {
                        const uint64_t cid =
                            self->nextConnId_.fetch_add(1, std::memory_order_relaxed);
                        std::make_shared<Session>(self, std::move(socket), cid)->start();
                    }
                }
                if (!self->stopping_.load(std::memory_order_relaxed) && self->acceptor_.is_open()) {
                    self->doAccept();
                }
            });
    }

    void armMaintenanceSweeper()
    {
        if (stopping_.load(std::memory_order_relaxed)) return;
        sweeperTimer_.expires_after(std::chrono::seconds(5));
        auto self = shared_from_this();
        sweeperTimer_.async_wait([self](beast::error_code ec) {
            if (ec || self->stopping_.load(std::memory_order_relaxed)) return;
            self->sweepExpiredInvites();
            self->armMaintenanceSweeper();
        });
    }

    void sweepExpiredInvites()
    {
        const int64_t now = portable::nowMs();
        std::vector<InviteEntry> expired;

        for (auto &shard : inviteShards_) {
            std::lock_guard lock(shard.mutex);
            for (auto it = shard.invites.begin(); it != shard.invites.end();) {
                if (now - it->second.createdAtMs > options_.inviteTimeoutMs) {
                    expired.push_back(it->second);
                    it = shard.invites.erase(it);
                } else {
                    ++it;
                }
            }
        }

        for (const auto &inv : expired) {
            clearUserInviteState(inv.callerId, inv.inviteId);
            clearUserInviteState(inv.calleeId, inv.inviteId);
            routeDirectJson(inv.callerId, {
                {"v", kProtocolVersion},
                {"type", "session.reject"},
                {"fromUserId", inv.calleeId},
                {"inviteId", inv.inviteId},
                {"reason", "invite_timeout"}
            });
        }
    }

    // ------------------------------------------------------------------------
    // Message Dispatch (Lock-Free Per Connection + Sharded Lookup)
    // ------------------------------------------------------------------------
    void handleIncomingMessage(
        const std::shared_ptr<Session> &sender, const std::string &rawText)
    {
        nlohmann::json message;
        try {
            message = nlohmann::json::parse(rawText);
            if (!message.is_object()) {
                sendError(sender, "bad_message", {}, "消息必须是 JSON 对象");
                return;
            }
        } catch (...) {
            sendError(sender, "invalid_json", {}, "无法解析 JSON 消息");
            return;
        }

        const std::string type = message.value("type", std::string{});
        if (type.empty()) {
            sendError(sender, "missing_type");
            return;
        }

        if (type == "ping") {
            sender->enqueueJson({
                {"v", kProtocolVersion},
                {"type", "pong"},
                {"timestamp", portable::nowMs()}
            });
            return;
        }

        if (type == "register") {
            handleRegister(sender, message);
            return;
        }

        const std::string senderId = sender->registeredUserId();
        if (senderId.empty()) {
            sendError(sender, "not_registered", {}, "请先完成 register 握手");
            return;
        }

        if (type == "presence.subscribe") {
            handleSubscribe(sender, message);
            return;
        }

        if (type == "presence.query") {
            handlePresenceQuery(sender, message);
            return;
        }

        if (type.rfind("session.", 0) == 0 || type.rfind("webrtc.", 0) == 0) {
            handleV2Message(sender, senderId, type, message);
            return;
        }

        if (type == "offer" || type == "answer"
            || type == "ice-candidate" || type == "hangup") {
            handleLegacyV1Message(sender, senderId, type, message);
            return;
        }

        sendError(sender, "unsupported_message", {}, type);
    }

    void handleRegister(
        const std::shared_ptr<Session> &sender, const nlohmann::json &msg)
    {
        const std::string rawId = msg.value("userId", std::string{});
        if (!isValidUserId(rawId)) {
            sendError(sender, "invalid_user_id", {}, "设备 ID 非法");
            return;
        }

        const std::string secret = getSecretKey();
        if (!secret.empty()) {
            const int64_t ts = msg.value("timestamp", int64_t{0});
            const std::string token = msg.value("token", std::string{});
            if (std::llabs(portable::nowMs() - ts) > kTokenValidityWindowMs) {
                sendError(sender, "auth_expired", {}, "鉴权时间戳已过期");
                return;
            }
            const std::string expected = generateToken(secret, rawId, ts);
            if (!portable::constantTimeEquals(token, expected)) {
                sendError(sender, "auth_failed", {}, "HMAC 鉴权签名不匹配");
                return;
            }
        }

        // If this connection was previously registered under another ID, release old ID
        const std::string prevId = sender->registeredUserId();
        if (!prevId.empty() && prevId != rawId) {
            unregisterUserIfMatch(prevId, sender->connId());
        }

        std::string rawName = msg.value("deviceName", std::string{});
        if (rawName.size() > 64) {
            rawName.resize(64);
        }

        std::shared_ptr<Session> evictedSession;
        {
            auto &shard = userShards_[shardIndex(rawId)];
            std::unique_lock lock(shard.mutex);
            auto it = shard.users.find(rawId);
            if (it != shard.users.end() && it->second.connId != sender->connId()) {
                evictedSession = it->second.session;
            } else if (it == shard.users.end()) {
                registeredUsers_.fetch_add(1, std::memory_order_relaxed);
            }
            UserRecord &rec = shard.users[rawId];
            rec.session = sender;
            rec.connId = sender->connId();
            rec.deviceName = rawName;
            rec.state = "idle";
            rec.peerId.clear();
            rec.sessionId.clear();
            rec.inviteId.clear();
            rec.stateChangedAtMs = portable::nowMs();
        }

        if (evictedSession) {
            evictedSession->enqueueJson({
                {"v", kProtocolVersion},
                {"type", "error"},
                {"code", "duplicate_login"},
                {"detail", "该设备 ID 已在新连接上线"}
            });
            evictedSession->forceClose();
        }

        sender->setRegisteredUserId(rawId);

        std::vector<std::string> watchList;
        if (msg.contains("watchPeers") && msg["watchPeers"].is_array()) {
            for (const auto &item : msg["watchPeers"]) {
                if (item.is_string()) watchList.push_back(item.get<std::string>());
            }
        }
        updateWatchSubscriptions(sender, watchList);

        sender->enqueueJson({
            {"v", kProtocolVersion},
            {"type", "registered"},
            {"userId", rawId},
            {"proto", kProtocolVersion},
            {"transport", "boost.beast.ws"}
        });

        sendInitialPresenceSnapshot(sender, rawId, watchList);
        notifyPresenceChange(rawId, true, "idle", rawName);
    }

    void handleSubscribe(
        const std::shared_ptr<Session> &sender, const nlohmann::json &msg)
    {
        std::vector<std::string> peers;
        if (msg.contains("peerIds") && msg["peerIds"].is_array()) {
            for (const auto &item : msg["peerIds"]) {
                if (item.is_string()) peers.push_back(item.get<std::string>());
            }
        }
        updateWatchSubscriptions(sender, peers);
        if (msg.contains("discover") && msg["discover"] == true) {
            sendInitialPresenceSnapshot(sender, sender->registeredUserId(), peers);
        } else {
            sendTargetedPresenceSnapshot(sender, peers);
        }
    }

    void handlePresenceQuery(
        const std::shared_ptr<Session> &sender, const nlohmann::json &msg)
    {
        std::vector<std::string> peers;
        if (msg.contains("peerIds") && msg["peerIds"].is_array()) {
            for (const auto &item : msg["peerIds"]) {
                if (item.is_string()) peers.push_back(item.get<std::string>());
            }
        }
        if (peers.empty()) {
            sendInitialPresenceSnapshot(sender, sender->registeredUserId(), {});
        } else {
            sendTargetedPresenceSnapshot(sender, peers);
        }
    }

    void handleV2Message(
        const std::shared_ptr<Session> &sender,
        const std::string &senderId,
        const std::string &type,
        nlohmann::json &msg)
    {
        const std::string toId = msg.value("toUserId", std::string{});
        if (!isValidUserId(toId) || toId == senderId) {
            sendError(sender, "invalid_target", toId);
            return;
        }

        if (type == "session.invite") {
            const std::string inviteId = msg.value("inviteId", std::string{});
            if (inviteId.empty() || inviteId.size() > 64) {
                sendError(sender, "invalid_invite_id", toId);
                return;
            }

            // Atomically verify target is online & idle
            std::shared_ptr<Session> targetSession;
            std::string rejectCode;
            {
                auto &tShard = userShards_[shardIndex(toId)];
                std::unique_lock lock(tShard.mutex);
                auto it = tShard.users.find(toId);
                if (it == tShard.users.end() || !it->second.session) {
                    rejectCode = "peer_offline";
                } else if (it->second.state != "idle") {
                    rejectCode = "peer_busy";
                } else {
                    it->second.state = "connecting";
                    it->second.inviteId = inviteId;
                    it->second.stateChangedAtMs = portable::nowMs();
                    targetSession = it->second.session;
                }
            }
            if (!rejectCode.empty()) {
                sendError(sender, rejectCode, toId,
                          rejectCode == "peer_offline" ? "目标设备当前不在线" : "目标设备正忙");
                return;
            }

            {
                auto &sShard = userShards_[shardIndex(senderId)];
                std::unique_lock lock(sShard.mutex);
                auto it = sShard.users.find(senderId);
                if (it != sShard.users.end()) {
                    it->second.state = "connecting";
                    it->second.inviteId = inviteId;
                    it->second.stateChangedAtMs = portable::nowMs();
                }
            }

            {
                auto &iShard = inviteShards_[shardIndex(inviteId)];
                std::lock_guard lock(iShard.mutex);
                iShard.invites[inviteId] = InviteEntry{
                    inviteId, senderId, toId, portable::nowMs()
                };
            }

            notifyPresenceChange(senderId, true, "connecting");
            notifyPresenceChange(toId, true, "connecting");

            msg["fromUserId"] = senderId;
            targetSession->enqueueJson(msg);
            return;
        }

        if (type == "session.accept") {
            const std::string inviteId = msg.value("inviteId", std::string{});
            std::optional<InviteEntry> inv;
            {
                auto &iShard = inviteShards_[shardIndex(inviteId)];
                std::lock_guard lock(iShard.mutex);
                auto it = iShard.invites.find(inviteId);
                if (it != iShard.invites.end() && it->second.calleeId == senderId) {
                    inv = it->second;
                    iShard.invites.erase(it);
                }
            }

            if (!inv.has_value()
                || (portable::nowMs() - inv->createdAtMs) > options_.inviteTimeoutMs) {
                clearUserInviteState(senderId, inviteId);
                sendError(sender, "invite_expired", toId, "连接邀请已超时失效");
                return;
            }

            const std::string sessionId = portable::generateUuidV4();
            auto callerSess = bindUserSession(inv->callerId, inv->calleeId, sessionId);
            if (!callerSess) {
                clearUserInviteState(senderId, inviteId);
                sendError(sender, "peer_offline", inv->callerId, "发起方已离线");
                return;
            }
            bindUserSession(inv->calleeId, inv->callerId, sessionId);

            notifyPresenceChange(inv->callerId, true, "busy");
            notifyPresenceChange(inv->calleeId, true, "busy");

            const nlohmann::json perms = msg.value("permissions", nlohmann::json::object());
            nlohmann::json iceServers = nlohmann::json::array();
            if (!options_.stunUrl.empty()) {
                iceServers.push_back({{"urls", options_.stunUrl}});
            }
            iceServers.push_back({{"urls", "stun:stun.miwifi.com:3478"}});
            iceServers.push_back({{"urls", "stun:stun.qq.com:3478"}});
            if (!options_.turnUrl.empty() && !options_.turnUsername.empty()) {
                iceServers.push_back({
                    {"urls", options_.turnUrl},
                    {"username", options_.turnUsername},
                    {"credential", options_.turnPassword}
                });
            }

            // Notify Host (callee) FIRST so HostSession is ready before Controller sends webrtc.offer
            sender->enqueueJson({
                {"v", kProtocolVersion},
                {"type", "session.accepted"},
                {"inviteId", inviteId},
                {"sessionId", sessionId},
                {"peerId", inv->callerId},
                {"permissions", perms},
                {"iceServers", iceServers}
            });
            callerSess->enqueueJson({
                {"v", kProtocolVersion},
                {"type", "session.accepted"},
                {"inviteId", inviteId},
                {"sessionId", sessionId},
                {"peerId", inv->calleeId},
                {"permissions", perms},
                {"iceServers", std::move(iceServers)}
            });
            return;
        }

        if (type == "session.reject") {
            const std::string inviteId = msg.value("inviteId", std::string{});
            std::optional<InviteEntry> inv;
            {
                auto &iShard = inviteShards_[shardIndex(inviteId)];
                std::lock_guard lock(iShard.mutex);
                auto it = iShard.invites.find(inviteId);
                if (it != iShard.invites.end()
                    && (it->second.calleeId == senderId || it->second.callerId == senderId)) {
                    inv = it->second;
                    iShard.invites.erase(it);
                }
            }
            if (inv.has_value()) {
                clearUserInviteState(inv->callerId, inviteId);
                clearUserInviteState(inv->calleeId, inviteId);
            }
            routeDirectJson(toId, {
                {"v", kProtocolVersion},
                {"type", "session.reject"},
                {"fromUserId", senderId},
                {"inviteId", inviteId},
                {"reason", msg.value("reason", std::string("rejected"))}
            });
            return;
        }

        if (type == "session.end") {
            const std::string reqSid = msg.value("sessionId", std::string{});
            if (!validateSenderSession(senderId, toId, reqSid)) {
                sendError(sender, "session_mismatch", toId);
                return;
            }
            teardownUserSession(
                senderId, true, msg.value("reason", std::string("normal")));
            return;
        }

        if (type == "webrtc.offer" || type == "webrtc.answer" || type == "webrtc.ice") {
            const std::string reqSid = msg.value("sessionId", std::string{});
            if (!validateSenderSession(senderId, toId, reqSid)) {
                sendError(sender, "session_mismatch", toId, "会话 ID 校验不通过");
                return;
            }
            msg["fromUserId"] = senderId;
            if (!routeDirectJson(toId, msg)) {
                sendError(sender, "peer_offline", toId);
            }
        }
    }

    void handleLegacyV1Message(
        const std::shared_ptr<Session> &sender,
        const std::string &senderId,
        const std::string &type,
        nlohmann::json &msg)
    {
        const std::string toId = msg.value("toUserId", std::string{});
        if (!isValidUserId(toId) || toId == senderId) {
            sendError(sender, "invalid_target", toId);
            return;
        }
        if (type == "hangup") {
            teardownUserSession(senderId, false, "hangup");
            msg["fromUserId"] = senderId;
            routeDirectJson(toId, msg);
            return;
        }
        msg["fromUserId"] = senderId;
        if (!routeDirectJson(toId, msg)) {
            sendError(sender, "peer_offline", toId);
        }
    }

    // ------------------------------------------------------------------------
    // Sharded Helpers (Single-Shard Scoped Locks Only -> Zero Deadlocks!)
    // ------------------------------------------------------------------------
    bool validateSenderSession(
        const std::string &senderId,
        const std::string &expectedPeer,
        const std::string &expectedSessionId) const
    {
        if (expectedSessionId.empty()) return false;
        const auto &shard = userShards_[shardIndex(senderId)];
        std::shared_lock lock(shard.mutex);
        auto it = shard.users.find(senderId);
        if (it == shard.users.end()) return false;
        return it->second.sessionId == expectedSessionId
            && it->second.peerId == expectedPeer;
    }

    std::shared_ptr<Session> bindUserSession(
        const std::string &userId,
        const std::string &peerId,
        const std::string &sessionId)
    {
        auto &shard = userShards_[shardIndex(userId)];
        std::unique_lock lock(shard.mutex);
        auto it = shard.users.find(userId);
        if (it == shard.users.end() || !it->second.session) {
            return nullptr;
        }
        it->second.state = "busy";
        it->second.peerId = peerId;
        it->second.sessionId = sessionId;
        it->second.inviteId.clear();
        it->second.stateChangedAtMs = portable::nowMs();
        return it->second.session;
    }

    void clearUserInviteState(const std::string &userId, const std::string &inviteId)
    {
        bool becameIdle = false;
        {
            auto &shard = userShards_[shardIndex(userId)];
            std::unique_lock lock(shard.mutex);
            auto it = shard.users.find(userId);
            if (it != shard.users.end() && it->second.inviteId == inviteId) {
                it->second.inviteId.clear();
                if (it->second.sessionId.empty()) {
                    it->second.state = "idle";
                    it->second.stateChangedAtMs = portable::nowMs();
                    becameIdle = true;
                }
            }
        }
        if (becameIdle) {
            notifyPresenceChange(userId, true, "idle");
        }
    }

    void teardownUserSession(
        const std::string &userId, bool notifyPeer, const std::string &reason)
    {
        std::string peerId;
        std::string sessionId;
        {
            auto &shard = userShards_[shardIndex(userId)];
            std::unique_lock lock(shard.mutex);
            auto it = shard.users.find(userId);
            if (it != shard.users.end()) {
                peerId = std::move(it->second.peerId);
                sessionId = std::move(it->second.sessionId);
                it->second.peerId.clear();
                it->second.sessionId.clear();
                it->second.inviteId.clear();
                it->second.state = "idle";
                it->second.stateChangedAtMs = portable::nowMs();
            }
        }
        notifyPresenceChange(userId, true, "idle");

        if (!peerId.empty()) {
            bool peerUpdated = false;
            {
                auto &pShard = userShards_[shardIndex(peerId)];
                std::unique_lock lock(pShard.mutex);
                auto it = pShard.users.find(peerId);
                if (it != pShard.users.end() && it->second.peerId == userId) {
                    it->second.peerId.clear();
                    it->second.sessionId.clear();
                    it->second.inviteId.clear();
                    it->second.state = "idle";
                    it->second.stateChangedAtMs = portable::nowMs();
                    peerUpdated = true;
                }
            }
            if (peerUpdated) {
                notifyPresenceChange(peerId, true, "idle");
            }
            if (notifyPeer) {
                routeDirectJson(peerId, {
                    {"v", kProtocolVersion},
                    {"type", "session.end"},
                    {"fromUserId", userId},
                    {"sessionId", sessionId},
                    {"reason", reason}
                });
            }
        }
    }

    bool routeDirectJson(const std::string &targetUserId, const nlohmann::json &msg)
    {
        std::shared_ptr<Session> target;
        {
            const auto &shard = userShards_[shardIndex(targetUserId)];
            std::shared_lock lock(shard.mutex);
            auto it = shard.users.find(targetUserId);
            if (it != shard.users.end()) {
                target = it->second.session;
            }
        }
        if (!target) return false;
        target->enqueueJson(msg);
        return true;
    }

    void sendError(
        const std::shared_ptr<Session> &session,
        const std::string &code,
        const std::string &targetUserId = {},
        const std::string &detail = {})
    {
        nlohmann::json err = {
            {"v", kProtocolVersion},
            {"type", "error"},
            {"code", code}
        };
        if (!targetUserId.empty()) err["targetUserId"] = targetUserId;
        if (!detail.empty()) err["detail"] = detail;
        session->enqueueJson(err);
    }

    // ------------------------------------------------------------------------
    // Scalable O(W) Reverse-Index Subscription Presence Engine
    // ------------------------------------------------------------------------
    void updateWatchSubscriptions(
        const std::shared_ptr<Session> &subscriber,
        const std::vector<std::string> &nextWatched)
    {
        const uint64_t cid = subscriber->connId();
        const auto oldPeers = subscriber->replaceWatchedPeers(nextWatched);

        for (const auto &oldTarget : oldPeers) {
            auto &shard = userShards_[shardIndex(oldTarget)];
            std::unique_lock lock(shard.mutex);
            auto wIt = shard.watchers.find(oldTarget);
            if (wIt != shard.watchers.end()) {
                wIt->second.erase(cid);
                if (wIt->second.empty()) {
                    shard.watchers.erase(wIt);
                }
            }
        }

        for (const auto &target : nextWatched) {
            if (!isValidUserId(target) || target == subscriber->registeredUserId()) continue;
            auto &shard = userShards_[shardIndex(target)];
            std::unique_lock lock(shard.mutex);
            shard.watchers[target][cid] = subscriber;
        }
    }

    void sendInitialPresenceSnapshot(
        const std::shared_ptr<Session> &receiver,
        const std::string &selfId,
        const std::vector<std::string> &watchedPeers)
    {
        const size_t totalOnline = registeredUsers_.load(std::memory_order_relaxed);
        if (totalOnline <= options_.autoBroadcastThreshold) {
            // Small cluster / LAN convenience mode: send full online peer snapshot
            nlohmann::json users = nlohmann::json::array();
            nlohmann::json states = nlohmann::json::object();
            nlohmann::json names = nlohmann::json::object();
            for (const auto &shard : userShards_) {
                std::shared_lock lock(shard.mutex);
                for (const auto &[uid, rec] : shard.users) {
                    if (uid == selfId || !rec.session) continue;
                    users.push_back(uid);
                    states[uid] = rec.state;
                    if (!rec.deviceName.empty()) {
                        names[uid] = rec.deviceName;
                    }
                }
            }
            receiver->enqueueJson({
                {"v", kProtocolVersion},
                {"type", "presence_snapshot"},
                {"users", std::move(users)},
                {"states", std::move(states)},
                {"names", std::move(names)}
            });
        } else {
            // High-concurrency C10K/C100K mode: only query subscribed watchPeers O(W)!
            sendTargetedPresenceSnapshot(receiver, watchedPeers);
        }
    }

    void sendTargetedPresenceSnapshot(
        const std::shared_ptr<Session> &receiver,
        const std::vector<std::string> &targets)
    {
        nlohmann::json users = nlohmann::json::array();
        nlohmann::json states = nlohmann::json::object();
        nlohmann::json names = nlohmann::json::object();
        for (const auto &uid : targets) {
            if (!isValidUserId(uid)) continue;
            const auto &shard = userShards_[shardIndex(uid)];
            std::shared_lock lock(shard.mutex);
            auto it = shard.users.find(uid);
            if (it != shard.users.end() && it->second.session) {
                users.push_back(uid);
                states[uid] = it->second.state;
                if (!it->second.deviceName.empty()) {
                    names[uid] = it->second.deviceName;
                }
            }
        }
        receiver->enqueueJson({
            {"v", kProtocolVersion},
            {"type", "presence_snapshot"},
            {"users", std::move(users)},
            {"states", std::move(states)},
            {"names", std::move(names)}
        });
    }

    void notifyPresenceChange(
        const std::string &changedUserId,
        bool online,
        const std::string &state,
        const std::string &deviceName = {})
    {
        nlohmann::json change = {{"userId", changedUserId}, {"online", online}};
        if (online) {
            change["state"] = state;
            if (!deviceName.empty()) {
                change["name"] = deviceName;
            }
        }

        const nlohmann::json msg = {
            {"v", kProtocolVersion},
            {"type", "presence_batch"},
            {"changes", nlohmann::json::array({change})}
        };
        const auto wsBuf = std::make_shared<const std::string>(
            msg.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace));
        const auto tcpBuf = std::make_shared<const std::string>(*wsBuf + "\n");

        std::vector<std::shared_ptr<Session>> recipients;
        const size_t totalOnline = registeredUsers_.load(std::memory_order_relaxed);

        if (totalOnline <= options_.autoBroadcastThreshold) {
            recipients.reserve(totalOnline);
            for (const auto &shard : userShards_) {
                std::shared_lock lock(shard.mutex);
                for (const auto &[uid, rec] : shard.users) {
                    if (uid != changedUserId && rec.session) {
                        recipients.push_back(rec.session);
                    }
                }
            }
        } else {
            // High-concurrency O(W) fan-out ONLY to explicit subscribers!
            auto &shard = userShards_[shardIndex(changedUserId)];
            std::unique_lock lock(shard.mutex);
            auto wIt = shard.watchers.find(changedUserId);
            if (wIt != shard.watchers.end()) {
                for (auto it = wIt->second.begin(); it != wIt->second.end();) {
                    if (auto sp = it->second.lock()) {
                        recipients.push_back(std::move(sp));
                        ++it;
                    } else {
                        it = wIt->second.erase(it);
                    }
                }
            }
        }

        for (auto &sess : recipients) {
            sess->enqueueShared(wsBuf, tcpBuf);
        }
    }

    void unregisterUserIfMatch(const std::string &userId, uint64_t connId)
    {
        std::string peerToRelease;
        std::string sessionToRelease;
        std::string inviteToRelease;
        bool removed = false;

        {
            auto &shard = userShards_[shardIndex(userId)];
            std::unique_lock lock(shard.mutex);
            auto it = shard.users.find(userId);
            if (it != shard.users.end() && it->second.connId == connId) {
                peerToRelease = std::move(it->second.peerId);
                sessionToRelease = std::move(it->second.sessionId);
                inviteToRelease = std::move(it->second.inviteId);
                shard.users.erase(it);
                removed = true;
            }
        }

        if (!removed) return;
        registeredUsers_.fetch_sub(1, std::memory_order_relaxed);

        if (!inviteToRelease.empty()) {
            std::optional<InviteEntry> inv;
            {
                auto &iShard = inviteShards_[shardIndex(inviteToRelease)];
                std::lock_guard lock(iShard.mutex);
                auto it = iShard.invites.find(inviteToRelease);
                if (it != iShard.invites.end()) {
                    inv = it->second;
                    iShard.invites.erase(it);
                }
            }
            if (inv.has_value()) {
                const std::string other =
                    (inv->callerId == userId) ? inv->calleeId : inv->callerId;
                clearUserInviteState(other, inviteToRelease);
                routeDirectJson(other, {
                    {"v", kProtocolVersion},
                    {"type", "session.reject"},
                    {"fromUserId", userId},
                    {"inviteId", inviteToRelease},
                    {"reason", "peer_disconnected"}
                });
            }
        }

        if (!peerToRelease.empty()) {
            bool peerReset = false;
            {
                auto &pShard = userShards_[shardIndex(peerToRelease)];
                std::unique_lock lock(pShard.mutex);
                auto it = pShard.users.find(peerToRelease);
                if (it != pShard.users.end() && it->second.peerId == userId) {
                    it->second.peerId.clear();
                    it->second.sessionId.clear();
                    it->second.state = "idle";
                    it->second.stateChangedAtMs = portable::nowMs();
                    peerReset = true;
                }
            }
            if (peerReset) {
                notifyPresenceChange(peerToRelease, true, "idle");
            }
            routeDirectJson(peerToRelease, {
                {"v", kProtocolVersion},
                {"type", "session.end"},
                {"fromUserId", userId},
                {"sessionId", sessionToRelease},
                {"reason", "peer_disconnected"}
            });
        }

        notifyPresenceChange(userId, false, "offline");
    }

    void onConnectionClosed(
        uint64_t connId,
        const std::string &userId,
        const std::unordered_set<std::string> &watched)
    {
        for (const auto &target : watched) {
            auto &shard = userShards_[shardIndex(target)];
            std::unique_lock lock(shard.mutex);
            auto wIt = shard.watchers.find(target);
            if (wIt != shard.watchers.end()) {
                wIt->second.erase(connId);
                if (wIt->second.empty()) {
                    shard.watchers.erase(wIt);
                }
            }
        }
        if (!userId.empty()) {
            unregisterUserIfMatch(userId, connId);
        }
        activeConnections_.fetch_sub(1, std::memory_order_relaxed);
    }

    void setError(std::string err)
    {
        std::lock_guard lock(errorMutex_);
        errorString_ = std::move(err);
    }

    std::string errorString() const
    {
        std::lock_guard lock(errorMutex_);
        return errorString_;
    }

    SignalingServerOptions options_;
    mutable std::shared_mutex secretMutex_;
    mutable std::mutex errorMutex_;
    std::string errorString_;

    net::io_context ioContext_;
    std::optional<net::executor_work_guard<net::io_context::executor_type>> workGuard_;
    tcp::acceptor acceptor_;
    net::steady_timer sweeperTimer_;

    mutable std::mutex workerMutex_;
    std::vector<std::thread> workers_;

    std::array<UserShard, kShardCount> userShards_{};
    std::array<InviteShard, kShardCount> inviteShards_{};

    std::atomic_bool stopping_{true};
    std::atomic<uint16_t> boundPort_{0};
    std::atomic<uint64_t> nextConnId_{1};
    std::atomic<size_t> activeConnections_{0};
    std::atomic<size_t> registeredUsers_{0};
};

// ============================================================================
// SignalingServer Facade
// ============================================================================

SignalingServer::SignalingServer(SignalingServerOptions options)
    : impl_(std::make_shared<Impl>(std::move(options)))
{
}

SignalingServer::~SignalingServer()
{
    close();
}

bool SignalingServer::listen(const std::string &bindAddress, uint16_t port)
{
    return impl_->listen(bindAddress, port);
}

void SignalingServer::startWorkers(size_t threadCount)
{
    impl_->startWorkers(threadCount);
}

void SignalingServer::pollOnce(int timeoutMs)
{
    impl_->pollOnce(timeoutMs);
}

void SignalingServer::runForever(const std::atomic_bool &stopFlag)
{
    impl_->startWorkers(0);
    while (!stopFlag.load(std::memory_order_relaxed)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    impl_->close();
}

void SignalingServer::close()
{
    if (impl_) {
        impl_->close();
    }
}

uint16_t SignalingServer::boundPort() const noexcept
{
    return impl_ ? impl_->boundPort_.load(std::memory_order_relaxed) : 0;
}

std::string SignalingServer::errorString() const
{
    return impl_ ? impl_->errorString() : std::string{};
}

size_t SignalingServer::connectionCount() const noexcept
{
    return impl_ ? impl_->activeConnections_.load(std::memory_order_relaxed) : 0;
}

size_t SignalingServer::registeredUserCount() const noexcept
{
    return impl_ ? impl_->registeredUsers_.load(std::memory_order_relaxed) : 0;
}

size_t SignalingServer::workerThreadCount() const noexcept
{
    if (!impl_) return 0;
    std::lock_guard lock(impl_->workerMutex_);
    return impl_->workers_.size();
}

const char *SignalingServer::ioBackendName() noexcept
{
#if defined(BOOST_ASIO_HAS_IOCP)
    return "iocp";
#elif defined(BOOST_ASIO_HAS_EPOLL)
    return "epoll";
#elif defined(BOOST_ASIO_HAS_KQUEUE)
    return "kqueue";
#else
    return "reactor";
#endif
}

void SignalingServer::setSecretKey(const std::string &secretKey)
{
    if (impl_) {
        impl_->setSecretKey(secretKey);
    }
}

} // namespace remote::signaling
