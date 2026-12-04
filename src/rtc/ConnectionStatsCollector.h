#pragma once

#include "rtc_peerconnection.h"

#include <cstdint>
#include <string>

namespace remote::rtc {

struct StatsSample
{
    double rttMs = -1.0;
    double fps = -1.0;
    uint64_t mediaBytes = 0;
    uint64_t mediaFrames = 0;
    bool hasVideoStats = false;
    int64_t packetsReceived = -1;
    int64_t packetsLost = -1;
    std::string encoderImplementation;
    std::string route;
    bool relayed = false;
};

struct StatsUpdateOutcome
{
    bool routeChanged = false;
    std::string route;
    bool relayed = false;
};

class ConnectionStatsCollector final
{
public:
    static StatsSample parseReports(
        const libwebrtc::vector<
            libwebrtc::scoped_refptr<libwebrtc::MediaRTCStats>> &reports);

    bool beginRequest(uint64_t &generationOut);
    void completeFailedRequest(uint64_t generation);
    bool applySample(
        uint64_t generation, const StatsSample &sample,
        int64_t nowMs, StatsUpdateOutcome &outcomeOut);
    void resetBaselines();
    bool resetAll();

    double roundTripTimeMs() const noexcept { return roundTripTimeMs_; }
    double videoFrameRate() const noexcept { return videoFrameRate_; }
    double videoBitrateMbps() const noexcept { return videoBitrateMbps_; }
    double packetLossPercent() const noexcept { return packetLossPercent_; }
    std::string connectionRoute() const;
    bool relayedConnection() const noexcept { return relayedConnection_; }
    bool hardwareVideoEncodingActive() const noexcept
    {
        return hardwareVideoEncodingActive_;
    }
    std::string videoEncoderImplementation() const
    {
        return videoEncoderImplementation_;
    }

private:
    double roundTripTimeMs_ = -1.0;
    double videoFrameRate_ = -1.0;
    double videoBitrateMbps_ = -1.0;
    double packetLossPercent_ = -1.0;
    std::string connectionRoute_;
    bool relayedConnection_ = false;
    bool hardwareVideoEncodingActive_ = false;
    std::string videoEncoderImplementation_;

    uint64_t lastBytes_ = 0;
    uint64_t lastFrames_ = 0;
    int64_t lastTimestampMs_ = 0;
    bool requestPending_ = false;
    uint64_t generation_ = 0;
};

} // namespace remote::rtc
