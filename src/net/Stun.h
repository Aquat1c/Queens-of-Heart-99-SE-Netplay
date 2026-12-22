#pragma once

#include "RouteCandidates.h"

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace qnet::stun {

inline constexpr uint32_t kStunMagicCookie = 0x2112A442u;
inline constexpr size_t kStunRequestBytes = 20;
inline constexpr size_t kStunTxIdBytes = 12;

struct StunBindingResult {
    uint32_t ipv4BE = 0;
    uint16_t portHost = 0;
    bool xorMapped = false;
};

inline void buildStunBindingRequest(const uint8_t txId[kStunTxIdBytes],
                                    uint8_t out[kStunRequestBytes]) {
    out[0] = 0x00u;
    out[1] = 0x01u;
    out[2] = 0x00u;
    out[3] = 0x00u;
    out[4] = 0x21u;
    out[5] = 0x12u;
    out[6] = 0xA4u;
    out[7] = 0x42u;
    std::memcpy(out + 8, txId, kStunTxIdBytes);
}

inline bool isUsableStunIpv4BE(uint32_t ipv4BE) {
    return !isNonUnicastBE(ipv4BE)
        && !isLoopbackBE(ipv4BE)
        && !isLinkLocalBE(ipv4BE);
}

inline bool parseStunBindingResponse(const uint8_t* bytes,
                                     size_t length,
                                     const uint8_t expectedTxId[kStunTxIdBytes],
                                     StunBindingResult& out) {
    out = StunBindingResult{};
    if (bytes == nullptr || expectedTxId == nullptr || length < kStunRequestBytes)
        return false;
    if (bytes[0] != 0x01u || bytes[1] != 0x01u)
        return false;
    const uint16_t msgLen = static_cast<uint16_t>(
        (static_cast<uint16_t>(bytes[2]) << 8) | static_cast<uint16_t>(bytes[3]));
    if ((msgLen & 3u) != 0u || kStunRequestBytes + static_cast<size_t>(msgLen) > length)
        return false;
    if (bytes[4] != 0x21u || bytes[5] != 0x12u
        || bytes[6] != 0xA4u || bytes[7] != 0x42u) {
        return false;
    }
    if (std::memcmp(bytes + 8, expectedTxId, kStunTxIdBytes) != 0)
        return false;

    const size_t end = kStunRequestBytes + static_cast<size_t>(msgLen);
    bool haveFallback = false;
    StunBindingResult fallback{};

    size_t pos = kStunRequestBytes;
    while (pos + 4u <= end) {
        const uint16_t attrType = static_cast<uint16_t>(
            (static_cast<uint16_t>(bytes[pos]) << 8)
            | static_cast<uint16_t>(bytes[pos + 1]));
        const uint16_t attrLen = static_cast<uint16_t>(
            (static_cast<uint16_t>(bytes[pos + 2]) << 8)
            | static_cast<uint16_t>(bytes[pos + 3]));
        pos += 4u;
        if (pos + attrLen > end) break;

        const bool isXor = (attrType == 0x0020u);
        const bool isPlain = (attrType == 0x0001u);
        if ((isXor || isPlain) && attrLen >= 8u && bytes[pos + 1] == 0x01u) {
            uint16_t port = static_cast<uint16_t>(
                (static_cast<uint16_t>(bytes[pos + 2]) << 8)
                | static_cast<uint16_t>(bytes[pos + 3]));
            uint8_t ipBytes[4] = {
                bytes[pos + 4], bytes[pos + 5], bytes[pos + 6], bytes[pos + 7]
            };
            if (isXor) {
                port ^= static_cast<uint16_t>((kStunMagicCookie >> 16) & 0xFFFFu);
                ipBytes[0] ^= 0x21u;
                ipBytes[1] ^= 0x12u;
                ipBytes[2] ^= 0xA4u;
                ipBytes[3] ^= 0x42u;
            }
            uint32_t ipv4BE = 0;
            std::memcpy(&ipv4BE, ipBytes, sizeof(ipv4BE));
            if (isUsableStunIpv4BE(ipv4BE)) {
                if (isXor) {
                    out.ipv4BE = ipv4BE;
                    out.portHost = port;
                    out.xorMapped = true;
                    return true;
                }
                if (!haveFallback) {
                    fallback.ipv4BE = ipv4BE;
                    fallback.portHost = port;
                    fallback.xorMapped = false;
                    haveFallback = true;
                }
            }
        }
        const size_t padded = (static_cast<size_t>(attrLen) + 3u) & ~size_t{3u};
        if (padded > end - pos) break;
        pos += padded;
    }

    if (haveFallback) {
        out = fallback;
        return true;
    }
    return false;
}

}
