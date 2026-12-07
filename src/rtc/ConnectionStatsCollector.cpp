#include "ConnectionStatsCollector.h"

#include "core/Types.h"

#include <nlohmann/json.hpp>

#include <unordered_map>

namespace remote::rtc {
namespace {

uint64_t readU64(const nlohmann::json &obj, const char *key)
{
    if (!obj.contains(key)) {
        return 0;
    }
    const auto &v = obj[key];
    if (v.is_number_unsigned()) return v.get<uint64_t>();
    if (v.is_number_integer()) return v.get<int64_t>() > 0 ? static_cast<uint64_t>(v.get<int64_t>()) : 0;
    if (v.is_number_float()) return v.get<double>() > 0.0 ? static_cast<uint64_t>(v.get<double>()) : 0;
    return 0;
}

int64_t readI64(const nlohmann::json &obj, const char *key, int64_t fallback = -1)
{
    if (!obj.contains(key) || !obj[key].is_number()) {
        return fallback;
    }
    return static_cast<int64_t>(obj[key].get<double>());
}

double readDouble(const nlohmann::json &obj, const char *key, double fallback = -1.0)
{
    if (!obj.contains(key) || !obj[key].is_number()) {
        return fallback;
    }
    return obj[key].get<double>();
}

bool readBool(const nlohmann::json &obj, const char *key, bool fallback = false)
{
    if (!obj.contains(key)) return fallback;
    const auto &v = obj[key];
    if (v.is_boolean()) return v.get<bool>();
    if (v.is_number_integer()) return v.get<int64_t>() != 0;
    if (v.is_string()) {
        const auto s = remote::core::toLowerAscii(v.get<std::string>());
        return s == "true" || s == "1";
    }
    return fallback;
}

std::string readString(const nlohmann::json &obj, const char *key, const std::string &fallback = {})
{
    if (!obj.contains(key) || !obj[key].is_string()) {
        return fallback;
    }
    return obj[key].get<std::string>();
}

bool isPrivateOrLocalAddress(const std::string &rawAddr)
{
    if (rawAddr.empty()) return false;
    const std::string a = remote::core::toLowerAscii(remote::core::trim(rawAddr));
    if (a.size() >= 6 && a.rfind(".local") == a.size() - 6) return true;
    if (a.rfind("10.", 0) == 0 || a.rfind("192.168.", 0) == 0
        || a.rfind("127.", 0) == 0 || a.rfind("169.254.", 0) == 0
        || a.rfind("198.18.", 0) == 0 || a.rfind("198.19.", 0) == 0) {
        return true;
    }
    if (a.rfind("100.", 0) == 0) {
        const size_t dot = a.find('.', 4);
        if (dot != std::string::npos) {
            try {
                const int second = std::stoi(a.substr(4, dot - 4));
                if (second >= 64 && second <= 127) return true;
            } catch (...) {
            }
        }
    }
    if (a.rfind("172.", 0) == 0) {
        const size_t dot = a.find('.', 4);
        if (dot != std::string::npos) {
            try {
                const int second = std::stoi(a.substr(4, dot - 4));
                if (second >= 16 && second <= 31) return true;
            } catch (...) {
            }
        }
    }
    // IPv6 link-local (fe80::), ULA (fc00::/7), loopback (::1)
    if (a == "::1" || a.rfind("fe80:", 0) == 0
        || a.rfind("fc", 0) == 0 || a.rfind("fd", 0) == 0) {
        return true;
    }
    return false;
}

} // namespace

StatsSample ConnectionStatsCollector::parseReports(
    const libwebrtc::vector<
        libwebrtc::scoped_refptr<libwebrtc::MediaRTCStats>> &reports)
{
    StatsSample sample;
    double inboundFps = -1.0;
    double outboundFps = -1.0;
    uint64_t inboundBytes = 0;
    uint64_t outboundBytes = 0;
    uint64_t inboundFrames = 0;
    uint64_t outboundFrames = 0;
    uint64_t bestInboundScore = 0;
    uint64_t bestOutboundScore = 0;
    bool bestInboundHasLiveFps = false;
    bool bestOutboundHasLiveFps = false;
    bool hasInboundVideoStats = false;
    bool hasOutboundVideoStats = false;
    std::unordered_map<std::string, nlohmann::json> candidatesById;
    std::unordered_map<std::string, nlohmann::json> pairsById;
    std::string transportSelectedPairId;
    nlohmann::json selectedPair;
    int selectedPairScore = -1;
    uint64_t selectedPairTraffic = 0;

    for (size_t i = 0; i < reports.size(); ++i) {
        const auto &report = reports[i];
        if (!report) {
            continue;
        }
        nlohmann::json obj;
        try {
            obj = nlohmann::json::parse(report->ToJson().std_string());
            if (!obj.is_object()) {
                continue;
            }

            const std::string type =
                readString(obj, "type", report->type().std_string());
            const std::string kind =
                readString(obj, "kind", readString(obj, "mediaType"));
            const bool video =
                kind == "video"
                || (obj.contains("framesDecoded") && obj["framesDecoded"].is_number())
                || (obj.contains("framesEncoded") && obj["framesEncoded"].is_number());

            if (type == "transport") {
                const std::string spId = readString(obj, "selectedCandidatePairId");
                if (!spId.empty()) {
                    transportSelectedPairId = spId;
                }
                continue;
            }

            if (type == "local-candidate" || type == "remote-candidate") {
                const std::string id = readString(obj, "id", report->id().std_string());
                if (!id.empty()) {
                    candidatesById[id] = std::move(obj);
                }
                continue;
            }

            if (type == "inbound-rtp" && video) {
                const uint64_t candidateBytes = readU64(obj, "bytesReceived");
                uint64_t candidateFrames = readU64(obj, "framesDecoded");
                if (candidateFrames == 0) {
                    candidateFrames = readU64(obj, "framesReceived");
                }
                const double candidateFps = readDouble(obj, "framesPerSecond", -1.0);
                const bool candidateHasLiveFps = candidateFps > 0.0;
                const uint64_t candidateScore =
                    candidateBytes + candidateFrames * 4096;
                if (!hasInboundVideoStats
                    || (candidateHasLiveFps && !bestInboundHasLiveFps)
                    || (candidateHasLiveFps == bestInboundHasLiveFps
                        && candidateScore >= bestInboundScore)) {
                    hasInboundVideoStats = true;
                    bestInboundHasLiveFps = candidateHasLiveFps;
                    bestInboundScore = candidateScore;
                    inboundBytes = candidateBytes;
                    inboundFrames = candidateFrames;
                    inboundFps = candidateFps;
                    sample.packetsReceived = readI64(obj, "packetsReceived", -1);
                    sample.packetsLost = readI64(obj, "packetsLost", -1);
                }
            } else if (type == "outbound-rtp" && video) {
                const uint64_t candidateBytes = readU64(obj, "bytesSent");
                const uint64_t candidateFrames = readU64(obj, "framesEncoded");
                const double candidateFps = readDouble(
                    obj, "framesPerSecond",
                    readDouble(obj, "framesEncodedPerSecond", -1.0));
                const bool candidateHasLiveFps = candidateFps > 0.0;
                const std::string impl = readString(obj, "encoderImplementation");
                const uint64_t candidateScore =
                    candidateBytes + candidateFrames * 4096;
                if (!hasOutboundVideoStats
                    || (candidateHasLiveFps && !bestOutboundHasLiveFps)
                    || (candidateHasLiveFps == bestOutboundHasLiveFps
                        && candidateScore >= bestOutboundScore)) {
                    hasOutboundVideoStats = true;
                    bestOutboundHasLiveFps = candidateHasLiveFps;
                    bestOutboundScore = candidateScore;
                    outboundBytes = candidateBytes;
                    outboundFrames = candidateFrames;
                    outboundFps = candidateFps;
                    if (!impl.empty()) {
                        sample.encoderImplementation = impl;
                    }
                }
            } else if (type == "candidate-pair") {
                const std::string pairId = readString(obj, "id", report->id().std_string());
                const std::string state = readString(obj, "state");
                const int score =
                    readBool(obj, "selected", false)
                        ? 3
                        : (readBool(obj, "nominated", false) && state == "succeeded")
                          ? 2
                          : state == "succeeded"
                            ? 1
                            : -1;
                const uint64_t traffic = readU64(obj, "bytesSent") + readU64(obj, "bytesReceived");
                if (!pairId.empty()) {
                    pairsById[pairId] = obj;
                }
                if (score > selectedPairScore
                    || (score == selectedPairScore && score >= 0 && traffic > selectedPairTraffic)) {
                    selectedPairScore = score;
                    selectedPairTraffic = traffic;
                    selectedPair = std::move(obj);
                }
            } else if (type == "remote-inbound-rtp" && sample.rttMs < 0.0) {
                const double seconds = readDouble(obj, "roundTripTime", -1.0);
                if (seconds >= 0.0) {
                    sample.rttMs = seconds * 1000.0;
                }
            }
        } catch (...) {
            continue;
        }
    }

    if (!transportSelectedPairId.empty() && pairsById.count(transportSelectedPairId)) {
        selectedPair = pairsById[transportSelectedPairId];
    }

    if (selectedPair.is_object() && !selectedPair.empty()) {
        const double pairRttSec = readDouble(selectedPair, "currentRoundTripTime", -1.0);
        if (pairRttSec >= 0.0) {
            sample.rttMs = pairRttSec * 1000.0;
        }
        const std::string localId = readString(selectedPair, "localCandidateId");
        const std::string remoteId = readString(selectedPair, "remoteCandidateId");
        const nlohmann::json localCand =
            candidatesById.count(localId) ? candidatesById[localId] : nlohmann::json::object();
        const nlohmann::json remoteCand =
            candidatesById.count(remoteId) ? candidatesById[remoteId] : nlohmann::json::object();
        const std::string localType =
            remote::core::toLowerAscii(readString(localCand, "candidateType"));
        const std::string remoteType =
            remote::core::toLowerAscii(readString(remoteCand, "candidateType"));
        const std::string localAddr =
            readString(localCand, "address", readString(localCand, "ip"));
        const std::string remoteAddr =
            readString(remoteCand, "address", readString(remoteCand, "ip"));
        std::string protocol = readString(localCand, "protocol");
        if (protocol.empty()) {
            protocol = readString(remoteCand, "protocol");
        }
        protocol = remote::core::toUpperAscii(protocol);
        if (protocol.empty()) {
            protocol = "ICE";
        }
        sample.relayed = (localType == "relay" || remoteType == "relay");
        const bool hasBothAddrs = !localAddr.empty() && !remoteAddr.empty();
        const bool isLanDirect = !sample.relayed
            && ((localType == "host" && remoteType == "host")
                || (hasBothAddrs
                    && isPrivateOrLocalAddress(localAddr)
                    && isPrivateOrLocalAddress(remoteAddr)));
        sample.route = sample.relayed
            ? (protocol + " · TURN 中继")
            : isLanDirect
              ? (protocol + " · 局域网直连")
              : (protocol + " · STUN 公网直连");
    }

    sample.mediaBytes = hasInboundVideoStats ? inboundBytes : outboundBytes;
    sample.mediaFrames = hasInboundVideoStats ? inboundFrames : outboundFrames;
    sample.fps = inboundFps >= 0.0 ? inboundFps : outboundFps;
    sample.hasVideoStats = hasInboundVideoStats || hasOutboundVideoStats;
    return sample;
}

bool ConnectionStatsCollector::beginRequest(uint64_t &generationOut)
{
    if (requestPending_) {
        return false;
    }
    requestPending_ = true;
    generationOut = generation_;
    return true;
}

void ConnectionStatsCollector::completeFailedRequest(uint64_t generation)
{
    if (generation_ == generation) {
        requestPending_ = false;
    }
}

bool ConnectionStatsCollector::applySample(
    uint64_t generation, const StatsSample &sample,
    int64_t nowMs, StatsUpdateOutcome &outcomeOut)
{
    if (generation_ != generation) {
        return false;
    }
    requestPending_ = false;
    outcomeOut = {};

    if (sample.hasVideoStats) {
        double bitrateMbps = videoBitrateMbps_;
        double computedFps = videoFrameRate_;
        const bool hasActiveBytes = sample.mediaBytes > 0;
        const bool hasActiveFrames = sample.mediaFrames > 0;
        const bool hasDirectFps = sample.fps > 0.0;

        if (hasActiveBytes) {
            if (sample.mediaBytes >= lastBytes_
                && lastBytes_ > 0
                && nowMs > lastTimestampMs_) {
                bitrateMbps =
                    static_cast<double>(sample.mediaBytes - lastBytes_) * 8.0
                    / static_cast<double>(nowMs - lastTimestampMs_)
                    / 1000.0;
            }
        }
        if (hasDirectFps) {
            computedFps = sample.fps;
        } else if (hasActiveFrames) {
            if (sample.mediaFrames >= lastFrames_
                && lastFrames_ > 0
                && nowMs > lastTimestampMs_) {
                computedFps =
                    static_cast<double>(sample.mediaFrames - lastFrames_)
                    * 1000.0
                    / static_cast<double>(nowMs - lastTimestampMs_);
            }
        }
        if (hasActiveBytes || hasActiveFrames) {
            lastBytes_ = sample.mediaBytes;
            lastFrames_ = sample.mediaFrames;
            lastTimestampMs_ = nowMs;
        }
        if (computedFps >= 0.0) {
            videoFrameRate_ = computedFps;
        }
        if (bitrateMbps >= 0.0) {
            videoBitrateMbps_ = bitrateMbps;
        }
    }

    roundTripTimeMs_ = sample.rttMs;
    if (sample.packetsReceived >= 0 && sample.packetsLost >= 0
        && sample.packetsReceived + sample.packetsLost > 0) {
        packetLossPercent_ =
            static_cast<double>(sample.packetsLost) * 100.0
            / static_cast<double>(sample.packetsReceived + sample.packetsLost);
    } else {
        packetLossPercent_ = -1.0;
    }

    videoEncoderImplementation_ = sample.encoderImplementation;
    const std::string lowerEnc =
        remote::core::toLowerAscii(sample.encoderImplementation);
    hardwareVideoEncodingActive_ =
        lowerEnc.find("mediafoundation") != std::string::npos
        || lowerEnc.find("d3d11") != std::string::npos
        || lowerEnc.find("hardware") != std::string::npos;

    if (!sample.route.empty() && sample.route != connectionRoute_) {
        connectionRoute_ = sample.route;
        relayedConnection_ = sample.relayed;
        outcomeOut.routeChanged = true;
        outcomeOut.route = sample.route;
        outcomeOut.relayed = sample.relayed;
    }
    return true;
}

void ConnectionStatsCollector::resetBaselines()
{
    ++generation_;
    requestPending_ = false;
    lastBytes_ = 0;
    lastFrames_ = 0;
    lastTimestampMs_ = 0;
}

bool ConnectionStatsCollector::resetAll()
{
    resetBaselines();
    const bool hadValues =
        roundTripTimeMs_ >= 0.0
        || videoFrameRate_ >= 0.0
        || videoBitrateMbps_ >= 0.0
        || packetLossPercent_ >= 0.0
        || !connectionRoute_.empty()
        || !videoEncoderImplementation_.empty()
        || hardwareVideoEncodingActive_;
    roundTripTimeMs_ = -1.0;
    videoFrameRate_ = -1.0;
    videoBitrateMbps_ = -1.0;
    packetLossPercent_ = -1.0;
    connectionRoute_.clear();
    relayedConnection_ = false;
    videoEncoderImplementation_.clear();
    hardwareVideoEncodingActive_ = false;
    return hadValues;
}

std::string ConnectionStatsCollector::connectionRoute() const
{
    return connectionRoute_.empty() ? std::string("等待连接") : connectionRoute_;
}

} // namespace remote::rtc
