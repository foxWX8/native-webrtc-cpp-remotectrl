#include "ChannelRouter.h"
#include "core/Types.h"

#include <cstring>

namespace remote::rtc {
namespace {

constexpr size_t kMaxCtlMessageBytes = 512 * 1024;
constexpr size_t kMaxRtMessageBytes = 4096;
constexpr size_t kMaxFilePacketBytes = 64 * 1024;
constexpr uint64_t kCtlHighWatermark = 1024 * 1024;
constexpr uint64_t kRtHighWatermark = 256 * 1024;
constexpr uint64_t kFileHighWatermark = 2 * 1024 * 1024;

} // namespace

class ChannelRouter::ObserverAdapter final : public libwebrtc::RTCDataChannelObserver
{
public:
    ObserverAdapter(ChannelRouter &owner, Slot slot)
        : owner_(owner), slot_(slot), alive_(owner.alive_)
    {
    }

    void OnStateChange(libwebrtc::RTCDataChannelState) override
    {
        auto alive = alive_;
        ChannelRouter *ptr = &owner_;
        owner_.loop_.post([ptr, alive]() {
            if (alive->load()) ptr->onSlotStateChanged();
        });
    }

    void OnMessage(const char *buffer, int length, bool binary) override
    {
        if (!buffer || length <= 0 || static_cast<size_t>(length) > kMaxCtlMessageBytes) {
            return;
        }
        std::vector<uint8_t> copy(
            reinterpret_cast<const uint8_t *>(buffer),
            reinterpret_cast<const uint8_t *>(buffer) + length);
        auto alive = alive_;
        ChannelRouter *ptr = &owner_;
        const Slot s = slot_;
        owner_.loop_.post([ptr, alive, s, copy = std::move(copy), binary]() mutable {
            if (alive->load()) {
                ptr->onSlotMessage(s, std::move(copy), binary);
            }
        });
    }

private:
    ChannelRouter &owner_;
    Slot slot_;
    std::shared_ptr<std::atomic_bool> alive_;
};

ChannelRouter::ChannelRouter(remote::core::EventLoop &loop)
    : loop_(loop)
{
}

ChannelRouter::~ChannelRouter()
{
    alive_->store(false);
    closeAll();
}

void ChannelRouter::setSessionId(std::string sessionId)
{
    sessionId_ = std::move(sessionId);
    ctlSeq_ = 0;
    rtSeq_ = 0;
    lastRemoteCtlSeq_ = 0;
    lastRemoteRtSeq_ = 0;
}

void ChannelRouter::setHandlers(
    JsonMessageHandler onJsonMessage,
    BinaryMessageHandler onBinaryMessage,
    StateChangedHandler onStateChanged)
{
    onJsonMessage_ = std::move(onJsonMessage);
    onBinaryMessage_ = std::move(onBinaryMessage);
    onStateChanged_ = std::move(onStateChanged);
}

bool ChannelRouter::createCallerChannels(
    const libwebrtc::scoped_refptr<libwebrtc::RTCPeerConnection> &pc)
{
    if (!pc) return false;

    libwebrtc::RTCDataChannelInit ctlInit;
    ctlInit.ordered = true;
    ctlInit.reliable = true;
    ctlInit.protocol = libwebrtc::string("remotectrl.ctl.v2");
    bindSlot(Slot::Ctl, pc->CreateDataChannel(libwebrtc::string("ctl"), &ctlInit));

    libwebrtc::RTCDataChannelInit rtInit;
    rtInit.ordered = false;
    rtInit.reliable = false;
    rtInit.maxRetransmits = 0;
    rtInit.protocol = libwebrtc::string("remotectrl.rt.v2");
    bindSlot(Slot::Rt, pc->CreateDataChannel(libwebrtc::string("rt"), &rtInit));

    libwebrtc::RTCDataChannelInit fileInit;
    fileInit.ordered = true;
    fileInit.reliable = true;
    fileInit.protocol = libwebrtc::string("remotectrl.file.v2");
    bindSlot(Slot::File, pc->CreateDataChannel(libwebrtc::string("file"), &fileInit));

    libwebrtc::RTCDataChannelInit audioInit;
    audioInit.ordered = true;
    audioInit.reliable = false;
    audioInit.maxRetransmits = 0;
    audioInit.protocol = libwebrtc::string("remotectrl.audio.v2");
    bindSlot(Slot::Audio, pc->CreateDataChannel(libwebrtc::string("audio"), &audioInit));

    return ctlChannel_ && rtChannel_ && fileChannel_;
}

void ChannelRouter::attachIncomingChannel(
    libwebrtc::scoped_refptr<libwebrtc::RTCDataChannel> channel)
{
    if (!channel) return;
    const std::string label = channel->label().std_string();
    if (label == "ctl" || label == "control.reliable") {
        bindSlot(Slot::Ctl, std::move(channel));
    } else if (label == "rt" || label == "control.realtime") {
        bindSlot(Slot::Rt, std::move(channel));
    } else if (label == "file") {
        bindSlot(Slot::File, std::move(channel));
    } else if (label == "audio") {
        bindSlot(Slot::Audio, std::move(channel));
    } else {
        channel->Close();
    }
}

void ChannelRouter::closeAll()
{
    auto release = [](auto &ch, auto &obs) {
        if (ch) {
            ch->UnregisterObserver();
            ch->Close();
            ch = nullptr;
        }
        obs.reset();
    };
    release(ctlChannel_, ctlObs_);
    release(rtChannel_, rtObs_);
    release(fileChannel_, fileObs_);
    release(audioChannel_, audioObs_);
    controlReady_ = false;
    fileReady_ = false;
    ctlSeq_ = 0;
    rtSeq_ = 0;
    lastRemoteCtlSeq_ = 0;
    lastRemoteRtSeq_ = 0;
}

bool ChannelRouter::sendReliable(
    const std::string &type, const nlohmann::json &payload)
{
    return sendEnvelope(Slot::Ctl, type, payload);
}

bool ChannelRouter::sendRealtime(
    const std::string &type, const nlohmann::json &payload)
{
    return sendEnvelope(Slot::Rt, type, payload);
}

bool ChannelRouter::sendRealtimeBinary(const uint8_t *data, size_t size)
{
    if (!data || size == 0 || size > kMaxRtMessageBytes) return false;
    if (!rtChannel_ || rtChannel_->state() != libwebrtc::RTCDataChannelOpen) {
        return false;
    }
    if (rtChannel_->buffered_amount() > kRtHighWatermark) {
        return false;
    }
    rtChannel_->Send(data, static_cast<uint32_t>(size), true);
    return true;
}

bool ChannelRouter::sendFileBinary(const uint8_t *data, size_t size)
{
    if (!data || size == 0 || size > kMaxFilePacketBytes) return false;
    if (!fileChannel_ || fileChannel_->state() != libwebrtc::RTCDataChannelOpen) {
        return false;
    }
    if (fileChannel_->buffered_amount() > kFileHighWatermark) {
        return false;
    }
    fileChannel_->Send(data, static_cast<uint32_t>(size), true);
    return true;
}

bool ChannelRouter::sendAudioBinary(const uint8_t *data, size_t size)
{
    if (!data || size == 0 || size > 16384) return false;
    if (!audioChannel_ || audioChannel_->state() != libwebrtc::RTCDataChannelOpen) {
        return false;
    }
    if (audioChannel_->buffered_amount() > 64 * 1024) {
        return false;
    }
    audioChannel_->Send(data, static_cast<uint32_t>(size), true);
    return true;
}

uint64_t ChannelRouter::fileBufferedAmount() const
{
    if (!fileChannel_ || fileChannel_->state() != libwebrtc::RTCDataChannelOpen) {
        return 0;
    }
    return fileChannel_->buffered_amount();
}

void ChannelRouter::bindSlot(
    Slot slot, libwebrtc::scoped_refptr<libwebrtc::RTCDataChannel> channel)
{
    if (!channel) return;
    auto *targetCh = (slot == Slot::Ctl)   ? &ctlChannel_
                   : (slot == Slot::Rt)    ? &rtChannel_
                   : (slot == Slot::Audio) ? &audioChannel_
                                           : &fileChannel_;
    auto *targetObs = (slot == Slot::Ctl)   ? &ctlObs_
                    : (slot == Slot::Rt)    ? &rtObs_
                    : (slot == Slot::Audio) ? &audioObs_
                                            : &fileObs_;

    if (*targetCh && targetCh->get() != channel.get()) {
        (*targetCh)->UnregisterObserver();
        (*targetCh)->Close();
    }
    *targetObs = std::make_unique<ObserverAdapter>(*this, slot);
    *targetCh = std::move(channel);
    (*targetCh)->RegisterObserver(targetObs->get());
    onSlotStateChanged();
}

void ChannelRouter::onSlotStateChanged()
{
    const bool ctlOpen =
        ctlChannel_ && ctlChannel_->state() == libwebrtc::RTCDataChannelOpen;
    const bool rtOpen =
        rtChannel_ && rtChannel_->state() == libwebrtc::RTCDataChannelOpen;
    const bool fOpen =
        fileChannel_ && fileChannel_->state() == libwebrtc::RTCDataChannelOpen;

    const bool nextCtl = ctlOpen && rtOpen;
    const bool changed = (nextCtl != controlReady_) || (fOpen != fileReady_);
    controlReady_ = nextCtl;
    fileReady_ = fOpen;
    if (changed && onStateChanged_) {
        onStateChanged_(controlReady_, fileReady_);
    }
}

void ChannelRouter::onSlotMessage(
    Slot slot, std::vector<uint8_t> bytes, bool binary)
{
    if (slot == Slot::Audio) {
        if (onAudioBinary_) {
            onAudioBinary_(bytes.data(), bytes.size());
        }
        return;
    }
    if (slot == Slot::Rt && binary) {
        if (onRealtimeBinary_) {
            onRealtimeBinary_(bytes.data(), bytes.size());
        }
        return;
    }
    if (slot == Slot::File || binary) {
        if (onBinaryMessage_) {
            onBinaryMessage_(bytes.data(), bytes.size());
        }
        return;
    }

    nlohmann::json env;
    try {
        env = nlohmann::json::parse(bytes.begin(), bytes.end());
        if (!env.is_object()) return;
    } catch (...) {
        return;
    }

    const int v = env.value("v", 0);
    if (v != 2 && v != 1) return;

    const std::string msgSession = env.value("sessionId", std::string{});
    if (!sessionId_.empty() && !msgSession.empty() && msgSession != sessionId_) {
        return;
    }

    const int64_t seq = env.value("seq", int64_t{0});
    int64_t &lastSeq = (slot == Slot::Rt) ? lastRemoteRtSeq_ : lastRemoteCtlSeq_;
    if (seq <= lastSeq) {
        return;
    }
    lastSeq = seq;

    const std::string type = env.value("type", std::string{});
    const nlohmann::json payload =
        env.contains("payload") && env["payload"].is_object()
            ? env["payload"]
            : nlohmann::json::object();
    if (!type.empty() && onJsonMessage_) {
        onJsonMessage_(type, payload);
    }
}

bool ChannelRouter::sendEnvelope(
    Slot slot, const std::string &type, const nlohmann::json &payload)
{
    auto &ch = (slot == Slot::Rt) ? rtChannel_ : ctlChannel_;
    if (!ch || ch->state() != libwebrtc::RTCDataChannelOpen) {
        return false;
    }
    const uint64_t watermark =
        (slot == Slot::Rt) ? kRtHighWatermark : kCtlHighWatermark;
    if (ch->buffered_amount() > watermark) {
        return false;
    }

    int64_t &seq = (slot == Slot::Rt) ? rtSeq_ : ctlSeq_;
    const nlohmann::json env = {
        {"v", 2},
        {"type", type},
        {"sessionId", sessionId_},
        {"seq", ++seq},
        {"ts", remote::core::nowMs()},
        {"payload", payload}
    };
    std::string dumped;
    try {
        dumped = env.dump(
            -1, ' ', false, nlohmann::json::error_handler_t::replace);
    } catch (...) {
        return false;
    }
    const size_t maxBytes =
        (slot == Slot::Rt) ? kMaxRtMessageBytes : kMaxCtlMessageBytes;
    if (dumped.size() > maxBytes) {
        return false;
    }
    ch->Send(
        reinterpret_cast<const uint8_t *>(dumped.data()),
        static_cast<uint32_t>(dumped.size()), false);
    return true;
}

} // namespace remote::rtc
