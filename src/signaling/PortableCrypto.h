#pragma once

// Portable, zero-OS-dependency C++20 crypto, UUID, and clock utilities
// so SignalingServer compiles cleanly on both Windows (IOCP) and Linux (epoll).

#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <string_view>

namespace remote::signaling::portable {

inline int64_t nowMs() noexcept
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

inline std::string generateUuidV4()
{
    thread_local std::mt19937_64 rng{
        []() {
            std::random_device rd;
            std::seed_seq seq{rd(), rd(), rd(), rd()};
            return std::mt19937_64(seq);
        }()
    };
    const uint64_t hi = rng();
    const uint64_t lo = rng();

    std::array<uint8_t, 16> b{};
    std::memcpy(b.data(), &hi, 8);
    std::memcpy(b.data() + 8, &lo, 8);
    b[6] = static_cast<uint8_t>((b[6] & 0x0F) | 0x40); // version 4
    b[8] = static_cast<uint8_t>((b[8] & 0x3F) | 0x80); // RFC 4122 variant

    char out[37]{};
    std::snprintf(
        out, sizeof(out),
        "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
        b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7],
        b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
    return std::string(out, 36);
}

namespace detail {

constexpr uint32_t rotr(uint32_t x, uint32_t n) noexcept
{
    return (x >> n) | (x << (32U - n));
}

inline std::array<uint8_t, 32> sha256Raw(const uint8_t *data, size_t len) noexcept
{
    static constexpr std::array<uint32_t, 64> k = {
        0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U, 0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
        0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U, 0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
        0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU, 0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
        0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U, 0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
        0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U, 0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
        0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U, 0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
        0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U, 0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
        0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U, 0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U
    };

    std::array<uint32_t, 8> h = {
        0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
        0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U
    };

    auto processBlock = [&](const uint8_t block[64]) noexcept {
        uint32_t w[64]{};
        for (int i = 0; i < 16; ++i) {
            w[i] = (static_cast<uint32_t>(block[i * 4]) << 24)
                 | (static_cast<uint32_t>(block[i * 4 + 1]) << 16)
                 | (static_cast<uint32_t>(block[i * 4 + 2]) << 8)
                 | static_cast<uint32_t>(block[i * 4 + 3]);
        }
        for (int i = 16; i < 64; ++i) {
            const uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }

        uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
        uint32_t e = h[4], f = h[5], g = h[6], hh = h[7];

        for (int i = 0; i < 64; ++i) {
            const uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            const uint32_t ch = (e & f) ^ ((~e) & g);
            const uint32_t temp1 = hh + S1 + ch + k[i] + w[i];
            const uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const uint32_t temp2 = S0 + maj;

            hh = g; g = f; f = e; e = d + temp1;
            d = c; c = b; b = a; a = temp1 + temp2;
        }

        h[0] += a; h[1] += b; h[2] += c; h[3] += d;
        h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    };

    size_t offset = 0;
    while (offset + 64 <= len) {
        processBlock(data + offset);
        offset += 64;
    }

    uint8_t tail[128]{};
    const size_t rem = len - offset;
    if (rem > 0) {
        std::memcpy(tail, data + offset, rem);
    }
    tail[rem] = 0x80;

    const size_t totalBlocks = (rem >= 56) ? 2 : 1;
    const uint64_t bitLen = static_cast<uint64_t>(len) * 8ULL;
    const size_t lenPos = totalBlocks * 64 - 8;
    for (int i = 0; i < 8; ++i) {
        tail[lenPos + i] = static_cast<uint8_t>((bitLen >> ((7 - i) * 8)) & 0xFFU);
    }

    processBlock(tail);
    if (totalBlocks == 2) {
        processBlock(tail + 64);
    }

    std::array<uint8_t, 32> digest{};
    for (int i = 0; i < 8; ++i) {
        digest[i * 4] = static_cast<uint8_t>((h[i] >> 24) & 0xFFU);
        digest[i * 4 + 1] = static_cast<uint8_t>((h[i] >> 16) & 0xFFU);
        digest[i * 4 + 2] = static_cast<uint8_t>((h[i] >> 8) & 0xFFU);
        digest[i * 4 + 3] = static_cast<uint8_t>(h[i] & 0xFFU);
    }
    return digest;
}

} // namespace detail

inline std::string hmacSha256Hex(std::string_view key, std::string_view message)
{
    if (key.empty()) return {};

    std::array<uint8_t, 64> keyBlock{};
    if (key.size() > 64) {
        const auto hashed = detail::sha256Raw(
            reinterpret_cast<const uint8_t *>(key.data()), key.size());
        std::memcpy(keyBlock.data(), hashed.data(), 32);
    } else {
        std::memcpy(keyBlock.data(), key.data(), key.size());
    }

    std::array<uint8_t, 64> oKeyPad{};
    std::string innerBuf;
    innerBuf.resize(64 + message.size());
    for (size_t i = 0; i < 64; ++i) {
        oKeyPad[i] = static_cast<uint8_t>(keyBlock[i] ^ 0x5CU);
        innerBuf[i] = static_cast<char>(keyBlock[i] ^ 0x36U);
    }
    if (!message.empty()) {
        std::memcpy(innerBuf.data() + 64, message.data(), message.size());
    }

    const auto innerDigest = detail::sha256Raw(
        reinterpret_cast<const uint8_t *>(innerBuf.data()), innerBuf.size());

    std::array<uint8_t, 96> outerBuf{};
    std::memcpy(outerBuf.data(), oKeyPad.data(), 64);
    std::memcpy(outerBuf.data() + 64, innerDigest.data(), 32);
    const auto finalDigest = detail::sha256Raw(outerBuf.data(), outerBuf.size());

    static constexpr char kHex[] = "0123456789abcdef";
    std::string hex(64, '\0');
    for (size_t i = 0; i < 32; ++i) {
        hex[i * 2] = kHex[(finalDigest[i] >> 4) & 0x0FU];
        hex[i * 2 + 1] = kHex[finalDigest[i] & 0x0FU];
    }
    return hex;
}

// Constant-time hex/token comparison to prevent timing side-channels
inline bool constantTimeEquals(std::string_view a, std::string_view b) noexcept
{
    if (a.size() != b.size()) return false;
    uint8_t diff = 0;
    for (size_t i = 0; i < a.size(); ++i) {
        diff |= static_cast<uint8_t>(a[i] ^ b[i]);
    }
    return diff == 0;
}

} // namespace remote::signaling::portable
