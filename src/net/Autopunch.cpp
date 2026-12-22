#include "Autopunch.h"
#include "RouteCandidates.h"

#include <cstring>

namespace qnet::autopunch {

namespace {

void writeBe16(uint8_t* out, uint16_t value) {
    out[0] = static_cast<uint8_t>((value >> 8) & 0xFFu);
    out[1] = static_cast<uint8_t>(value & 0xFFu);
}

uint16_t readBe16(const uint8_t* in) {
    return static_cast<uint16_t>((static_cast<uint16_t>(in[0]) << 8)
                                 | static_cast<uint16_t>(in[1]));
}

}

bool encodeRegister(uint16_t localPort, uint8_t out[kRegisterBytes]) {
    if (out == nullptr || localPort == 0u)
        return false;
    writeBe16(out, localPort);
    return true;
}

bool encodeLookup(uint16_t localPort,
                  uint32_t targetIpv4NetworkOrder,
                  uint16_t targetPort,
                  uint8_t out[kLookupBytes]) {
    if (out == nullptr || localPort == 0u || targetPort == 0u
        || targetIpv4NetworkOrder == 0u) {
        return false;
    }
    writeBe16(out, localPort);
    // already network order at both ends: a htonl/ntohl here breaks one endianness
    std::memcpy(out + 2, &targetIpv4NetworkOrder, sizeof(targetIpv4NetworkOrder));
    writeBe16(out + 6, targetPort);
    return true;
}

bool decodeMapping(const uint8_t* bytes, size_t length, Mapping& out) {
    out = Mapping{};
    if (bytes == nullptr || length != kMappingBytes)
        return false;

    Mapping mapping{};
    mapping.internalPort = readBe16(bytes);
    mapping.natPort = readBe16(bytes + 2);
    std::memcpy(&mapping.ipv4NetworkOrder, bytes + 4,
                sizeof(mapping.ipv4NetworkOrder));

    if (mapping.internalPort == 0u || mapping.natPort == 0u
        || mapping.ipv4NetworkOrder == 0u) {
        return false;
    }
    out = mapping;
    return true;
}

bool isPunchProbe(const uint8_t* bytes, size_t length) {
    return bytes != nullptr && length == kPunchBytes && bytes[0] == kPunchByte;
}

bool isSweepableIpv4BE(uint32_t ipv4NetworkOrder) {
    return !isNonUnicastBE(ipv4NetworkOrder)
        && !isLoopbackBE(ipv4NetworkOrder)
        && !isLinkLocalBE(ipv4NetworkOrder);
}

size_t selectPortSweepTargets(uint16_t basePortHostOrder, size_t& cursor,
                              size_t maxProbes, uint16_t* outPortsHostOrder) {
    if (outPortsHostOrder == nullptr || basePortHostOrder == 0u || maxProbes == 0u)
        return 0;
    constexpr size_t kSlots = static_cast<size_t>(kPortSweepRadius) * 2u;
    size_t emitted = 0;
    for (size_t step = 0; step < kSlots && emitted < maxProbes; ++step) {
        const size_t idx = (cursor + step) % kSlots;
        const int32_t magnitude = static_cast<int32_t>((idx / 2u) + 1u);
        const int32_t delta = ((idx & 1u) == 0u) ? magnitude : -magnitude;
        const int32_t candidate = static_cast<int32_t>(basePortHostOrder) + delta;
        if (candidate < static_cast<int32_t>(kPortSweepMinPort) || candidate > 65535)
            continue;
        outPortsHostOrder[emitted++] = static_cast<uint16_t>(candidate);
    }
    cursor = (cursor + maxProbes) % kSlots;
    return emitted;
}

}
