#include "FileChannel.h"
#include "core/Types.h"

#include <cstring>
#include <filesystem>
#include <fstream>

namespace remote::rtc {
namespace {

constexpr uint8_t kPktMeta = 1;
constexpr uint8_t kPktChunk = 2;
constexpr uint8_t kPktEnd = 3;
constexpr size_t kHeaderIdBytes = 36;
constexpr size_t kChunkPayloadBytes = 16 * 1024;
constexpr uint64_t kMaxFileBytes = 50 * 1024 * 1024; // 50 MB over binary channel!
constexpr uint64_t kPumpBufferedThreshold = 256 * 1024;

void writeU32(uint8_t *dst, uint32_t v)
{
    std::memcpy(dst, &v, sizeof(v));
}
void writeU64(uint8_t *dst, uint64_t v)
{
    std::memcpy(dst, &v, sizeof(v));
}
uint32_t readU32(const uint8_t *src)
{
    uint32_t v = 0;
    std::memcpy(&v, src, sizeof(v));
    return v;
}
uint64_t readU64(const uint8_t *src)
{
    uint64_t v = 0;
    std::memcpy(&v, src, sizeof(v));
    return v;
}

} // namespace

FileChannel::FileChannel(ChannelRouter &router)
    : router_(router)
{
}

bool FileChannel::startSendFile(
    const std::string &localPathUtf8, std::string &errorOut)
{
    if (!router_.fileReady()) {
        errorOut = "文件传输通道尚未就绪";
        return false;
    }
    if (!outgoingId_.empty()) {
        errorOut = "当前已有文件正在发送";
        return false;
    }

    const std::filesystem::path filePath(
        remote::core::utf8ToWide(localPathUtf8));
    std::error_code ec;
    if (!std::filesystem::exists(filePath, ec)
        || !std::filesystem::is_regular_file(filePath, ec)) {
        errorOut = "所选文件不存在";
        return false;
    }
    const uint64_t fileSize = std::filesystem::file_size(filePath, ec);
    if (ec || fileSize == 0 || fileSize > kMaxFileBytes) {
        errorOut = "请选择 50 MB 以内的有效文件";
        return false;
    }

    std::ifstream in(filePath, std::ios::binary);
    if (!in.is_open()) {
        errorOut = "无法打开所选文件";
        return false;
    }
    std::vector<uint8_t> bytes(static_cast<size_t>(fileSize));
    in.read(
        reinterpret_cast<char *>(bytes.data()),
        static_cast<std::streamsize>(bytes.size()));
    if (!in || static_cast<size_t>(in.gcount()) != bytes.size()) {
        errorOut = "读取文件失败";
        return false;
    }

    std::string id = remote::core::generateUuid();
    id.resize(kHeaderIdBytes, '0');
    outgoingId_ = id;
    outgoingName_ = remote::core::wideToUtf8(filePath.filename().wstring());
    outgoingBytes_ = std::move(bytes);
    outgoingOffset_ = 0;
    outgoingChunkIdx_ = 0;
    outgoingMetaSent_ = false;

    emitProgress(outgoingId_, "send", outgoingName_, 0, "transferring");
    pumpOutgoing();
    return true;
}

void FileChannel::pumpOutgoing()
{
    if (outgoingId_.empty()) return;
    if (!router_.fileReady()) {
        const std::string id = outgoingId_;
        const std::string name = outgoingName_;
        reset();
        emitProgress(id, "send", name, 0, "cancelled");
        return;
    }

    // Backpressure: wait until SCTP send buffer drains below 256 KB
    while (router_.fileBufferedAmount() < kPumpBufferedThreshold) {
        if (!outgoingMetaSent_) {
            std::vector<uint8_t> pkt(1 + kHeaderIdBytes + 8 + outgoingName_.size());
            pkt[0] = kPktMeta;
            std::memcpy(pkt.data() + 1, outgoingId_.data(), kHeaderIdBytes);
            writeU64(pkt.data() + 1 + kHeaderIdBytes, outgoingBytes_.size());
            std::memcpy(
                pkt.data() + 1 + kHeaderIdBytes + 8,
                outgoingName_.data(), outgoingName_.size());
            if (!router_.sendFileBinary(pkt.data(), pkt.size())) {
                return;
            }
            outgoingMetaSent_ = true;
            continue;
        }

        if (outgoingOffset_ < outgoingBytes_.size()) {
            const size_t chunkLen = (std::min)(
                kChunkPayloadBytes, outgoingBytes_.size() - outgoingOffset_);
            std::vector<uint8_t> pkt(1 + kHeaderIdBytes + 4 + chunkLen);
            pkt[0] = kPktChunk;
            std::memcpy(pkt.data() + 1, outgoingId_.data(), kHeaderIdBytes);
            writeU32(pkt.data() + 1 + kHeaderIdBytes, outgoingChunkIdx_);
            std::memcpy(
                pkt.data() + 1 + kHeaderIdBytes + 4,
                outgoingBytes_.data() + outgoingOffset_, chunkLen);
            if (!router_.sendFileBinary(pkt.data(), pkt.size())) {
                return;
            }
            outgoingOffset_ += chunkLen;
            ++outgoingChunkIdx_;

            if (outgoingChunkIdx_ % 8 == 0
                || outgoingOffset_ >= outgoingBytes_.size()) {
                const int pct = static_cast<int>(
                    outgoingOffset_ * 100 / outgoingBytes_.size());
                emitProgress(outgoingId_, "send", outgoingName_, pct, "transferring");
            }
            continue;
        }

        // Send END packet
        std::vector<uint8_t> endPkt(1 + kHeaderIdBytes + 4);
        endPkt[0] = kPktEnd;
        std::memcpy(endPkt.data() + 1, outgoingId_.data(), kHeaderIdBytes);
        writeU32(endPkt.data() + 1 + kHeaderIdBytes, outgoingChunkIdx_);
        if (!router_.sendFileBinary(endPkt.data(), endPkt.size())) {
            return;
        }

        const std::string doneId = outgoingId_;
        const std::string doneName = outgoingName_;
        outgoingId_.clear();
        outgoingName_.clear();
        outgoingBytes_.clear();
        outgoingOffset_ = 0;
        outgoingChunkIdx_ = 0;
        outgoingMetaSent_ = false;
        emitProgress(doneId, "send", doneName, 100, "completed");
        return;
    }
}

void FileChannel::handleBinaryPacket(const uint8_t *data, size_t size)
{
    if (!data || size < 1 + kHeaderIdBytes) return;
    const uint8_t pktType = data[0];
    const std::string id(reinterpret_cast<const char *>(data + 1), kHeaderIdBytes);
    const uint8_t *body = data + 1 + kHeaderIdBytes;
    const size_t bodyLen = size - (1 + kHeaderIdBytes);

    if (pktType == kPktMeta) {
        if (bodyLen <= 8 || incoming_.size() >= 2) return;
        const uint64_t expectedSize = readU64(body);
        if (expectedSize == 0 || expectedSize > kMaxFileBytes) return;
        const std::string rawName(
            reinterpret_cast<const char *>(body + 8), bodyLen - 8);
        const std::filesystem::path namePath(remote::core::utf8ToWide(rawName));
        const std::string safeName =
            remote::core::wideToUtf8(namePath.filename().wstring());
        if (safeName.empty()) return;

        IncomingTransfer xfer;
        xfer.transferId = id;
        xfer.fileName = safeName;
        xfer.expectedBytes = expectedSize;
        xfer.bytes.reserve(static_cast<size_t>(expectedSize));
        incoming_[id] = std::move(xfer);
        emitProgress(id, "receive", safeName, 0, "transferring");
        return;
    }

    auto it = incoming_.find(id);
    if (it == incoming_.end()) return;

    if (pktType == kPktChunk) {
        if (bodyLen <= 4) return;
        const uint32_t idx = readU32(body);
        const size_t chunkLen = bodyLen - 4;
        if (idx != it->second.nextChunk
            || it->second.bytes.size() + chunkLen > it->second.expectedBytes) {
            const std::string name = it->second.fileName;
            incoming_.erase(it);
            emitProgress(id, "receive", name, 0, "failed");
            return;
        }
        it->second.bytes.insert(
            it->second.bytes.end(), body + 4, body + 4 + chunkLen);
        ++it->second.nextChunk;
        if (it->second.nextChunk % 8 == 0
            || it->second.bytes.size() == it->second.expectedBytes) {
            const int pct = static_cast<int>(
                it->second.bytes.size() * 100 / it->second.expectedBytes);
            emitProgress(id, "receive", it->second.fileName, pct, "transferring");
        }
        return;
    }

    if (pktType == kPktEnd) {
        if (bodyLen < 4) return;
        const uint32_t totalChunks = readU32(body);
        const std::string name = it->second.fileName;
        if (totalChunks != it->second.nextChunk
            || it->second.bytes.size() != it->second.expectedBytes) {
            incoming_.erase(it);
            emitProgress(id, "receive", name, 0, "failed");
            return;
        }
        const auto bytes = std::move(it->second.bytes);
        incoming_.erase(it);
        const std::string savedPath = saveFileToDownloads(name, bytes);
        emitProgress(
            id, "receive", name, 100,
            savedPath.empty() ? "failed" : "completed",
            savedPath);
    }
}

void FileChannel::reset()
{
    outgoingId_.clear();
    outgoingName_.clear();
    outgoingBytes_.clear();
    outgoingOffset_ = 0;
    outgoingChunkIdx_ = 0;
    outgoingMetaSent_ = false;
    incoming_.clear();
}

std::string FileChannel::saveFileToDownloads(
    const std::string &fileName, const std::vector<uint8_t> &bytes) const
{
    std::filesystem::path root = remote::core::knownFolderPath(FOLDERID_Downloads);
    if (root.empty()) {
        root = remote::core::knownFolderPath(FOLDERID_Documents);
    }
    const auto dir = root / L"RemoteCtrl";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (ec) return {};

    const std::filesystem::path fn(remote::core::utf8ToWide(fileName));
    auto target = dir / fn.filename();
    if (std::filesystem::exists(target, ec)) {
        target = dir / (fn.stem().wstring() + L"_"
                        + remote::core::utf8ToWide(remote::core::formatLocalTime("%Y%m%d_%H%M%S"))
                        + fn.extension().wstring());
    }
    const auto part = target.wstring() + L".part";
    {
        std::ofstream out(part, std::ios::binary | std::ios::trunc);
        if (!out.is_open()) return {};
        out.write(
            reinterpret_cast<const char *>(bytes.data()),
            static_cast<std::streamsize>(bytes.size()));
        if (!out) return {};
    }
    if (!MoveFileExW(part.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(part.c_str());
        return {};
    }
    return remote::core::wideToUtf8(target.wstring());
}

void FileChannel::emitProgress(
    const std::string &id, const std::string &direction,
    const std::string &name, int percent, const std::string &state,
    const std::string &savedPath)
{
    if (!onProgress_) return;
    onProgress_({
        {"transferId", id},
        {"direction", direction},
        {"fileName", name},
        {"percent", percent},
        {"state", state},
        {"savedPath", savedPath}
    });
}

} // namespace remote::rtc
