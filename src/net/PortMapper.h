#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace qnet::portmap {

inline constexpr uint32_t kLeaseSeconds = 3600;
inline constexpr uint64_t kRenewIntervalMs = 900000;
inline constexpr uint64_t kDiscoveryTimeoutMs = 3000;
inline constexpr uint64_t kHttpTimeoutMs = 4000;
inline constexpr uint16_t kNatPmpPort = 5351;
inline constexpr uint16_t kSsdpPort = 1900;
inline constexpr const char* kSsdpMulticast = "239.255.255.250";

namespace wire {

inline constexpr size_t kNatPmpRequestBytes = 12;
inline constexpr size_t kNatPmpResponseBytes = 16;

inline constexpr size_t kPcpRequestBytes = 60;
inline constexpr size_t kPcpResponseMinBytes = 60;
inline constexpr size_t kNatPmpExtIpRequestBytes = 2;
inline constexpr size_t kNatPmpExtIpResponseBytes = 12;

void encodePcpMapRequest(uint32_t clientIpv4BE, uint16_t internalPort,
                         uint16_t suggestedExternal, uint32_t lifetimeSeconds,
                         const uint8_t nonce[12],
                         uint8_t out[kPcpRequestBytes]);

struct PcpReply {
    uint8_t resultCode = 0;
    uint16_t internalPort = 0;
    uint16_t externalPort = 0;
    uint32_t externalIpv4BE = 0;
    bool hasExternalIpv4 = false;
    uint32_t lifetimeSeconds = 0;
};

bool decodePcpMapResponse(const uint8_t* bytes, size_t length,
                          const uint8_t expectedNonce[12],
                          PcpReply& out, bool& unsupportedVersion);

void encodeNatPmpExternalIpRequest(uint8_t out[kNatPmpExtIpRequestBytes]);

bool decodeNatPmpExternalIpResponse(const uint8_t* bytes, size_t length,
                                    uint32_t& externalIpv4BE,
                                    uint16_t& resultCode);

void encodeNatPmpUdpRequest(uint16_t internalPort, uint16_t suggestedExternal,
                            uint32_t lifetimeSeconds,
                            uint8_t out[kNatPmpRequestBytes]);

struct NatPmpReply {
    uint16_t resultCode = 0;
    uint16_t internalPort = 0;
    uint16_t externalPort = 0;
    uint32_t lifetimeSeconds = 0;
};

bool decodeNatPmpReply(const uint8_t* bytes, size_t length, NatPmpReply& out);

std::string buildSsdpSearchForHost(const char* hostHeader,
                                   const char* searchTarget, unsigned mx);
std::string buildSsdpSearch(const char* searchTarget, unsigned mx);

bool parseSsdpLocation(const std::string& response, std::string& location);

struct HttpUrl {
    std::string host;
    uint16_t port = 80;
    std::string path;
};

bool parseHttpUrl(const std::string& url, HttpUrl& out);

bool resolveControlUrl(const HttpUrl& base, const std::string& controlUrl,
                       HttpUrl& out);
bool resolveControlUrl(const HttpUrl& base, const std::string& urlBase,
                       const std::string& controlUrl, HttpUrl& out);

struct IgdService {
    std::string serviceType;
    std::string controlUrl;
    std::string urlBase;
    bool supportsAddAny = false;
};

bool findWanConnectionService(const std::string& xml, IgdService& out);

struct AddMapping {
    uint16_t externalPort = 0;
    uint16_t internalPort = 0;
    std::string internalClient;
    std::string description;
    uint32_t leaseSeconds = kLeaseSeconds;
};

std::string buildAddPortMappingBody(const std::string& serviceType,
                                    const AddMapping& mapping);
std::string buildAddAnyPortMappingBody(const std::string& serviceType,
                                       const AddMapping& mapping);
std::string buildGetExternalIpBody(const std::string& serviceType);
std::string buildDeletePortMappingBody(const std::string& serviceType,
                                       uint16_t externalPort);

std::string buildSoapRequest(const HttpUrl& target,
                             const std::string& serviceType,
                             const char* action, const std::string& body);

int parseHttpStatus(const std::string& response);

int parseUpnpErrorCode(const std::string& response);

bool parseReservedPortResponse(const std::string& response,
                               uint16_t& externalPort);

bool parseExternalIpResponse(const std::string& response,
                             uint32_t& externalIpv4BE);

bool splitHttpBody(const std::string& response, std::string& body);

bool httpResponseComplete(const std::string& response);

}

enum class MappingState : uint8_t {
    Idle = 0,
    Working,
    Mapped,
    Unavailable,
};

enum class FirewallState : uint8_t {
    Unknown = 0,
    Allowed,
    BlockedSuspected,
};

FirewallState checkWindowsFirewallForCurrentExe();

struct MappingStatus {
    MappingState state = MappingState::Idle;
    uint16_t internalPort = 0;
    uint16_t externalPort = 0;
    uint32_t externalIpv4BE = 0;
    bool cgnatSuspected = false;
    FirewallState firewall = FirewallState::Unknown;
    std::string method;
    std::string detail;
};

class PortMapper {
public:
    PortMapper() = default;
    ~PortMapper();
    PortMapper(const PortMapper&) = delete;
    PortMapper& operator=(const PortMapper&) = delete;

    void requestUdp(uint16_t port, const std::string& description,
                    bool allowAlternateExternalPort = false);

    MappingStatus status() const;

    void release();

private:
    struct Impl;
    Impl* _impl = nullptr;
};

}
