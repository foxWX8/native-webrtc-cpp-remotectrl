#pragma once

#include "signaling/PortableCrypto.h"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace remote::signaling {

inline constexpr int kProtocolVersion = 2;
inline constexpr size_t kMaxMessageBytes = 4 * 1024 * 1024;
inline constexpr size_t kMaxUserIdCharacters = 128;
inline constexpr int64_t kHeartbeatIntervalMs = 15'000;
inline constexpr int64_t kHeartbeatTimeoutMs = 45'000;
inline constexpr int64_t kInviteTimeoutMs = 30'000;
inline constexpr int64_t kConnectingTimeoutMs = 30'000;
inline constexpr int64_t kTokenValidityWindowMs = 300'000;

struct SessionPermissions
{
    bool screen = true;
    bool input = true;
    bool clipboard = true;
    bool file = true;

    nlohmann::json toJson() const
    {
        return {
            {"screen", screen},
            {"input", input},
            {"clipboard", clipboard},
            {"file", file}
        };
    }

    static SessionPermissions fromJson(const nlohmann::json &j)
    {
        SessionPermissions p;
        if (j.is_object()) {
            p.screen = j.value("screen", true);
            p.input = j.value("input", true);
            p.clipboard = j.value("clipboard", true);
            p.file = j.value("file", true);
        }
        return p;
    }
};

inline std::string generateToken(
    const std::string &secretKey,
    const std::string &userId,
    int64_t timestamp)
{
    if (secretKey.empty()) {
        return {};
    }
    const std::string payload = userId + ":" + std::to_string(timestamp);
    return portable::hmacSha256Hex(secretKey, payload);
}

namespace msg {

inline nlohmann::json makeRegister(
    const std::string &userId,
    const std::string &secretKey = {},
    const std::vector<std::string> &watchPeers = {},
    const std::string &deviceName = {})
{
    const int64_t ts = portable::nowMs();
    nlohmann::json j = {
        {"v", kProtocolVersion},
        {"type", "register"},
        {"userId", userId},
        {"timestamp", ts},
        {"proto", kProtocolVersion}
    };
    if (!deviceName.empty()) {
        j["deviceName"] = deviceName;
    }
    if (!secretKey.empty()) {
        j["token"] = generateToken(secretKey, userId, ts);
    }
    if (!watchPeers.empty()) {
        j["watchPeers"] = watchPeers;
    }
    return j;
}

inline nlohmann::json makeSubscribePresence(const std::vector<std::string> &peerIds)
{
    return {
        {"v", kProtocolVersion},
        {"type", "presence.subscribe"},
        {"peerIds", peerIds}
    };
}

inline nlohmann::json makeInvite(
    const std::string &toUserId,
    const std::string &inviteId,
    const std::string &controllerName,
    const SessionPermissions &permissions = {})
{
    return {
        {"v", kProtocolVersion},
        {"type", "session.invite"},
        {"toUserId", toUserId},
        {"inviteId", inviteId},
        {"controllerName", controllerName},
        {"permissions", permissions.toJson()}
    };
}

inline nlohmann::json makeAccept(
    const std::string &toUserId,
    const std::string &inviteId,
    const SessionPermissions &permissions)
{
    return {
        {"v", kProtocolVersion},
        {"type", "session.accept"},
        {"toUserId", toUserId},
        {"inviteId", inviteId},
        {"permissions", permissions.toJson()}
    };
}

inline nlohmann::json makeReject(
    const std::string &toUserId,
    const std::string &inviteId,
    const std::string &reason)
{
    return {
        {"v", kProtocolVersion},
        {"type", "session.reject"},
        {"toUserId", toUserId},
        {"inviteId", inviteId},
        {"reason", reason}
    };
}

inline nlohmann::json makeSessionEnd(
    const std::string &toUserId,
    const std::string &sessionId,
    const std::string &reason = "normal")
{
    return {
        {"v", kProtocolVersion},
        {"type", "session.end"},
        {"toUserId", toUserId},
        {"sessionId", sessionId},
        {"reason", reason}
    };
}

inline nlohmann::json makeSdp(
    const std::string &type, // "webrtc.offer" or "webrtc.answer"
    const std::string &toUserId,
    const std::string &sessionId,
    const std::string &sdp)
{
    return {
        {"v", kProtocolVersion},
        {"type", type},
        {"toUserId", toUserId},
        {"sessionId", sessionId},
        {"sdp", sdp}
    };
}

inline nlohmann::json makeIce(
    const std::string &toUserId,
    const std::string &sessionId,
    const std::string &mid,
    int mlineIndex,
    const std::string &candidate)
{
    return {
        {"v", kProtocolVersion},
        {"type", "webrtc.ice"},
        {"toUserId", toUserId},
        {"sessionId", sessionId},
        {"mid", mid},
        {"mlineIndex", mlineIndex},
        {"candidate", candidate}
    };
}

} // namespace msg
} // namespace remote::signaling
