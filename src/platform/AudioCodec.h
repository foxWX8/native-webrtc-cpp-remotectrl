#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <vector>

namespace remote::platform {

// Lightweight, zero-dependency Stereo IMA-ADPCM codec (4:1 compression).
// 20ms @ 48kHz Stereo = 960 frames -> 974 bytes/packet (~390 kbps, single UDP MTU).
namespace adpcm {

inline constexpr uint8_t kPacketMagic = 0xA1;
inline constexpr size_t kHeaderBytes = 14;

inline constexpr std::array<int, 16> kIndexTable = {
    -1, -1, -1, -1, 2, 4, 6, 8,
    -1, -1, -1, -1, 2, 4, 6, 8
};

inline constexpr std::array<int, 89> kStepTable = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17,
    19, 21, 23, 25, 28, 31, 34, 37, 41, 45,
    50, 55, 60, 66, 73, 80, 88, 97, 107, 118,
    130, 143, 157, 173, 190, 209, 230, 253, 279, 307,
    337, 371, 408, 449, 494, 544, 598, 658, 724, 796,
    876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066,
    2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358,
    5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899,
    15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767
};

struct ChannelState
{
    int predictor = 0;
    int stepIndex = 0;
};

inline uint8_t encodeSample(int sample, ChannelState &st)
{
    int step = kStepTable[static_cast<size_t>(st.stepIndex)];
    int diff = sample - st.predictor;
    uint8_t nibble = 0;
    if (diff < 0) {
        nibble = 8;
        diff = -diff;
    }
    int delta = step >> 3;
    if (diff >= step) {
        nibble |= 4;
        diff -= step;
        delta += step;
    }
    step >>= 1;
    if (diff >= step) {
        nibble |= 2;
        diff -= step;
        delta += step;
    }
    step >>= 1;
    if (diff >= step) {
        nibble |= 1;
        delta += step;
    }
    st.predictor += (nibble & 8) ? -delta : delta;
    st.predictor = std::clamp(st.predictor, -32768, 32767);
    st.stepIndex = std::clamp(st.stepIndex + kIndexTable[nibble], 0, 88);
    return nibble;
}

inline int16_t decodeSample(uint8_t nibble, ChannelState &st)
{
    int step = kStepTable[static_cast<size_t>(st.stepIndex)];
    int delta = step >> 3;
    if (nibble & 4) delta += step;
    if (nibble & 2) delta += step >> 1;
    if (nibble & 1) delta += step >> 2;
    st.predictor += (nibble & 8) ? -delta : delta;
    st.predictor = std::clamp(st.predictor, -32768, 32767);
    st.stepIndex = std::clamp(st.stepIndex + kIndexTable[nibble & 0x0F], 0, 88);
    return static_cast<int16_t>(st.predictor);
}

inline int estimateInitialStepIndex(
    const int16_t *pcm, int channels, int ch, size_t frames)
{
    if (!pcm || frames < 2) return 0;
    const size_t probeFrames = (std::min)(frames, size_t{12});
    int maxDiff = 0;
    for (size_t f = 1; f < probeFrames; ++f) {
        const int a = pcm[(f - 1) * static_cast<size_t>(channels) + ch];
        const int b = pcm[f * static_cast<size_t>(channels) + ch];
        const int d = (a > b) ? (a - b) : (b - a);
        if (d > maxDiff) maxDiff = d;
    }
    // Find closest step table entry so loud transients don't suffer 50Hz slope-overload buzz
    int bestIdx = 0;
    for (int i = 0; i < 89; ++i) {
        if (kStepTable[static_cast<size_t>(i)] >= maxDiff / 2) {
            bestIdx = i;
            break;
        }
        bestIdx = i;
    }
    return bestIdx;
}

// Encodes interleaved int16 PCM (1 or 2 channels) into a self-contained packet.
// Each packet carries its own initial predictor/stepIndex so UDP packet loss never desyncs audio!
inline std::vector<uint8_t> encodePacket(
    const int16_t *pcm, int sampleRate, int channels, size_t frames)
{
    if (!pcm || frames == 0 || (channels != 1 && channels != 2)) return {};

    ChannelState st[2]{};
    st[0].predictor = pcm[0];
    st[0].stepIndex = estimateInitialStepIndex(pcm, channels, 0, frames);
    st[1].predictor = (channels == 2) ? pcm[1] : pcm[0];
    st[1].stepIndex = (channels == 2)
        ? estimateInitialStepIndex(pcm, channels, 1, frames)
        : st[0].stepIndex;

    const size_t dataNibbles = (frames > 1 ? (frames - 1) : 0) * static_cast<size_t>(channels);
    const size_t payloadBytes = (dataNibbles + 1) / 2;
    std::vector<uint8_t> out(kHeaderBytes + payloadBytes, 0);

    out[0] = kPacketMagic;
    out[1] = static_cast<uint8_t>(channels);
    const uint16_t rateDiv100 = static_cast<uint16_t>((std::max)(80, sampleRate / 100));
    const uint16_t frameCount16 = static_cast<uint16_t>((std::min)(frames, size_t{65535}));
    std::memcpy(out.data() + 2, &rateDiv100, 2);
    std::memcpy(out.data() + 4, &frameCount16, 2);

    const int16_t p0 = static_cast<int16_t>(st[0].predictor);
    const int16_t p1 = static_cast<int16_t>(st[1].predictor);
    std::memcpy(out.data() + 6, &p0, 2);
    out[8] = static_cast<uint8_t>(st[0].stepIndex);
    out[9] = 0;
    std::memcpy(out.data() + 10, &p1, 2);
    out[12] = static_cast<uint8_t>(st[1].stepIndex);
    out[13] = 0;

    size_t nibIdx = 0;
    for (size_t f = 1; f < frames; ++f) {
        for (int ch = 0; ch < channels; ++ch) {
            const uint8_t nib = encodeSample(pcm[f * static_cast<size_t>(channels) + ch], st[ch]);
            const size_t bytePos = kHeaderBytes + (nibIdx >> 1);
            if ((nibIdx & 1) == 0) {
                out[bytePos] = nib & 0x0F;
            } else {
                out[bytePos] |= static_cast<uint8_t>((nib & 0x0F) << 4);
            }
            ++nibIdx;
        }
    }
    return out;
}

struct DecodedPacket
{
    int sampleRate = 48000;
    int channels = 2;
    std::vector<int16_t> pcm;
};

inline bool decodePacket(const uint8_t *data, size_t size, DecodedPacket &out)
{
    if (!data || size < kHeaderBytes || data[0] != kPacketMagic) return false;
    const int channels = data[1];
    if (channels != 1 && channels != 2) return false;

    uint16_t rateDiv100 = 0;
    uint16_t frames = 0;
    std::memcpy(&rateDiv100, data + 2, 2);
    std::memcpy(&frames, data + 4, 2);
    if (rateDiv100 < 80 || rateDiv100 > 1920 || frames == 0 || frames > 4096) {
        return false;
    }

    const size_t expectedNibbles = (frames > 1 ? (frames - 1) : 0) * static_cast<size_t>(channels);
    const size_t expectedBytes = kHeaderBytes + ((expectedNibbles + 1) / 2);
    if (size < expectedBytes) return false;

    ChannelState st[2]{};
    int16_t p0 = 0, p1 = 0;
    std::memcpy(&p0, data + 6, 2);
    std::memcpy(&p1, data + 10, 2);
    st[0].predictor = p0;
    st[0].stepIndex = std::clamp(static_cast<int>(data[8]), 0, 88);
    st[1].predictor = p1;
    st[1].stepIndex = std::clamp(static_cast<int>(data[12]), 0, 88);

    out.sampleRate = static_cast<int>(rateDiv100) * 100;
    out.channels = channels;
    out.pcm.resize(static_cast<size_t>(frames) * static_cast<size_t>(channels));
    out.pcm[0] = p0;
    if (channels == 2) out.pcm[1] = p1;

    size_t nibIdx = 0;
    for (size_t f = 1; f < frames; ++f) {
        for (int ch = 0; ch < channels; ++ch) {
            const uint8_t packed = data[kHeaderBytes + (nibIdx >> 1)];
            const uint8_t nib = (nibIdx & 1) == 0 ? (packed & 0x0F) : ((packed >> 4) & 0x0F);
            out.pcm[f * static_cast<size_t>(channels) + ch] = decodeSample(nib, st[ch]);
            ++nibIdx;
        }
    }
    return true;
}

} // namespace adpcm
} // namespace remote::platform
