#pragma once

#include "core/EventLoop.h"
#include "rtc_data_channel.h"
#include "rtc_peerconnection.h"

#include <nlohmann/json.hpp>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace remote::rtc {

// Manages the 3 separated DataChannels:
//  - "ctl"  (reliable, ordered, JSON envelope)
//  - "rt"   (unreliable, unordered, maxRetransmits=0, JSON envelope)
//  - "file" (reliable, ordered, raw binary frames)
class ChannelRouter final
{
public:
    using JsonMessageHandler =
        std::function<void(const std::string &type, const nlohmann::json &payload)>;
    using BinaryMessageHandler =
        std::function<void(const uint8_t *data, size_t size)>;
    using StateChangedHandler = std::function<void(bool controlReady, bool fileReady)>;

    explicit ChannelRouter(remote::core::EventLoop &loop);
    ~ChannelRouter();

    ChannelRouter(const ChannelRouter &) = delete;
    ChannelRouter &operator=(const ChannelRouter &) = delete;

    void setSessionId(std::string sessionId);
    void setHandlers(
        JsonMessageHandler onJsonMessage,
        BinaryMessageHandler onBinaryMessage,
        StateChangedHandler onStateChanged);
    void setAudioBinaryHandler(BinaryMessageHandler onAudioBinary)
    {
        onAudioBinary_ = std::move(onAudioBinary);
    }
    void setRealtimeBinaryHandler(BinaryMessageHandler onRealtimeBinary)
    {
        onRealtimeBinary_ = std::move(onRealtimeBinary);
    }

    bool createCallerChannels(
        const libwebrtc::scoped_refptr<libwebrtc::RTCPeerConnection> &pc);
    void attachIncomingChannel(
        libwebrtc::scoped_refptr<libwebrtc::RTCDataChannel> channel);
    void closeAll();

    bool sendReliable(const std::string &type, const nlohmann::json &payload);
    bool sendRealtime(const std::string &type, const nlohmann::json &payload);
    bool sendRealtimeBinary(const uint8_t *data, size_t size);
    bool sendFileBinary(const uint8_t *data, size_t size);
    bool sendAudioBinary(const uint8_t *data, size_t size);

    bool controlReady() const noexcept { return controlReady_; }
    bool fileReady() const noexcept { return fileReady_; }
    uint64_t fileBufferedAmount() const;

private:
    enum class Slot { Ctl, Rt, File, Audio };

    class ObserverAdapter;

    void bindSlot(
        Slot slot,
        libwebrtc::scoped_refptr<libwebrtc::RTCDataChannel> channel);
    void onSlotStateChanged();
    void onSlotMessage(Slot slot, std::vector<uint8_t> bytes, bool binary);
    bool sendEnvelope(Slot slot, const std::string &type, const nlohmann::json &payload);

    remote::core::EventLoop &loop_;
    std::shared_ptr<std::atomic_bool> alive_ =
        std::make_shared<std::atomic_bool>(true);

    std::string sessionId_;
    int64_t ctlSeq_ = 0;
    int64_t rtSeq_ = 0;
    int64_t lastRemoteCtlSeq_ = 0;
    int64_t lastRemoteRtSeq_ = 0;

    libwebrtc::scoped_refptr<libwebrtc::RTCDataChannel> ctlChannel_;
    libwebrtc::scoped_refptr<libwebrtc::RTCDataChannel> rtChannel_;
    libwebrtc::scoped_refptr<libwebrtc::RTCDataChannel> fileChannel_;
    libwebrtc::scoped_refptr<libwebrtc::RTCDataChannel> audioChannel_;

    std::unique_ptr<ObserverAdapter> ctlObs_;
    std::unique_ptr<ObserverAdapter> rtObs_;
    std::unique_ptr<ObserverAdapter> fileObs_;
    std::unique_ptr<ObserverAdapter> audioObs_;

    bool controlReady_ = false;
    bool fileReady_ = false;

    JsonMessageHandler onJsonMessage_;
    BinaryMessageHandler onBinaryMessage_;
    BinaryMessageHandler onAudioBinary_;
    BinaryMessageHandler onRealtimeBinary_;
    StateChangedHandler onStateChanged_;
};

} // namespace remote::rtc
