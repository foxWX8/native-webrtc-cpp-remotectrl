#include "SignalingClient.h"

#include <boost/asio/connect.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/write.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/beast/websocket.hpp>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <unordered_map>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace remote::signaling {
namespace {

namespace net = boost::asio;
namespace beast = boost::beast;
namespace http = beast::http;
namespace websocket = beast::websocket;
using tcp = net::ip::tcp;

// Ensures arbitrary OS/ANSI/GBK strings (such as FormatMessageA on Chinese Windows)
// are converted into valid UTF-8 so nlohmann::json::dump() NEVER throws type_error.316!
std::string sanitizeToUtf8(std::string_view raw)
{
    if (raw.empty()) return {};
#ifdef _WIN32
    const int utf8Check = MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS,
        raw.data(), static_cast<int>(raw.size()), nullptr, 0);
    if (utf8Check > 0) {
        return std::string(raw);
    }
    const int wideLen = MultiByteToWideChar(
        CP_ACP, 0, raw.data(), static_cast<int>(raw.size()), nullptr, 0);
    if (wideLen > 0) {
        std::wstring wide(static_cast<size_t>(wideLen), L'\0');
        MultiByteToWideChar(
            CP_ACP, 0, raw.data(), static_cast<int>(raw.size()), wide.data(), wideLen);
        const int u8Len = WideCharToMultiByte(
            CP_UTF8, 0, wide.data(), wideLen, nullptr, 0, nullptr, nullptr);
        if (u8Len > 0) {
            std::string out(static_cast<size_t>(u8Len), '\0');
            WideCharToMultiByte(
                CP_UTF8, 0, wide.data(), wideLen, out.data(), u8Len, nullptr, nullptr);
            while (!out.empty() && (out.back() == '\r' || out.back() == '\n' || out.back() == ' ')) {
                out.pop_back();
            }
            return out;
        }
    }
#endif
    std::string asciiSafe;
    asciiSafe.reserve(raw.size());
    for (unsigned char c : raw) {
        if (c >= 0x20 && c < 0x7F) {
            asciiSafe.push_back(static_cast<char>(c));
        }
    }
    return asciiSafe;
}

std::string describeErrorCodeUtf8(const beast::error_code &ec)
{
    if (!ec) return {};
    if (ec == net::error::connection_refused) {
        return "目标服务器拒绝连接 (连接未启动或端口未监听)";
    }
    if (ec == net::error::timed_out || ec == beast::error::timeout) {
        return "连接服务器超时，请检查网络或防火墙";
    }
    if (ec == net::error::host_not_found || ec == net::error::host_not_found_try_again) {
        return "无法解析服务器地址";
    }
    if (ec == net::error::network_unreachable || ec == net::error::host_unreachable) {
        return "目标网络不可达";
    }
    if (ec == net::error::connection_reset || ec == net::error::eof) {
        return "对端已重置或关闭连接";
    }
    const std::string detail = sanitizeToUtf8(ec.message());
    if (!detail.empty()) {
        return detail + " (code " + std::to_string(ec.value()) + ")";
    }
    return "网络错误 (code " + std::to_string(ec.value()) + ")";
}

} // namespace

class SignalingClient::Impl final : public std::enable_shared_from_this<Impl>
{
public:
    ~Impl()
    {
        disconnect();
    }

    void setCallbacks(
        StateCallback onState,
        PeersCallback onPeers,
        MessageCallback onMsg)
    {
        std::lock_guard lock(cbMutex_);
        onState_ = std::move(onState);
        onPeers_ = std::move(onPeers);
        onMsg_ = std::move(onMsg);
    }

    bool setWatchPeers(std::vector<std::string> peers, PeersCallback onSnapshot = {})
    {
        {
            std::lock_guard lock(stateMutex_);
            watchPeers_ = peers;
        }
        if (!connected()) return false;
        auto request = msg::makeSubscribePresence(peers);
        if (onSnapshot) request["discover"] = true;
        return sendMessage(request, std::move(onSnapshot));
    }

    void connect(
        std::string host,
        uint16_t port,
        std::string userId,
        std::string secret,
        bool autoReconnect,
        std::string deviceName)
    {
        disconnect();

        stopRequested_.store(false);
        const uint64_t gen = ++generation_;

        {
            std::lock_guard lock(stateMutex_);
            onlinePeerIds_.clear();
            peerStates_.clear();
            peerNames_.clear();
            localDeviceName_ = std::move(deviceName);
            transportMode_ = "websocket";
        }
        notifyPeers();

        auto self = shared_from_this();
        worker_ = std::thread([self, host = std::move(host), port,
                               userId = std::move(userId), secret = std::move(secret),
                               autoReconnect, gen]() {
            self->workerLoop(host, port, userId, secret, autoReconnect, gen);
        });
    }

    void disconnect()
    {
        stopRequested_.store(true);
        ++generation_;
        {
            std::lock_guard lock(ioMutex_);
            if (activeIo_) {
                activeIo_->stop();
            }
        }
        if (worker_.joinable()) {
            if (worker_.get_id() == std::this_thread::get_id()) {
                worker_.detach();
            } else {
                worker_.join();
            }
        }
        {
            std::lock_guard lock(stateMutex_);
            connected_ = false;
            state_ = "disconnected";
            detail_ = "信令未连接";
            transportMode_ = "none";
            onlinePeerIds_.clear();
            peerStates_.clear();
        }
    }

    bool sendMessage(const nlohmann::json &message, PeersCallback onSnapshot = {})
    {
        std::string payload;
        try {
            payload = message.dump(
                -1, ' ', false, nlohmann::json::error_handler_t::replace);
        } catch (...) {
            return false;
        }
        std::shared_ptr<net::io_context> io;
        {
            std::lock_guard lock(ioMutex_);
            io = activeIo_;
            if (!io) return false;
            // v2 replies to each of these messages with one ordered, untagged snapshot.
            const auto type = message.find("type");
            if (type != message.end() && (*type == "register" || *type == "presence.subscribe"
                                          || *type == "presence.query")) {
                snapshotCallbacks_.push_back(std::move(onSnapshot));
            }
            outgoingQueue_.push_back(std::move(payload));
        }
        auto self = shared_from_this();
        net::post(*io, [self]() { self->pumpWriteOnIoThread(); });
        return true;
    }

    bool connected() const
    {
        std::lock_guard lock(stateMutex_);
        return connected_;
    }

    int negotiatedProto() const noexcept
    {
        return serverProto_.load(std::memory_order_relaxed);
    }

    std::string transportMode() const
    {
        std::lock_guard lock(stateMutex_);
        return transportMode_;
    }

    std::string state() const
    {
        std::lock_guard lock(stateMutex_);
        return state_;
    }

    std::string detail() const
    {
        std::lock_guard lock(stateMutex_);
        return detail_;
    }

    std::vector<PeerPresence> onlinePeers() const
    {
        std::lock_guard lock(stateMutex_);
        std::vector<PeerPresence> out;
        out.reserve(onlinePeerIds_.size());
        for (const auto &id : onlinePeerIds_) {
            auto stIt = peerStates_.find(id);
            auto nmIt = peerNames_.find(id);
            out.push_back({
                id,
                stIt != peerStates_.end() ? stIt->second : "idle",
                nmIt != peerNames_.end() ? nmIt->second : std::string{}
            });
        }
        return out;
    }

private:
    void workerLoop(
        const std::string &host,
        uint16_t port,
        const std::string &userId,
        const std::string &secret,
        bool autoReconnect,
        uint64_t gen)
    {
        if (host.empty() || port == 0 || userId.empty()) {
            updateState(false, "disconnected", "信令配置不完整，请在设置中检查服务器地址与端口");
            return;
        }

        int backoffMs = 1000;
        bool preferWebSocket = true;

        while (!stopRequested_.load() && gen == generation_.load()) {
            bool fatalAuth = false;
            bool wsHandshakeRejected = false;

            try {
                updateState(
                    false,
                    "connecting",
                    (preferWebSocket ? "正在连接 ws://" : "正在连接 tcp://")
                        + host + ":" + std::to_string(port));

                runSingleAttempt(
                    host, port, userId, secret, preferWebSocket, gen,
                    fatalAuth, wsHandshakeRejected);
            } catch (const std::exception &ex) {
                clearIoHandles();
                updateState(
                    false,
                    "disconnected",
                    "信令连接异常: " + sanitizeToUtf8(ex.what()));
            } catch (...) {
                clearIoHandles();
                updateState(false, "disconnected", "信令连接发生未知异常");
            }

            if (stopRequested_.load() || gen != generation_.load()) {
                break;
            }
            if (fatalAuth) {
                break;
            }

            // Automatic fallback to raw TCP if remote node is an un-upgraded legacy TCP server
            if (preferWebSocket && wsHandshakeRejected) {
                preferWebSocket = false;
                continue;
            }

            if (!autoReconnect) {
                break;
            }

            const std::string prevDetail = detail();
            updateState(
                false,
                "reconnecting",
                prevDetail + " · " + std::to_string(backoffMs / 1000) + " 秒后自动重试");

            const int steps = backoffMs / 50;
            for (int i = 0; i < steps && !stopRequested_.load() && gen == generation_.load(); ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
            backoffMs = (std::min)(backoffMs * 2, 30'000);
        }
    }

    void runSingleAttempt(
        const std::string &host,
        uint16_t port,
        const std::string &userId,
        const std::string &secret,
        bool useWebSocket,
        uint64_t gen,
        bool &fatalAuthError,
        bool &wsHandshakeRejected)
    {
        auto io = std::make_shared<net::io_context>(1);
        {
            std::lock_guard lock(ioMutex_);
            activeIo_ = io;
            outgoingQueue_.clear();
            writing_ = false;
            activeWs_.reset();
            activeRawSock_.reset();
        }

        tcp::resolver resolver(*io);
        beast::error_code ec;
        const auto endpoints = resolver.resolve(host, std::to_string(port), ec);
        if (ec) {
            updateState(
                false,
                "disconnected",
                "无法解析 " + host + ": " + describeErrorCodeUtf8(ec));
            clearIoHandles();
            return;
        }

        if (useWebSocket) {
            auto ws = std::make_shared<websocket::stream<beast::tcp_stream>>(*io);
            beast::get_lowest_layer(*ws).expires_after(std::chrono::seconds(5));
            beast::get_lowest_layer(*ws).connect(endpoints, ec);
            if (ec) {
                updateState(
                    false,
                    "disconnected",
                    "连接 " + host + ":" + std::to_string(port) + " 失败: "
                        + describeErrorCodeUtf8(ec));
                clearIoHandles();
                return;
            }
            beast::get_lowest_layer(*ws).socket().set_option(tcp::no_delay(true), ec);

            beast::get_lowest_layer(*ws).expires_after(std::chrono::seconds(5));
            ws->set_option(websocket::stream_base::decorator(
                [](websocket::request_type &req) {
                    req.set(http::field::user_agent, "RemoteCtrl-Client/2.0");
                }));

            const std::string hostHeader = host + ":" + std::to_string(port);
            ws->handshake(hostHeader, "/ws", ec);
            if (ec) {
                // TCP connected, but HTTP 101 Upgrade failed -> likely legacy raw TCP server!
                wsHandshakeRejected = true;
                beast::error_code closeEc;
                beast::get_lowest_layer(*ws).socket().close(closeEc);
                clearIoHandles();
                return;
            }

            beast::get_lowest_layer(*ws).expires_never();
            ws->text(true);
            ws->read_message_max(kMaxMessageBytes);

            {
                std::lock_guard lock(stateMutex_);
                transportMode_ = "websocket";
            }
            {
                std::lock_guard lock(ioMutex_);
                activeWs_ = ws;
            }

            sendInitialRegister(userId, secret);
            startHeartbeat(*io);
            startWsReadLoop(*io, ws, userId, fatalAuthError);
            io->run();
        } else {
            beast::tcp_stream tempStream(*io);
            tempStream.expires_after(std::chrono::seconds(5));
            tempStream.connect(endpoints, ec);
            if (ec) {
                updateState(
                    false,
                    "disconnected",
                    "连接 " + host + ":" + std::to_string(port) + " 失败: "
                        + describeErrorCodeUtf8(ec));
                clearIoHandles();
                return;
            }
            tempStream.expires_never();
            auto sock = std::make_shared<tcp::socket>(tempStream.release_socket());
            sock->set_option(tcp::no_delay(true), ec);

            {
                std::lock_guard lock(stateMutex_);
                transportMode_ = "tcp-fallback";
            }
            {
                std::lock_guard lock(ioMutex_);
                activeRawSock_ = sock;
            }

            sendInitialRegister(userId, secret);
            startHeartbeat(*io);
            startRawTcpReadLoop(*io, sock, userId, fatalAuthError);
            io->run();
        }

        clearIoHandles();
        updateState(false, "disconnected", "与信令服务器 " + host + ":" + std::to_string(port) + " 连接已断开");
        (void)gen;
    }

    void clearIoHandles()
    {
        std::lock_guard lock(ioMutex_);
        if (heartbeatTimer_) {
            heartbeatTimer_->cancel();
            heartbeatTimer_.reset();
        }
        if (activeWs_) {
            beast::error_code ec;
            beast::get_lowest_layer(*activeWs_).socket().close(ec);
            activeWs_.reset();
        }
        if (activeRawSock_) {
            beast::error_code ec;
            activeRawSock_->close(ec);
            activeRawSock_.reset();
        }
        outgoingQueue_.clear();
        snapshotCallbacks_.clear();
        writing_ = false;
        activeIo_.reset();
    }

    void sendInitialRegister(const std::string &userId, const std::string &secret)
    {
        std::vector<std::string> watched;
        std::string devName;
        {
            std::lock_guard lock(stateMutex_);
            watched = watchPeers_;
            devName = localDeviceName_;
        }
        sendMessage(msg::makeRegister(userId, secret, watched, devName));
    }

    void startHeartbeat(net::io_context &io)
    {
        auto timer = std::make_shared<net::steady_timer>(io);
        {
            std::lock_guard lock(ioMutex_);
            heartbeatTimer_ = timer;
        }
        auto arm = std::make_shared<std::function<void()>>();
        auto self = shared_from_this();
        *arm = [self, timer, arm]() {
            timer->expires_after(std::chrono::milliseconds(kHeartbeatIntervalMs));
            timer->async_wait([self, arm](beast::error_code ec) {
                if (ec || self->stopRequested_.load()) return;
                self->sendMessage({
                    {"v", kProtocolVersion},
                    {"type", "ping"},
                    {"timestamp", portable::nowMs()}
                });
                (*arm)();
            });
        };
        (*arm)();
    }

    void startWsReadLoop(
        net::io_context &io,
        std::shared_ptr<websocket::stream<beast::tcp_stream>> ws,
        const std::string &localUserId,
        bool &fatalAuthError)
    {
        auto readBuf = std::make_shared<beast::flat_buffer>();
        auto step = std::make_shared<std::function<void()>>();
        auto self = shared_from_this();

        *step = [self, &io, ws, readBuf, &localUserId, &fatalAuthError, step]() {
            ws->async_read(
                *readBuf,
                [self, &io, readBuf, &localUserId, &fatalAuthError, step](
                    beast::error_code ec, std::size_t) {
                    if (ec) {
                        io.stop();
                        return;
                    }
                    const std::string text = beast::buffers_to_string(readBuf->data());
                    readBuf->consume(readBuf->size());
                    self->processIncomingJson(text, localUserId, fatalAuthError);
                    if (fatalAuthError || self->stopRequested_.load()) {
                        io.stop();
                        return;
                    }
                    (*step)();
                });
        };
        (*step)();
    }

    void startRawTcpReadLoop(
        net::io_context &io,
        std::shared_ptr<tcp::socket> sock,
        const std::string &localUserId,
        bool &fatalAuthError)
    {
        auto readBuf = std::make_shared<beast::flat_buffer>();
        auto step = std::make_shared<std::function<void()>>();
        auto self = shared_from_this();

        *step = [self, &io, sock, readBuf, &localUserId, &fatalAuthError, step]() {
            sock->async_read_some(
                readBuf->prepare(16 * 1024),
                [self, &io, readBuf, &localUserId, &fatalAuthError, step](
                    beast::error_code ec, std::size_t bytes) {
                    if (ec || bytes == 0) {
                        io.stop();
                        return;
                    }
                    readBuf->commit(bytes);
                    while (readBuf->size() > 0) {
                        const auto data = readBuf->data();
                        const char *begin = static_cast<const char *>(data.data());
                        const void *nl = std::memchr(begin, '\n', data.size());
                        if (!nl) break;
                        const size_t len = static_cast<const char *>(nl) - begin;
                        std::string line(begin, len);
                        readBuf->consume(len + 1);
                        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) {
                            line.pop_back();
                        }
                        if (!line.empty()) {
                            self->processIncomingJson(line, localUserId, fatalAuthError);
                            if (fatalAuthError || self->stopRequested_.load()) {
                                io.stop();
                                return;
                            }
                        }
                    }
                    (*step)();
                });
        };
        (*step)();
    }

    void pumpWriteOnIoThread()
    {
        std::shared_ptr<websocket::stream<beast::tcp_stream>> ws;
        std::shared_ptr<tcp::socket> rawSock;
        std::shared_ptr<std::string> payload;

        {
            std::lock_guard lock(ioMutex_);
            if (writing_ || outgoingQueue_.empty()) return;
            ws = activeWs_;
            rawSock = activeRawSock_;
            if (!ws && !rawSock) return;

            writing_ = true;
            if (ws) {
                payload = std::make_shared<std::string>(std::move(outgoingQueue_.front()));
            } else {
                payload = std::make_shared<std::string>(outgoingQueue_.front() + "\n");
            }
            outgoingQueue_.pop_front();
        }

        auto self = shared_from_this();
        if (ws) {
            ws->async_write(
                net::buffer(*payload),
                [self, payload](beast::error_code ec, std::size_t) {
                    {
                        std::lock_guard lock(self->ioMutex_);
                        self->writing_ = false;
                        if (ec && self->activeIo_) {
                            self->activeIo_->stop();
                            return;
                        }
                    }
                    self->pumpWriteOnIoThread();
                });
        } else if (rawSock) {
            net::async_write(
                *rawSock,
                net::buffer(*payload),
                [self, payload](beast::error_code ec, std::size_t) {
                    {
                        std::lock_guard lock(self->ioMutex_);
                        self->writing_ = false;
                        if (ec && self->activeIo_) {
                            self->activeIo_->stop();
                            return;
                        }
                    }
                    self->pumpWriteOnIoThread();
                });
        }
    }

    void processIncomingJson(
        const std::string &rawText,
        const std::string &localUserId,
        bool &fatalAuthError)
    {
        nlohmann::json msg;
        try {
            msg = nlohmann::json::parse(rawText);
            if (!msg.is_object()) return;
        } catch (...) {
            return;
        }

        const std::string type = msg.value("type", std::string{});
        if (type == "pong") {
            return;
        }

        if (type == "registered") {
            const int proto = msg.value("proto", 1);
            serverProto_.store(proto, std::memory_order_relaxed);
            std::string mode;
            {
                std::lock_guard lock(stateMutex_);
                mode = transportMode_;
            }
            updateState(
                true,
                "online",
                "已上线 (" + mode + " · v" + std::to_string(proto) + ")");
            return;
        }

        if (type == "presence_snapshot" || type == "presence" || type == "presence_batch") {
            processPresence(msg, localUserId);
            if (type == "presence_snapshot") {
                PeersCallback callback;
                {
                    std::lock_guard lock(ioMutex_);
                    if (!snapshotCallbacks_.empty()) {
                        callback = std::move(snapshotCallbacks_.front());
                        snapshotCallbacks_.pop_front();
                    }
                }
                if (callback && msg.contains("users") && msg["users"].is_array()) {
                    callback(onlinePeers());
                }
            }
            return;
        }

        if (type == "error") {
            const std::string code = msg.value("code", std::string{});
            const std::string detail = msg.value("detail", code);
            if (code == "auth_failed" || code == "auth_expired"
                || code == "duplicate_login" || code == "invalid_user_id") {
                fatalAuthError = true;
                updateState(false, "failed", "信令鉴权失败: " + detail);
                return;
            }
        }

        MessageCallback cb;
        {
            std::lock_guard lock(cbMutex_);
            cb = onMsg_;
        }
        if (cb) {
            cb(std::move(msg));
        }
    }

    void processPresence(const nlohmann::json &msg, const std::string &localUserId)
    {
        const std::string type = msg.value("type", std::string{});
        {
            std::lock_guard lock(stateMutex_);
            if (type == "presence_snapshot") {
                onlinePeerIds_.clear();
                peerStates_.clear();
                if (msg.contains("users") && msg["users"].is_array()) {
                    for (const auto &u : msg["users"]) {
                        if (!u.is_string()) continue;
                        const std::string id = u.get<std::string>();
                        if (!id.empty() && id != localUserId) {
                            onlinePeerIds_.push_back(id);
                            peerStates_[id] = "idle";
                        }
                    }
                }
                if (msg.contains("states") && msg["states"].is_object()) {
                    for (auto it = msg["states"].begin(); it != msg["states"].end(); ++it) {
                        if (it.value().is_string()) {
                            peerStates_[it.key()] = it.value().get<std::string>();
                        }
                    }
                }
                if (msg.contains("names") && msg["names"].is_object()) {
                    for (auto it = msg["names"].begin(); it != msg["names"].end(); ++it) {
                        if (it.value().is_string()) {
                            peerNames_[it.key()] = it.value().get<std::string>();
                        }
                    }
                }
                std::sort(onlinePeerIds_.begin(), onlinePeerIds_.end());
                onlinePeerIds_.erase(
                    std::unique(onlinePeerIds_.begin(), onlinePeerIds_.end()),
                    onlinePeerIds_.end());
            } else {
                auto applyOne = [&](const nlohmann::json &item) {
                    const std::string uid = item.value("userId", std::string{});
                    if (uid.empty() || uid == localUserId) return;
                    const bool online = item.value("online", false);
                    if (online) {
                        if (std::find(onlinePeerIds_.begin(), onlinePeerIds_.end(), uid)
                            == onlinePeerIds_.end()) {
                            onlinePeerIds_.push_back(uid);
                            std::sort(onlinePeerIds_.begin(), onlinePeerIds_.end());
                        }
                        peerStates_[uid] = item.value("state", std::string("idle"));
                        const std::string nm = item.value("name", std::string{});
                        if (!nm.empty()) {
                            peerNames_[uid] = nm;
                        }
                    } else {
                        onlinePeerIds_.erase(
                            std::remove(onlinePeerIds_.begin(), onlinePeerIds_.end(), uid),
                            onlinePeerIds_.end());
                        peerStates_.erase(uid);
                    }
                };
                if (type == "presence") {
                    applyOne(msg);
                } else if (msg.contains("changes") && msg["changes"].is_array()) {
                    for (const auto &c : msg["changes"]) {
                        if (c.is_object()) applyOne(c);
                    }
                }
            }
        }
        notifyPeers();
    }

    void updateState(bool isConn, std::string nextState, std::string nextDetail)
    {
        {
            std::lock_guard lock(stateMutex_);
            connected_ = isConn;
            if (!isConn) {
                onlinePeerIds_.clear();
                peerStates_.clear();
                peerNames_.clear();
            }
            state_ = nextState;
            detail_ = nextDetail;
        }
        StateCallback cb;
        {
            std::lock_guard lock(cbMutex_);
            cb = onState_;
        }
        if (cb) {
            try {
                cb(isConn, std::move(nextState), std::move(nextDetail));
            } catch (...) {
            }
        }
    }

    void notifyPeers()
    {
        auto peers = onlinePeers();
        PeersCallback cb;
        {
            std::lock_guard lock(cbMutex_);
            cb = onPeers_;
        }
        if (cb) {
            cb(std::move(peers));
        }
    }

    mutable std::mutex stateMutex_;
    bool connected_ = false;
    std::string state_ = "disconnected";
    std::string detail_ = "信令未连接";
    std::string transportMode_ = "none";
    std::string localDeviceName_;
    std::vector<std::string> onlinePeerIds_;
    std::unordered_map<std::string, std::string> peerStates_;
    std::unordered_map<std::string, std::string> peerNames_;
    std::vector<std::string> watchPeers_;

    mutable std::mutex cbMutex_;
    StateCallback onState_;
    PeersCallback onPeers_;
    MessageCallback onMsg_;

    std::mutex ioMutex_;
    std::shared_ptr<net::io_context> activeIo_;
    std::shared_ptr<websocket::stream<beast::tcp_stream>> activeWs_;
    std::shared_ptr<tcp::socket> activeRawSock_;
    std::shared_ptr<net::steady_timer> heartbeatTimer_;
    std::deque<std::string> outgoingQueue_;
    std::deque<PeersCallback> snapshotCallbacks_;
    bool writing_ = false;

    std::atomic_int serverProto_{1};
    std::atomic_bool stopRequested_{false};
    std::atomic<uint64_t> generation_{0};
    std::thread worker_;
};

// ============================================================================
// SignalingClient Facade
// ============================================================================

SignalingClient::SignalingClient()
    : impl_(std::make_shared<Impl>())
{
}

SignalingClient::~SignalingClient()
{
    disconnectFromServer();
}

void SignalingClient::setCallbacks(
    StateCallback onStateChanged,
    PeersCallback onPeersChanged,
    MessageCallback onMessageReceived)
{
    impl_->setCallbacks(
        std::move(onStateChanged),
        std::move(onPeersChanged),
        std::move(onMessageReceived));
}

void SignalingClient::setWatchPeers(std::vector<std::string> peerIds)
{
    impl_->setWatchPeers(std::move(peerIds));
}

void SignalingClient::connectToServer(
    const std::string &host,
    uint16_t port,
    const std::string &localUserId,
    const std::string &secretKey,
    bool autoReconnect,
    const std::string &localDeviceName)
{
    impl_->connect(host, port, localUserId, secretKey, autoReconnect, localDeviceName);
}

void SignalingClient::disconnectFromServer()
{
    if (impl_) {
        impl_->disconnect();
    }
}

bool SignalingClient::sendMessage(const nlohmann::json &message)
{
    return impl_->sendMessage(message);
}

bool SignalingClient::connected() const
{
    return impl_->connected();
}

bool SignalingClient::refreshPresence(const std::vector<std::string> &peerIds, PeersCallback onSnapshot)
{
    if (!connected() || negotiatedProtocolVersion() < 2) return false;
    return impl_->setWatchPeers(peerIds, std::move(onSnapshot));
}

int SignalingClient::negotiatedProtocolVersion() const noexcept
{
    return impl_->negotiatedProto();
}

std::string SignalingClient::transportMode() const
{
    return impl_->transportMode();
}

std::string SignalingClient::state() const
{
    return impl_->state();
}

std::string SignalingClient::detail() const
{
    return impl_->detail();
}

std::vector<PeerPresence> SignalingClient::onlinePeers() const
{
    return impl_->onlinePeers();
}

} // namespace remote::signaling
