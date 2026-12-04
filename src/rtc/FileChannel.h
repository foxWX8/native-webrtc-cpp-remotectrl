#pragma once

#include "rtc/ChannelRouter.h"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace remote::rtc {

// Binary chunked file transfer over the dedicated "file" DataChannel.
// Packet wire format (little-endian):
//   [0]      uint8_t  packetType: 1=META, 2=CHUNK, 3=END
//   [1..36]  char[36] transferId (UUID ASCII)
//   META :   [37..44] uint64_t fileSize | [45..N] UTF-8 fileName
//   CHUNK:   [37..40] uint32_t chunkIndex | [41..N] raw payload (up to 16 KB)
//   END  :   [37..40] uint32_t totalChunks
class FileChannel final
{
public:
    using ProgressCallback =
        std::function<void(const nlohmann::json &transferEvent)>;

    explicit FileChannel(ChannelRouter &router);

    void setProgressCallback(ProgressCallback cb) { onProgress_ = std::move(cb); }

    bool startSendFile(const std::string &localPathUtf8, std::string &errorOut);
    void pumpOutgoing();
    void handleBinaryPacket(const uint8_t *data, size_t size);
    void reset();

    bool active() const noexcept
    {
        return !outgoingId_.empty() || !incoming_.empty();
    }

private:
    struct IncomingTransfer
    {
        std::string transferId;
        std::string fileName;
        uint64_t expectedBytes = 0;
        uint32_t nextChunk = 0;
        std::vector<uint8_t> bytes;
    };

    std::string saveFileToDownloads(
        const std::string &fileName, const std::vector<uint8_t> &bytes) const;
    void emitProgress(
        const std::string &id, const std::string &direction,
        const std::string &name, int percent, const std::string &state,
        const std::string &savedPath = {});

    ChannelRouter &router_;
    ProgressCallback onProgress_;

    std::string outgoingId_;
    std::string outgoingName_;
    std::vector<uint8_t> outgoingBytes_;
    size_t outgoingOffset_ = 0;
    uint32_t outgoingChunkIdx_ = 0;
    bool outgoingMetaSent_ = false;

    std::unordered_map<std::string, IncomingTransfer> incoming_;
};

} // namespace remote::rtc
