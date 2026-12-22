#include "PortMapper.h"

#include "RouteCandidates.h"
#include "SecureRandom.h"
#include "Sockets.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <windows.h>

#pragma comment(lib, "iphlpapi.lib")
#pragma comment(lib, "ws2_32.lib")

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

namespace qnet::portmap {
namespace wire {
namespace {

char lowerAscii(const char c) {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

std::string lowerCopy(const std::string& in) {
    std::string out(in);
    for (char& c : out) c = lowerAscii(c);
    return out;
}

size_t findNoCase(const std::string& haystack, const char* needle,
                  const size_t from = 0) {
    const std::string lowered = lowerCopy(haystack);
    std::string lowerNeedle(needle);
    for (char& c : lowerNeedle) c = lowerAscii(c);
    return lowered.find(lowerNeedle, from);
}

void appendUInt(std::string& out, const uint32_t value) {
    char text[16];
    std::snprintf(text, sizeof(text), "%u", value);
    out += text;
}

void writeBe16(uint8_t* out, const uint16_t value) {
    out[0] = static_cast<uint8_t>((value >> 8) & 0xFFu);
    out[1] = static_cast<uint8_t>(value & 0xFFu);
}

void writeBe32(uint8_t* out, const uint32_t value) {
    out[0] = static_cast<uint8_t>((value >> 24) & 0xFFu);
    out[1] = static_cast<uint8_t>((value >> 16) & 0xFFu);
    out[2] = static_cast<uint8_t>((value >> 8) & 0xFFu);
    out[3] = static_cast<uint8_t>(value & 0xFFu);
}

uint16_t readBe16(const uint8_t* in) {
    return static_cast<uint16_t>((static_cast<uint16_t>(in[0]) << 8)
                                 | static_cast<uint16_t>(in[1]));
}

uint32_t readBe32(const uint8_t* in) {
    return (static_cast<uint32_t>(in[0]) << 24)
         | (static_cast<uint32_t>(in[1]) << 16)
         | (static_cast<uint32_t>(in[2]) << 8)
         | static_cast<uint32_t>(in[3]);
}

void writeIpv4MappedV6(uint8_t* out, const uint32_t ipv4BE) {
    std::memset(out, 0, 10);
    out[10] = 0xFFu;
    out[11] = 0xFFu;
    std::memcpy(out + 12, &ipv4BE, sizeof(ipv4BE));
}

bool readIpv4MappedV6(const uint8_t* in, uint32_t& ipv4BE) {
    for (size_t i = 0; i < 10; ++i) {
        if (in[i] != 0u) return false;
    }
    if (in[10] != 0xFFu || in[11] != 0xFFu) return false;
    std::memcpy(&ipv4BE, in + 12, sizeof(ipv4BE));
    return true;
}

std::string escapeXml(const std::string& in) {
    std::string out;
    out.reserve(in.size() + 8);
    for (const char c : in) {
        switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            case '\'': out += "&apos;"; break;
            default:
                if (static_cast<unsigned char>(c) >= 0x20u) out += c;
                break;
        }
    }
    return out;
}

std::string unescapeBasicXml(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    for (size_t i = 0; i < in.size(); ++i) {
        if (in[i] == '&' && in.compare(i, 5, "&amp;") == 0) {
            out.push_back('&');
            i += 4;
            continue;
        }
        out.push_back(in[i]);
    }
    return out;
}

std::string trimAscii(const std::string& in) {
    const size_t first = in.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return {};
    const size_t last = in.find_last_not_of(" \t\r\n");
    return in.substr(first, last - first + 1);
}

bool elementText(const std::string& xml, const std::string& tag,
                 const size_t from, std::string& out, size_t& afterEnd) {
    const std::string open = "<" + tag;
    const std::string close = "</" + tag;
    const size_t openAt = findNoCase(xml, open.c_str(), from);
    if (openAt == std::string::npos) return false;
    const size_t openEnd = xml.find('>', openAt);
    if (openEnd == std::string::npos) return false;
    const size_t closeAt = findNoCase(xml, close.c_str(), openEnd);
    if (closeAt == std::string::npos) return false;
    out = trimAscii(xml.substr(openEnd + 1, closeAt - openEnd - 1));
    afterEnd = closeAt;
    return true;
}

bool parseUintDec(const std::string& text, uint32_t& out) {
    if (text.empty() || text.size() > 10) return false;
    uint64_t value = 0;
    for (const char c : text) {
        if (c < '0' || c > '9') return false;
        value = value * 10u + static_cast<uint64_t>(c - '0');
        if (value > 0xFFFFFFFFull) return false;
    }
    out = static_cast<uint32_t>(value);
    return true;
}

bool parseChunkSize(const std::string& line, size_t& out) {
    std::string trimmed = trimAscii(line);
    const size_t semi = trimmed.find(';');
    if (semi != std::string::npos) trimmed = trimAscii(trimmed.substr(0, semi));
    if (trimmed.empty() || trimmed.size() > 8) return false;
    size_t value = 0;
    for (const char c : trimmed) {
        unsigned digit = 0;
        if (c >= '0' && c <= '9') digit = static_cast<unsigned>(c - '0');
        else if (c >= 'a' && c <= 'f') digit = 10u + static_cast<unsigned>(c - 'a');
        else if (c >= 'A' && c <= 'F') digit = 10u + static_cast<unsigned>(c - 'A');
        else return false;
        value = (value << 4) | digit;
    }
    out = value;
    return true;
}

}

void encodePcpMapRequest(const uint32_t clientIpv4BE,
                         const uint16_t internalPort,
                         const uint16_t suggestedExternal,
                         const uint32_t lifetimeSeconds,
                         const uint8_t nonce[12],
                         uint8_t out[kPcpRequestBytes]) {
    std::memset(out, 0, kPcpRequestBytes);
    out[0] = 2u;
    out[1] = 1u;
    writeBe32(out + 4, lifetimeSeconds);
    writeIpv4MappedV6(out + 8, clientIpv4BE);
    if (nonce != nullptr) std::memcpy(out + 24, nonce, 12);
    out[36] = 17u;
    writeBe16(out + 40, internalPort);
    writeBe16(out + 42, suggestedExternal);
    writeIpv4MappedV6(out + 44, 0u);
}

bool decodePcpMapResponse(const uint8_t* bytes, const size_t length,
                          const uint8_t expectedNonce[12],
                          PcpReply& out, bool& unsupportedVersion) {
    out = PcpReply{};
    unsupportedVersion = false;
    if (bytes == nullptr || expectedNonce == nullptr || length < 24u)
        return false;
    const uint8_t version = bytes[0];
    const uint8_t rOp = bytes[1];
    const uint8_t result = bytes[3];
    if ((rOp & 0x80u) == 0u || (rOp & 0x7Fu) != 1u) return false;
    if (version != 2u || result == 1u) {
        unsupportedVersion = true;
        out.resultCode = result;
        return false;
    }
    if (length < kPcpResponseMinBytes) return false;
    if (std::memcmp(bytes + 24, expectedNonce, 12) != 0) return false;
    if (bytes[36] != 17u) return false;
    out.resultCode = result;
    out.lifetimeSeconds = readBe32(bytes + 4);
    out.internalPort = readBe16(bytes + 40);
    out.externalPort = readBe16(bytes + 42);
    uint32_t extIpv4BE = 0;
    if (readIpv4MappedV6(bytes + 44, extIpv4BE) && extIpv4BE != 0u) {
        out.externalIpv4BE = extIpv4BE;
        out.hasExternalIpv4 = true;
    }
    return true;
}

void encodeNatPmpExternalIpRequest(uint8_t out[kNatPmpExtIpRequestBytes]) {
    out[0] = 0u;
    out[1] = 0u;
}

bool decodeNatPmpExternalIpResponse(const uint8_t* bytes, const size_t length,
                                    uint32_t& externalIpv4BE,
                                    uint16_t& resultCode) {
    externalIpv4BE = 0;
    resultCode = 0;
    if (bytes == nullptr || length != kNatPmpExtIpResponseBytes) return false;
    if (bytes[0] != 0u || bytes[1] != 0x80u) return false;
    resultCode = readBe16(bytes + 2);
    if (resultCode != 0u) return false;
    std::memcpy(&externalIpv4BE, bytes + 8, sizeof(externalIpv4BE));
    return externalIpv4BE != 0u;
}

void encodeNatPmpUdpRequest(const uint16_t internalPort,
                            const uint16_t suggestedExternal,
                            const uint32_t lifetimeSeconds,
                            uint8_t out[kNatPmpRequestBytes]) {
    std::memset(out, 0, kNatPmpRequestBytes);
    out[0] = 0u;
    out[1] = 1u;
    writeBe16(out + 4, internalPort);
    writeBe16(out + 6, lifetimeSeconds == 0u ? uint16_t{0u} : suggestedExternal);
    writeBe32(out + 8, lifetimeSeconds);
}

bool decodeNatPmpReply(const uint8_t* bytes, const size_t length,
                       NatPmpReply& out) {
    out = NatPmpReply{};
    if (bytes == nullptr || length < kNatPmpResponseBytes) return false;
    if (bytes[0] != 0u) return false;
    if (bytes[1] != 129u) return false;
    out.resultCode = readBe16(bytes + 2);
    out.internalPort = readBe16(bytes + 8);
    out.externalPort = readBe16(bytes + 10);
    out.lifetimeSeconds = readBe32(bytes + 12);
    return true;
}

std::string buildSsdpSearchForHost(const char* hostHeader,
                                   const char* searchTarget,
                                   const unsigned mx) {
    std::string out = "M-SEARCH * HTTP/1.1\r\n";
    out += "HOST: ";
    out += (hostHeader != nullptr && *hostHeader != '\0')
        ? hostHeader : kSsdpMulticast;
    out += ":1900\r\n";
    out += "MAN: \"ssdp:discover\"\r\n";
    out += "MX: ";
    appendUInt(out, mx);
    out += "\r\nST: ";
    out += (searchTarget != nullptr && *searchTarget != '\0') ? searchTarget
                                                              : "ssdp:all";
    out += "\r\n\r\n";
    return out;
}

std::string buildSsdpSearch(const char* searchTarget, const unsigned mx) {
    return buildSsdpSearchForHost(kSsdpMulticast, searchTarget, mx);
}

bool parseSsdpLocation(const std::string& response, std::string& location) {
    location.clear();
    size_t at = 0;
    for (;;) {
        const size_t found = findNoCase(response, "location:", at);
        if (found == std::string::npos) return false;
        if (found != 0 && response[found - 1] != '\n'
            && response[found - 1] != '\r') {
            at = found + 1;
            continue;
        }
        size_t valueAt = found + 9;
        while (valueAt < response.size()
               && (response[valueAt] == ' ' || response[valueAt] == '\t')) {
            ++valueAt;
        }
        size_t end = valueAt;
        while (end < response.size() && response[end] != '\r'
               && response[end] != '\n') {
            ++end;
        }
        std::string candidate = response.substr(valueAt, end - valueAt);
        if (lowerCopy(candidate).compare(0, 7, "http://") == 0
            && candidate.size() <= 512u) {
            location = candidate;
            return true;
        }
        at = end;
    }
}

bool parseHttpUrl(const std::string& url, HttpUrl& out) {
    out = HttpUrl{};
    const std::string lowered = lowerCopy(url);
    if (lowered.compare(0, 7, "http://") != 0) return false;
    const size_t hostAt = 7;
    size_t hostEnd = url.find_first_of("/", hostAt);
    std::string authority = hostEnd == std::string::npos
        ? url.substr(hostAt)
        : url.substr(hostAt, hostEnd - hostAt);
    if (authority.empty() || authority.find('@') != std::string::npos)
        return false;
    const size_t colon = authority.rfind(':');
    if (colon != std::string::npos) {
        const std::string portText = authority.substr(colon + 1);
        if (portText.empty()) return false;
        uint32_t value = 0;
        for (const char c : portText) {
            if (c < '0' || c > '9') return false;
            value = value * 10u + static_cast<uint32_t>(c - '0');
            if (value > 65535u) return false;
        }
        if (value == 0u) return false;
        out.port = static_cast<uint16_t>(value);
        authority = authority.substr(0, colon);
    }
    if (authority.empty()) return false;
    out.host = authority;
    out.path = hostEnd == std::string::npos ? "/" : url.substr(hostEnd);
    if (out.path.empty()) out.path = "/";
    return true;
}

bool resolveControlUrl(const HttpUrl& base, const std::string& controlUrl,
                       HttpUrl& out) {
    return resolveControlUrl(base, std::string{}, controlUrl, out);
}

bool resolveControlUrl(const HttpUrl& base, const std::string& urlBase,
                       const std::string& controlUrl, HttpUrl& out) {
    out = HttpUrl{};
    const std::string ctrl = unescapeBasicXml(trimAscii(controlUrl));
    if (ctrl.empty()) return false;
    if (lowerCopy(ctrl).compare(0, 7, "http://") == 0) {
        if (!parseHttpUrl(ctrl, out)) return false;
        return out.host == base.host && out.port == base.port;
    }
    if (ctrl.find("://") != std::string::npos) return false;

    HttpUrl effective = base;
    if (!urlBase.empty()) {
        HttpUrl parsedBase{};
        if (parseHttpUrl(unescapeBasicXml(trimAscii(urlBase)), parsedBase)
            && parsedBase.host == base.host && parsedBase.port == base.port) {
            effective = parsedBase;
        }
    }
    out.host = effective.host;
    out.port = effective.port;
    if (ctrl[0] == '/') {
        out.path = ctrl;
        return true;
    }
    std::string basePath = effective.path;
    const size_t query = basePath.find_first_of("?#");
    if (query != std::string::npos) basePath.resize(query);
    const size_t lastSlash = basePath.rfind('/');
    out.path = lastSlash == std::string::npos
        ? "/" + ctrl
        : basePath.substr(0, lastSlash + 1) + ctrl;
    return true;
}

bool findWanConnectionService(const std::string& xml, IgdService& out) {
    out = IgdService{};
    std::string urlBase;
    size_t urlBaseAfter = 0;
    (void)elementText(xml, "URLBase", 0, urlBase, urlBaseAfter);

    static const char* kWanted[] = {
        "urn:schemas-upnp-org:service:WANIPConnection:2",
        "urn:schemas-upnp-org:service:WANIPConnection:1",
        "urn:schemas-upnp-org:service:WANPPPConnection:1",
    };

    int bestRank = 999;
    size_t pos = 0;
    while (pos < xml.size()) {
        const size_t openAt = findNoCase(xml, "<service>", pos);
        if (openAt == std::string::npos) break;
        const size_t closeAt = findNoCase(xml, "</service>", openAt + 9);
        if (closeAt == std::string::npos) break;
        const std::string block = xml.substr(openAt + 9, closeAt - (openAt + 9));
        pos = closeAt + 10;

        std::string type;
        std::string control;
        size_t after = 0;
        if (!elementText(block, "serviceType", 0, type, after)) continue;
        if (!elementText(block, "controlURL", 0, control, after)) continue;
        if (control.empty()) continue;

        for (int rank = 0; rank < 3; ++rank) {
            if (rank < bestRank && type == kWanted[rank]) {
                bestRank = rank;
                out.serviceType = type;
                out.controlUrl = control;
                out.urlBase = urlBase;
                out.supportsAddAny = (rank == 0);
                break;
            }
        }
    }
    return bestRank < 999;
}

std::string buildAddPortMappingBody(const std::string& serviceType,
                                    const AddMapping& mapping) {
    std::string out =
        "<?xml version=\"1.0\"?>\r\n"
        "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
        "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\">"
        "<s:Body><u:AddPortMapping xmlns:u=\"";
    out += escapeXml(serviceType);
    out += "\">";
    out += "<NewRemoteHost></NewRemoteHost><NewExternalPort>";
    appendUInt(out, mapping.externalPort);
    out += "</NewExternalPort><NewProtocol>UDP</NewProtocol>"
           "<NewInternalPort>";
    appendUInt(out, mapping.internalPort);
    out += "</NewInternalPort><NewInternalClient>";
    out += escapeXml(mapping.internalClient);
    out += "</NewInternalClient><NewEnabled>1</NewEnabled>"
           "<NewPortMappingDescription>";
    out += escapeXml(mapping.description);
    out += "</NewPortMappingDescription><NewLeaseDuration>";
    appendUInt(out, mapping.leaseSeconds);
    out += "</NewLeaseDuration></u:AddPortMapping></s:Body></s:Envelope>";
    return out;
}

std::string buildAddAnyPortMappingBody(const std::string& serviceType,
                                       const AddMapping& mapping) {
    std::string out =
        "<?xml version=\"1.0\"?>\r\n"
        "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
        "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\">"
        "<s:Body><u:AddAnyPortMapping xmlns:u=\"";
    out += escapeXml(serviceType);
    out += "\">";
    out += "<NewRemoteHost></NewRemoteHost><NewExternalPort>";
    appendUInt(out, mapping.externalPort);
    out += "</NewExternalPort><NewProtocol>UDP</NewProtocol>"
           "<NewInternalPort>";
    appendUInt(out, mapping.internalPort);
    out += "</NewInternalPort><NewInternalClient>";
    out += escapeXml(mapping.internalClient);
    out += "</NewInternalClient><NewEnabled>1</NewEnabled>"
           "<NewPortMappingDescription>";
    out += escapeXml(mapping.description);
    out += "</NewPortMappingDescription><NewLeaseDuration>";
    appendUInt(out, mapping.leaseSeconds);
    out += "</NewLeaseDuration></u:AddAnyPortMapping></s:Body></s:Envelope>";
    return out;
}

std::string buildGetExternalIpBody(const std::string& serviceType) {
    std::string out =
        "<?xml version=\"1.0\"?>\r\n"
        "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
        "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\">"
        "<s:Body><u:GetExternalIPAddress xmlns:u=\"";
    out += escapeXml(serviceType);
    out += "\"></u:GetExternalIPAddress></s:Body></s:Envelope>";
    return out;
}

std::string buildDeletePortMappingBody(const std::string& serviceType,
                                       const uint16_t externalPort) {
    std::string out =
        "<?xml version=\"1.0\"?>\r\n"
        "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
        "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\">"
        "<s:Body><u:DeletePortMapping xmlns:u=\"";
    out += escapeXml(serviceType);
    out += "\">";
    out += "<NewRemoteHost></NewRemoteHost><NewExternalPort>";
    appendUInt(out, externalPort);
    out += "</NewExternalPort><NewProtocol>UDP</NewProtocol>"
           "</u:DeletePortMapping></s:Body></s:Envelope>";
    return out;
}

std::string buildSoapRequest(const HttpUrl& target,
                             const std::string& serviceType,
                             const char* action, const std::string& body) {
    std::string out = "POST ";
    out += target.path;
    out += " HTTP/1.1\r\nHOST: ";
    out += target.host;
    out += ":";
    appendUInt(out, target.port);
    out += "\r\nCONTENT-TYPE: text/xml; charset=\"utf-8\"\r\nSOAPACTION: \"";
    out += serviceType;
    out += "#";
    out += action;
    out += "\"\r\nCONNECTION: close\r\nCONTENT-LENGTH: ";
    appendUInt(out, static_cast<uint32_t>(body.size()));
    out += "\r\n\r\n";
    out += body;
    return out;
}

int parseHttpStatus(const std::string& response) {
    if (response.size() < 12) return 0;
    if (lowerCopy(response).compare(0, 5, "http/") != 0) return 0;
    const size_t space = response.find(' ');
    if (space == std::string::npos) return 0;
    int code = 0;
    size_t at = space + 1;
    size_t digits = 0;
    while (at < response.size() && response[at] >= '0' && response[at] <= '9') {
        code = code * 10 + (response[at] - '0');
        ++at;
        if (++digits > 3) return 0;
    }
    return digits == 3 ? code : 0;
}

int parseUpnpErrorCode(const std::string& response) {
    std::string value;
    size_t after = 0;
    if (!elementText(response, "errorCode", 0, value, after)) return 0;
    int code = 0;
    for (const char c : value) {
        if (c < '0' || c > '9') return 0;
        code = code * 10 + (c - '0');
        if (code > 100000) return 0;
    }
    return code;
}

bool parseReservedPortResponse(const std::string& response,
                               uint16_t& externalPort) {
    externalPort = 0;
    const int status = parseHttpStatus(response);
    if (status < 200 || status >= 300) return false;
    std::string value;
    size_t after = 0;
    if (!elementText(response, "NewReservedPort", 0, value, after)) return false;
    uint32_t port = 0;
    if (!parseUintDec(value, port) || port == 0u || port > 65535u) return false;
    externalPort = static_cast<uint16_t>(port);
    return true;
}

bool parseExternalIpResponse(const std::string& response,
                             uint32_t& externalIpv4BE) {
    externalIpv4BE = 0;
    const int status = parseHttpStatus(response);
    if (status < 200 || status >= 300) return false;
    std::string value;
    size_t after = 0;
    if (!elementText(response, "NewExternalIPAddress", 0, value, after))
        return false;
    uint32_t parsed = 0;
    if (!qnet::parseIpv4Text(value.data(), value.size(), parsed) || parsed == 0u)
        return false;
    externalIpv4BE = parsed;
    return true;
}

bool splitHttpBody(const std::string& response, std::string& body) {
    body.clear();
    size_t at = response.find("\r\n\r\n");
    size_t skip = 4;
    if (at == std::string::npos) {
        at = response.find("\n\n");
        skip = 2;
    }
    if (at == std::string::npos) return false;
    body = response.substr(at + skip);
    return true;
}

bool httpResponseComplete(const std::string& response) {
    const size_t sep = response.find("\r\n\r\n");
    if (sep == std::string::npos) return false;
    const std::string headers = response.substr(0, sep);
    const std::string body = response.substr(sep + 4);

    bool hasContentLength = false;
    uint32_t contentLength = 0;
    bool chunked = false;
    size_t pos = 0;
    while (pos < headers.size()) {
        size_t eol = headers.find('\n', pos);
        if (eol == std::string::npos) eol = headers.size();
        const std::string line = trimAscii(headers.substr(pos, eol - pos));
        pos = eol < headers.size() ? eol + 1 : headers.size();
        const std::string lower = lowerCopy(line);
        if (lower.compare(0, 15, "content-length:") == 0) {
            uint32_t parsed = 0;
            if (parseUintDec(trimAscii(line.substr(15)), parsed)) {
                hasContentLength = true;
                contentLength = parsed;
            }
        } else if (lower.compare(0, 18, "transfer-encoding:") == 0) {
            if (lower.find("chunked", 18) != std::string::npos) chunked = true;
        }
    }

    if (chunked) {
        size_t p = 0;
        while (p < body.size()) {
            const size_t eol = body.find("\r\n", p);
            if (eol == std::string::npos) return false;
            size_t chunkBytes = 0;
            if (!parseChunkSize(body.substr(p, eol - p), chunkBytes))
                return false;
            p = eol + 2;
            if (chunkBytes == 0) return p + 2 <= body.size();
            if (body.size() - p < 2 || chunkBytes > body.size() - p - 2)
                return false;
            p += chunkBytes + 2;
        }
        return false;
    }

    if (hasContentLength) return body.size() >= contentLength;
    return false;
}

}

namespace {

uint64_t nowMs() {
    return static_cast<uint64_t>(qnet::nowUs() / 1000ull);
}

constexpr size_t kMaxHttpResponseBytes = 64u * 1024u;

bool isUsableGatewayBE(uint32_t addrBE) {
    return addrBE != 0u && addrBE != htonl(INADDR_LOOPBACK);
}

bool gatewayAndLocalAddress(Endpoint& gateway, uint32_t& localIpv4BE,
                            std::string& localAddress) {
    gateway = Endpoint{};
    localIpv4BE = 0;
    localAddress.clear();

    in_addr probe{};
    probe.s_addr = htonl(0x08080808u);
    MIB_IPFORWARDROW row{};
    if (GetBestRoute(probe.s_addr, 0, &row) == NO_ERROR
        && isUsableGatewayBE(row.dwForwardNextHop)) {
        gateway.sa.sin_family = AF_INET;
        gateway.sa.sin_addr.s_addr = row.dwForwardNextHop;
        gateway.sa.sin_port = 0;
    } else {
        ULONG bytes = 0;
        (void)GetIpForwardTable(nullptr, &bytes, FALSE);
        if (bytes >= sizeof(DWORD) && bytes <= 262144u) {
            std::vector<uint8_t> tableBuf(bytes, 0);
            auto* table = reinterpret_cast<MIB_IPFORWARDTABLE*>(tableBuf.data());
            if (GetIpForwardTable(table, &bytes, FALSE) == NO_ERROR) {
                DWORD bestMetric = 0xFFFFFFFFu;
                for (DWORD i = 0; i < table->dwNumEntries; ++i) {
                    const MIB_IPFORWARDROW& entry = table->table[i];
                    if (entry.dwForwardDest == 0u && entry.dwForwardMask == 0u
                        && isUsableGatewayBE(entry.dwForwardNextHop)
                        && entry.dwForwardMetric1 < bestMetric) {
                        bestMetric = entry.dwForwardMetric1;
                        gateway.sa.sin_family = AF_INET;
                        gateway.sa.sin_addr.s_addr = entry.dwForwardNextHop;
                        gateway.sa.sin_port = 0;
                    }
                }
            }
        }
    }

    const SOCKET s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) return false;
    sockaddr_in target{};
    target.sin_family = AF_INET;
    target.sin_addr = gateway.sa.sin_addr.s_addr != 0u
        ? gateway.sa.sin_addr : probe;
    target.sin_port = htons(53);
    if (::connect(s, reinterpret_cast<const sockaddr*>(&target),
                  sizeof(target)) == 0) {
        sockaddr_in mine{};
        int length = static_cast<int>(sizeof(mine));
        if (::getsockname(s, reinterpret_cast<sockaddr*>(&mine), &length) == 0
            && mine.sin_addr.s_addr != 0) {
            localIpv4BE = mine.sin_addr.s_addr;
            char text[INET_ADDRSTRLEN]{};
            if (::inet_ntop(AF_INET, &mine.sin_addr, text, sizeof(text))
                != nullptr) {
                localAddress = text;
            }
        }
    }
    ::closesocket(s);
    return !localAddress.empty();
}

std::string httpExchange(const wire::HttpUrl& target,
                         const std::string& request,
                         const uint64_t timeoutMs = kHttpTimeoutMs) {
    Endpoint endpoint{};
    if (!Endpoint::parse(target.host, target.port, endpoint)) return {};
    const SOCKET s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return {};

    std::string response;
    u_long nonBlocking = 1;
    ::ioctlsocket(s, FIONBIO, &nonBlocking);
    const uint64_t deadline = nowMs() + timeoutMs;
    bool connected =
        ::connect(s, reinterpret_cast<const sockaddr*>(&endpoint.sa),
                  sizeof(endpoint.sa)) == 0;
    if (!connected && ::WSAGetLastError() == WSAEWOULDBLOCK) {
        fd_set writable;
        fd_set failed;
        FD_ZERO(&writable);
        FD_ZERO(&failed);
        FD_SET(s, &writable);
        FD_SET(s, &failed);
        timeval tv{};
        tv.tv_sec = static_cast<long>(timeoutMs / 1000ull);
        tv.tv_usec = static_cast<long>((timeoutMs % 1000ull) * 1000ull);
        const int sel = ::select(0, nullptr, &writable, &failed, &tv);
        if (sel == 1 && FD_ISSET(s, &writable) && !FD_ISSET(s, &failed)) {
            int soErr = 0;
            int soLen = static_cast<int>(sizeof(soErr));
            if (::getsockopt(s, SOL_SOCKET, SO_ERROR,
                             reinterpret_cast<char*>(&soErr), &soLen) == 0
                && soErr == 0) {
                connected = true;
            }
        }
    }
    if (!connected) {
        ::closesocket(s);
        return {};
    }

    size_t sent = 0;
    while (sent < request.size() && nowMs() < deadline) {
        const int wrote = ::send(s, request.data() + sent,
                                 static_cast<int>(request.size() - sent), 0);
        if (wrote > 0) {
            sent += static_cast<size_t>(wrote);
            continue;
        }
        if (wrote < 0 && ::WSAGetLastError() == WSAEWOULDBLOCK) {
            ::Sleep(5);
            continue;
        }
        ::closesocket(s);
        return {};
    }

    char buffer[4096];
    while (nowMs() < deadline && response.size() < kMaxHttpResponseBytes) {
        fd_set readable;
        FD_ZERO(&readable);
        FD_SET(s, &readable);
        timeval tv{};
        tv.tv_sec = 0;
        tv.tv_usec = 200000;
        const int ready = ::select(0, &readable, nullptr, nullptr, &tv);
        if (ready == 0) continue;
        if (ready < 0) break;
        const int got = ::recv(s, buffer, sizeof(buffer), 0);
        if (got == 0) break;
        if (got < 0) {
            if (::WSAGetLastError() == WSAEWOULDBLOCK) continue;
            break;
        }
        const size_t take = (std::min)(static_cast<size_t>(got),
                                       kMaxHttpResponseBytes - response.size());
        response.append(buffer, take);
        if (wire::httpResponseComplete(response)) break;
    }
    ::closesocket(s);
    return response;
}

// search from the router-facing interface: the default multicast interface may be a hypervisor bridge
void bindMulticastInterface(const UdpSock& socket,
                            const std::string& localAddress) {
    if (localAddress.empty()) return;
    in_addr chosen{};
    if (::inet_pton(AF_INET, localAddress.c_str(), &chosen) != 1) return;
    (void)::setsockopt(socket.raw(), IPPROTO_IP, IP_MULTICAST_IF,
                       reinterpret_cast<const char*>(&chosen), sizeof(chosen));
    const DWORD ttl = 2;
    (void)::setsockopt(socket.raw(), IPPROTO_IP, IP_MULTICAST_TTL,
                       reinterpret_cast<const char*>(&ttl), sizeof(ttl));
}

bool isCgnatOrPrivateBE(uint32_t ipv4BE) {
    return ipv4BE != 0u && (qnet::isPrivateBE(ipv4BE) || qnet::isCgnatBE(ipv4BE));
}

bool sleepStoppableMs(const std::atomic<bool>& stop, uint64_t durationMs) {
    uint64_t waited = 0;
    while (waited < durationMs) {
        if (stop.load()) return false;
        const uint64_t chunk = (std::min<uint64_t>)(100ull, durationMs - waited);
        Sleep(static_cast<DWORD>(chunk));
        waited += chunk;
    }
    return !stop.load();
}

void formatExternalIpSuffix(uint32_t ipv4BE, bool cgnat, char* out, size_t cap) {
    if (ipv4BE == 0u) {
        out[0] = '\0';
        return;
    }
    const std::string text = qnet::formatIpv4BE(ipv4BE);
    std::snprintf(out, cap, " (WAN %s%s)", text.c_str(),
                  cgnat ? ", CGNAT suspected" : "");
}

uint32_t queryNatPmpExternalIp(const Endpoint& gateway) {
    UdpSock sock;
    if (!sock.open(0)) return 0;
    Endpoint pmp = gateway;
    pmp.sa.sin_port = htons(kNatPmpPort);
    uint8_t request[wire::kNatPmpExtIpRequestBytes];
    wire::encodeNatPmpExternalIpRequest(request);
    sock.sendTo(pmp, request, sizeof(request));
    if (!sock.waitReadable(200)) return 0;
    uint8_t reply[32];
    Endpoint from{};
    const int got = sock.recvFrom(reply, sizeof(reply), from);
    if (got <= 0 || from.sa.sin_addr.s_addr != gateway.sa.sin_addr.s_addr)
        return 0;
    uint32_t extIpv4BE = 0;
    uint16_t resultCode = 0;
    return wire::decodeNatPmpExternalIpResponse(
        reply, static_cast<size_t>(got), extIpv4BE, resultCode)
        ? extIpv4BE : 0;
}

uint32_t queryUpnpExternalIp(const wire::HttpUrl& control,
                             const std::string& serviceType) {
    const std::string req = wire::buildSoapRequest(
        control, serviceType, "GetExternalIPAddress",
        wire::buildGetExternalIpBody(serviceType));
    const std::string reply = httpExchange(control, req, 800ull);
    uint32_t extIpv4BE = 0;
    return wire::parseExternalIpResponse(reply, extIpv4BE) ? extIpv4BE : 0;
}

}

FirewallState checkWindowsFirewallForCurrentExe() {
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (ntdll != nullptr && GetProcAddress(ntdll, "wine_get_version") != nullptr)
        return FirewallState::Unknown;

    HMODULE ole32 = LoadLibraryA("ole32.dll");
    HMODULE oleaut = LoadLibraryA("oleaut32.dll");
    if (ole32 == nullptr || oleaut == nullptr) {
        if (ole32) FreeLibrary(ole32);
        if (oleaut) FreeLibrary(oleaut);
        return FirewallState::Unknown;
    }

    struct ComVtblBase;
    struct ComObj { ComVtblBase* vtbl; };
    struct MiniDispParams {
        void* rgvarg;
        LONG* rgdispidNamedArgs;
        UINT cArgs;
        UINT cNamedArgs;
    };
    struct ComVtblBase {
        HRESULT(STDMETHODCALLTYPE* QueryInterface)(ComObj*, const GUID*, void**);
        ULONG(STDMETHODCALLTYPE* AddRef)(ComObj*);
        ULONG(STDMETHODCALLTYPE* Release)(ComObj*);
        HRESULT(STDMETHODCALLTYPE* GetTypeInfoCount)(ComObj*, UINT*);
        HRESULT(STDMETHODCALLTYPE* GetTypeInfo)(ComObj*, UINT, LCID, void**);
        HRESULT(STDMETHODCALLTYPE* GetIDsOfNames)(ComObj*, const GUID*, wchar_t**, UINT, LCID, LONG*);
        HRESULT(STDMETHODCALLTYPE* Invoke)(ComObj*, LONG, const GUID*, LCID, WORD, MiniDispParams*, void*, void*, UINT*);
    };
    struct MiniEnumVtbl {
        HRESULT(STDMETHODCALLTYPE* QueryInterface)(ComObj*, const GUID*, void**);
        ULONG(STDMETHODCALLTYPE* AddRef)(ComObj*);
        ULONG(STDMETHODCALLTYPE* Release)(ComObj*);
        HRESULT(STDMETHODCALLTYPE* Next)(ComObj*, ULONG, void*, ULONG*);
    };
    struct MiniVariant {
        WORD vt;
        WORD r1;
        WORD r2;
        WORD r3;
        union {
            LONG lVal;
            SHORT boolVal;
            wchar_t* bstrVal;
            ComObj* objVal;
            uint64_t raw;
            struct { void* p0; void* p1; } brecord;
        };
    };
    static constexpr WORD kVtEmpty = 0u;
    static constexpr WORD kVtI4 = 3u;
    static constexpr WORD kVtBstr = 8u;
    static constexpr WORD kVtDispatch = 9u;
    static constexpr WORD kVtBool = 11u;
    static constexpr WORD kVtUnknown = 13u;
    static constexpr WORD kDispPropGet = 2u;
    static constexpr WORD kDispMethod = 1u;
    static constexpr DWORD kClsctxInproc = 1u;
    static constexpr GUID kIidNull{};
    static constexpr GUID kIidIDispatch{0x00020400u, 0x0000u, 0x0000u, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};
    static constexpr GUID kIidIEnumVariant{0x00020404u, 0x0000u, 0x0000u, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};

    using CoInitExFn = HRESULT(WINAPI*)(void*, DWORD);
    using CoUninitFn = void(WINAPI*)();
    using CoCreateFn = HRESULT(WINAPI*)(const GUID*, void*, DWORD, const GUID*, void**);
    using CLSIDFromProgIDFn = HRESULT(WINAPI*)(const wchar_t*, GUID*);
    using SysAllocFn = wchar_t*(WINAPI*)(const wchar_t*);
    using SysFreeFn = void(WINAPI*)(wchar_t*);

    const auto coInit = reinterpret_cast<CoInitExFn>(GetProcAddress(ole32, "CoInitializeEx"));
    const auto coUninit = reinterpret_cast<CoUninitFn>(GetProcAddress(ole32, "CoUninitialize"));
    const auto coCreate = reinterpret_cast<CoCreateFn>(GetProcAddress(ole32, "CoCreateInstance"));
    const auto clsidFrom = reinterpret_cast<CLSIDFromProgIDFn>(GetProcAddress(ole32, "CLSIDFromProgID"));
    const auto sysAlloc = reinterpret_cast<SysAllocFn>(GetProcAddress(oleaut, "SysAllocString"));
    const auto sysFree = reinterpret_cast<SysFreeFn>(GetProcAddress(oleaut, "SysFreeString"));

    FirewallState out = FirewallState::Unknown;
    if (coInit && coUninit && coCreate && clsidFrom && sysAlloc && sysFree) {
        wchar_t exePath[MAX_PATH]{};
        const DWORD plen = GetModuleFileNameW(nullptr, exePath, MAX_PATH);
        if (plen > 0u && plen < MAX_PATH) {
            const HRESULT hrInit = coInit(nullptr, 0u);
            const bool needUninit = (hrInit == S_OK || hrInit == S_FALSE);
            if (SUCCEEDED(hrInit) || hrInit == static_cast<HRESULT>(0x80010106L)) {
                auto getProp = [](ComObj* disp, const wchar_t* name, MiniVariant* res) -> bool {
                    if (!disp || !disp->vtbl || !res) return false;
                    LONG id = 0;
                    wchar_t* nm = const_cast<wchar_t*>(name);
                    if (FAILED(disp->vtbl->GetIDsOfNames(disp, &kIidNull, &nm, 1u, LOCALE_USER_DEFAULT, &id)))
                        return false;
                    MiniDispParams dp{};
                    return SUCCEEDED(disp->vtbl->Invoke(disp, id, &kIidNull, LOCALE_USER_DEFAULT,
                                                        kDispPropGet, &dp, res, nullptr, nullptr));
                };
                auto call1 = [](ComObj* disp, const wchar_t* name, MiniVariant* arg0, MiniVariant* res) -> bool {
                    if (!disp || !disp->vtbl || !arg0 || !res) return false;
                    LONG id = 0;
                    wchar_t* nm = const_cast<wchar_t*>(name);
                    if (FAILED(disp->vtbl->GetIDsOfNames(disp, &kIidNull, &nm, 1u, LOCALE_USER_DEFAULT, &id)))
                        return false;
                    MiniDispParams dp{};
                    dp.rgvarg = arg0;
                    dp.cArgs = 1u;
                    return SUCCEEDED(disp->vtbl->Invoke(disp, id, &kIidNull, LOCALE_USER_DEFAULT,
                                                        kDispPropGet | kDispMethod,
                                                        &dp, res, nullptr, nullptr));
                };

                GUID clsid{};
                bool checkedPolicy2 = false;
                if (SUCCEEDED(clsidFrom(L"HNetCfg.FwPolicy2", &clsid))) {
                    ComObj* policy = nullptr;
                    if (SUCCEEDED(coCreate(&clsid, nullptr, kClsctxInproc, &kIidIDispatch,
                                           reinterpret_cast<void**>(&policy))) && policy != nullptr) {
                        checkedPolicy2 = true;
                        MiniVariant vProf{};
                        vProf.vt = kVtEmpty;
                        if (getProp(policy, L"CurrentProfileTypes", &vProf)) {
                            const long profMask = (vProf.vt == kVtI4) ? vProf.lVal : 0;
                            bool anyEnabled = false;
                            bool allDefaultAllow = true;
                            for (long pbit : {1L, 2L, 4L}) {
                                if ((profMask & pbit) == 0L) continue;
                                MiniVariant arg{}; arg.vt = kVtI4; arg.lVal = pbit;
                                MiniVariant vEn{}; vEn.vt = kVtEmpty;
                                if (call1(policy, L"FirewallEnabled", &arg, &vEn)
                                    && vEn.vt == kVtBool && vEn.boolVal != 0) {
                                    anyEnabled = true;
                                    MiniVariant vDef{}; vDef.vt = kVtEmpty;
                                    if (!call1(policy, L"DefaultInboundAction", &arg, &vDef)
                                        || vDef.vt != kVtI4 || vDef.lVal != 1L) {
                                        allDefaultAllow = false;
                                    }
                                }
                            }
                            if (!anyEnabled) {
                                out = FirewallState::Allowed;
                            } else {
                                MiniVariant vRules{}; vRules.vt = kVtEmpty;
                                if (getProp(policy, L"Rules", &vRules) && vRules.vt == kVtDispatch && vRules.objVal) {
                                    ComObj* rules = vRules.objVal;
                                    MiniVariant vNew{}; vNew.vt = kVtEmpty;
                                    if (getProp(rules, L"_NewEnum", &vNew) && vNew.vt == kVtUnknown && vNew.objVal) {
                                        ComObj* ev = nullptr;
                                        if (SUCCEEDED(vNew.objVal->vtbl->QueryInterface(
                                                vNew.objVal, &kIidIEnumVariant,
                                                reinterpret_cast<void**>(&ev))) && ev) {
                                            auto* evVtbl = reinterpret_cast<MiniEnumVtbl*>(ev->vtbl);
                                            bool sawAllow = false;
                                            bool sawBlock = false;
                                            MiniVariant item{};
                                            ULONG fetched = 0;
                                            int cap = 0;
                                            while (cap++ < 2048 && evVtbl->Next(ev, 1u, &item, &fetched) == S_OK && fetched == 1u) {
                                                if (item.vt == kVtDispatch && item.objVal) {
                                                    ComObj* r = item.objVal;
                                                    MiniVariant vApp{}; vApp.vt = kVtEmpty;
                                                    if (getProp(r, L"ApplicationName", &vApp) && vApp.vt == kVtBstr && vApp.bstrVal) {
                                                        if (lstrcmpiW(vApp.bstrVal, exePath) == 0) {
                                                            MiniVariant vEn{}, vDir{}, vAct{}, vRp{}, vProto{};
                                                            vEn.vt = vDir.vt = vAct.vt = vRp.vt = vProto.vt = kVtEmpty;
                                                            (void)getProp(r, L"Enabled", &vEn);
                                                            (void)getProp(r, L"Direction", &vDir);
                                                            (void)getProp(r, L"Action", &vAct);
                                                            (void)getProp(r, L"Profiles", &vRp);
                                                            (void)getProp(r, L"Protocol", &vProto);
                                                            const bool en = (vEn.vt == kVtBool && vEn.boolVal != 0);
                                                            const long dir = (vDir.vt == kVtI4) ? vDir.lVal : 0;
                                                            const long act = (vAct.vt == kVtI4) ? vAct.lVal : 0;
                                                            const long rp = (vRp.vt == kVtI4) ? vRp.lVal : 0x7FFFFFFF;
                                                            const long proto = (vProto.vt == kVtI4) ? vProto.lVal : 256;
                                                            const bool udpOrAny = (proto == 17L || proto == 256L);
                                                            if (en && dir == 1L && (rp & profMask) != 0 && udpOrAny) {
                                                                if (act == 0L) sawBlock = true;
                                                                else if (act == 1L) sawAllow = true;
                                                            }
                                                        }
                                                        sysFree(vApp.bstrVal);
                                                    }
                                                }
                                                if ((item.vt == kVtDispatch || item.vt == kVtUnknown) && item.objVal)
                                                    item.objVal->vtbl->Release(item.objVal);
                                                item.vt = kVtEmpty;
                                                item.raw = 0u;
                                            }
                                            ev->vtbl->Release(ev);
                                            if (sawBlock) out = FirewallState::BlockedSuspected;
                                            else if (sawAllow || allDefaultAllow) out = FirewallState::Allowed;
                                            else out = FirewallState::BlockedSuspected;
                                        }
                                        vNew.objVal->vtbl->Release(vNew.objVal);
                                    }
                                    rules->vtbl->Release(rules);
                                }
                            }
                        }
                        policy->vtbl->Release(policy);
                    }
                }
                if (!checkedPolicy2 && SUCCEEDED(clsidFrom(L"HNetCfg.FwMgr", &clsid))) {
                    ComObj* mgr = nullptr;
                    if (SUCCEEDED(coCreate(&clsid, nullptr, kClsctxInproc, &kIidIDispatch,
                                           reinterpret_cast<void**>(&mgr))) && mgr != nullptr) {
                        MiniVariant vLp{}; vLp.vt = kVtEmpty;
                        if (getProp(mgr, L"LocalPolicy", &vLp) && vLp.vt == kVtDispatch && vLp.objVal) {
                            MiniVariant vCp{}; vCp.vt = kVtEmpty;
                            if (getProp(vLp.objVal, L"CurrentProfile", &vCp) && vCp.vt == kVtDispatch && vCp.objVal) {
                                MiniVariant vEn{}; vEn.vt = kVtEmpty;
                                if (getProp(vCp.objVal, L"FirewallEnabled", &vEn) && vEn.vt == kVtBool) {
                                    if (vEn.boolVal == 0) {
                                        out = FirewallState::Allowed;
                                    } else {
                                        MiniVariant vApps{}; vApps.vt = kVtEmpty;
                                        if (getProp(vCp.objVal, L"AuthorizedApplications", &vApps)
                                            && vApps.vt == kVtDispatch && vApps.objVal) {
                                            wchar_t* b = sysAlloc(exePath);
                                            if (b) {
                                                MiniVariant arg{}; arg.vt = kVtBstr; arg.bstrVal = b;
                                                MiniVariant vApp{}; vApp.vt = kVtEmpty;
                                                if (call1(vApps.objVal, L"Item", &arg, &vApp)
                                                    && vApp.vt == kVtDispatch && vApp.objVal) {
                                                    MiniVariant vAe{}; vAe.vt = kVtEmpty;
                                                    if (getProp(vApp.objVal, L"Enabled", &vAe) && vAe.vt == kVtBool) {
                                                        out = (vAe.boolVal != 0)
                                                            ? FirewallState::Allowed
                                                            : FirewallState::BlockedSuspected;
                                                    }
                                                    vApp.objVal->vtbl->Release(vApp.objVal);
                                                } else {
                                                    out = FirewallState::BlockedSuspected;
                                                }
                                                sysFree(b);
                                            }
                                            vApps.objVal->vtbl->Release(vApps.objVal);
                                        }
                                    }
                                }
                                vCp.objVal->vtbl->Release(vCp.objVal);
                            }
                            vLp.objVal->vtbl->Release(vLp.objVal);
                        }
                        mgr->vtbl->Release(mgr);
                    }
                }
                if (needUninit) coUninit();
            }
        }
    }
    FreeLibrary(oleaut);
    FreeLibrary(ole32);
    return out;
}

struct PortMapper::Impl {
    mutable std::mutex mutex;
    MappingStatus status;
    std::thread worker;
    std::atomic<bool> stop{false};

    bool mappedByPcp = false;
    bool mappedByNatPmp = false;
    bool mappedByUpnp = false;
    uint8_t pcpNonce[12]{};
    uint32_t localIpv4BE = 0;
    wire::HttpUrl control{};
    std::string serviceType;
    uint16_t mappedExternal = 0;
    uint16_t internalPort = 0;

    void setStatus(const MappingState state, const char* method,
                   const std::string& detail, const uint16_t external,
                   const uint32_t externalIpv4BE = 0,
                   const bool cgnatSuspected = false) {
        std::lock_guard<std::mutex> lock(mutex);
        status.state = state;
        status.method = method != nullptr ? method : "";
        status.detail = detail;
        status.externalPort = external;
        status.externalIpv4BE = externalIpv4BE;
        status.cgnatSuspected = cgnatSuspected;
    }

    void setFirewall(const FirewallState fw) {
        std::lock_guard<std::mutex> lock(mutex);
        status.firewall = fw;
    }
};

PortMapper::~PortMapper() {
    release();
}

MappingStatus PortMapper::status() const {
    if (_impl == nullptr) return MappingStatus{};
    std::lock_guard<std::mutex> lock(_impl->mutex);
    return _impl->status;
}

void PortMapper::requestUdp(const uint16_t port,
                            const std::string& description,
                            const bool allowAlternateExternalPort) {
    if (port == 0) return;
    if (_impl != nullptr) return;
    _impl = new (std::nothrow) Impl();
    if (_impl == nullptr) return;
    _impl->internalPort = port;
    {
        std::lock_guard<std::mutex> lock(_impl->mutex);
        _impl->status.state = MappingState::Working;
        _impl->status.internalPort = port;
        _impl->status.detail = "asking the router to open this port";
    }

    Impl* impl = _impl;
    const std::string label = description;
    impl->worker = std::thread([impl, port, label, allowAlternateExternalPort]() {
        const FirewallState fw = checkWindowsFirewallForCurrentExe();
        impl->setFirewall(fw);

        Endpoint gateway{};
        uint32_t localIpv4BE = 0;
        std::string localAddress;
        if (!gatewayAndLocalAddress(gateway, localIpv4BE, localAddress)
            || localAddress.empty()) {
            impl->setStatus(MappingState::Unavailable, nullptr,
                            "no default gateway was found, so no router could "
                            "be asked", 0);
            return;
        }
        impl->localIpv4BE = localIpv4BE;

        if (gateway.sa.sin_addr.s_addr != 0) {
            bool nonceDegraded = false;
            if (!qnet::secureRandomBytes(impl->pcpNonce, sizeof(impl->pcpNonce),
                                         nonceDegraded)) {
                const uint64_t seed = qnet::nowUs();
                std::memcpy(impl->pcpNonce, &seed, sizeof(seed));
                const uint32_t pid = GetCurrentProcessId();
                std::memcpy(impl->pcpNonce + 8, &pid, sizeof(pid));
            }
            UdpSock sock;
            if (sock.open(0)) {
                Endpoint pcp = gateway;
                pcp.sa.sin_port = htons(kNatPmpPort);
                uint8_t request[wire::kPcpRequestBytes];
                wire::encodePcpMapRequest(localIpv4BE, port, port,
                                          kLeaseSeconds, impl->pcpNonce,
                                          request);
                for (int attempt = 0; attempt < 2 && !impl->stop.load();
                     ++attempt) {
                    sock.sendTo(pcp, request, sizeof(request));
                    if (!sock.waitReadable(250)) continue;
                    uint8_t reply[256];
                    Endpoint from{};
                    const int got = sock.recvFrom(reply, sizeof(reply), from);
                    if (got <= 0
                        || from.sa.sin_addr.s_addr != gateway.sa.sin_addr.s_addr) {
                        continue;
                    }
                    wire::PcpReply decoded{};
                    bool unsupported = false;
                    if (!wire::decodePcpMapResponse(
                            reply, static_cast<size_t>(got), impl->pcpNonce,
                            decoded, unsupported)) {
                        if (unsupported) break;
                        continue;
                    }
                    if (decoded.resultCode != 0u || decoded.externalPort == 0u)
                        break;
                    impl->mappedByPcp = true;
                    impl->mappedExternal = decoded.externalPort;
                    const uint32_t extIp = decoded.hasExternalIpv4
                        ? decoded.externalIpv4BE : 0u;
                    const bool cgnat = decoded.hasExternalIpv4
                        && isCgnatOrPrivateBE(extIp);
                    char ipSuffix[80]{};
                    formatExternalIpSuffix(extIp, cgnat, ipSuffix,
                                           sizeof(ipSuffix));
                    char text[240];
                    std::snprintf(text, sizeof(text),
                                  "the router opened UDP %u for %u seconds%s",
                                  static_cast<unsigned>(decoded.externalPort),
                                  static_cast<unsigned>(decoded.lifetimeSeconds),
                                  ipSuffix);
                    impl->setStatus(MappingState::Mapped, "PCP", text,
                                    decoded.externalPort, extIp, cgnat);
                    uint32_t lease = decoded.lifetimeSeconds;
                    while (!impl->stop.load()) {
                        if (lease == 0u) {
                            (void)sleepStoppableMs(impl->stop, 3600000ull);
                            continue;
                        }
                        const uint64_t halfLifeMs =
                            static_cast<uint64_t>(lease > 120u ? lease / 2u : 60u)
                            * 1000ull;
                        const uint64_t renewMs =
                            (std::min<uint64_t>)(kRenewIntervalMs, halfLifeMs);
                        if (!sleepStoppableMs(impl->stop, renewMs)) break;
                        sock.sendTo(pcp, request, sizeof(request));
                        if (sock.waitReadable(250)) {
                            uint8_t renewReply[256];
                            Endpoint rfrom{};
                            const int rgot = sock.recvFrom(
                                renewReply, sizeof(renewReply), rfrom);
                            if (rgot > 0
                                && rfrom.sa.sin_addr.s_addr
                                    == gateway.sa.sin_addr.s_addr) {
                                wire::PcpReply rdec{};
                                bool runsupp = false;
                                if (wire::decodePcpMapResponse(
                                        renewReply, static_cast<size_t>(rgot),
                                        impl->pcpNonce, rdec, runsupp)
                                    && rdec.resultCode == 0u) {
                                    lease = rdec.lifetimeSeconds;
                                }
                            }
                        }
                    }
                    return;
                }
            }
        }
        if (impl->stop.load()) return;

        if (gateway.sa.sin_addr.s_addr != 0) {
            UdpSock sock;
            if (sock.open(0)) {
                Endpoint pmp = gateway;
                pmp.sa.sin_port = htons(kNatPmpPort);
                uint8_t request[wire::kNatPmpRequestBytes];
                wire::encodeNatPmpUdpRequest(port, port, kLeaseSeconds,
                                             request);
                const uint64_t deadline = nowMs() + 1000ull;
                for (int attempt = 0; attempt < 3 && !impl->stop.load();
                     ++attempt) {
                    sock.sendTo(pmp, request, sizeof(request));
                    uint8_t reply[64];
                    Endpoint from{};
                    const int64_t remain = static_cast<int64_t>(deadline)
                        - static_cast<int64_t>(nowMs());
                    if (remain <= 0) break;
                    sock.waitReadable(static_cast<int>(
                        remain > 300 ? 300 : remain));
                    const int got =
                        sock.recvFrom(reply, sizeof(reply), from);
                    if (got <= 0) continue;
                    if (from.sa.sin_addr.s_addr != gateway.sa.sin_addr.s_addr)
                        continue;
                    wire::NatPmpReply decoded{};
                    if (!wire::decodeNatPmpReply(
                            reply, static_cast<size_t>(got), decoded)) {
                        continue;
                    }
                    if (decoded.resultCode != 0u) break;
                    if (decoded.externalPort == 0u) break;
                    impl->mappedByNatPmp = true;
                    impl->mappedExternal = decoded.externalPort;
                    const uint32_t extIp = queryNatPmpExternalIp(gateway);
                    const bool cgnat = isCgnatOrPrivateBE(extIp);
                    char ipSuffix[80]{};
                    formatExternalIpSuffix(extIp, cgnat, ipSuffix,
                                           sizeof(ipSuffix));
                    char text[240];
                    std::snprintf(text, sizeof(text),
                                  "the router opened UDP %u for %u seconds%s",
                                  static_cast<unsigned>(decoded.externalPort),
                                  static_cast<unsigned>(
                                      decoded.lifetimeSeconds),
                                  ipSuffix);
                    impl->setStatus(MappingState::Mapped, "NAT-PMP", text,
                                    decoded.externalPort, extIp, cgnat);
                    const uint64_t halfLifeMs =
                        static_cast<uint64_t>(decoded.lifetimeSeconds > 60u
                                                  ? decoded.lifetimeSeconds / 2u
                                                  : 30u) * 1000ull;
                    const uint64_t renewMs =
                        (std::min<uint64_t>)(kRenewIntervalMs, halfLifeMs);
                    while (sleepStoppableMs(impl->stop, renewMs)) {
                        sock.sendTo(pmp, request, sizeof(request));
                    }
                    return;
                }
            }
        }
        if (impl->stop.load()) return;

        std::vector<std::string> locations;
        {
            UdpSock sock;
            if (!sock.open(0)) {
                impl->setStatus(MappingState::Unavailable, nullptr,
                                "no local socket for router discovery", 0);
                return;
            }
            bindMulticastInterface(sock, localAddress);
            Endpoint ssdp{};
            if (!Endpoint::parse(kSsdpMulticast, kSsdpPort, ssdp)) {
                impl->setStatus(MappingState::Unavailable, nullptr,
                                "the discovery address could not be formed",
                                0);
                return;
            }
            static const char* kTargets[] = {
                "urn:schemas-upnp-org:device:InternetGatewayDevice:2",
                "urn:schemas-upnp-org:device:InternetGatewayDevice:1",
                "urn:schemas-upnp-org:service:WANIPConnection:1",
                "ssdp:all",
            };
            const std::string gwText =
                gateway.sa.sin_addr.s_addr != 0u
                    ? qnet::formatIpv4BE(gateway.sa.sin_addr.s_addr)
                    : std::string{};
            Endpoint gwSsdp = gateway;
            gwSsdp.sa.sin_port = htons(kSsdpPort);
            const uint64_t deadline = nowMs() + kDiscoveryTimeoutMs;
            for (const char* target : kTargets) {
                if (impl->stop.load()) break;
                const std::string search = wire::buildSsdpSearch(target, 2);
                sock.sendTo(ssdp, search.data(), search.size());
                if (!gwText.empty()) {
                    const std::string uni =
                        wire::buildSsdpSearchForHost(gwText.c_str(), target, 2);
                    sock.sendTo(gwSsdp, uni.data(), uni.size());
                }
            }
            while (!impl->stop.load() && locations.size() < 6u) {
                const int64_t remain = static_cast<int64_t>(deadline)
                    - static_cast<int64_t>(nowMs());
                if (remain <= 0) break;
                if (!sock.waitReadable(static_cast<int>(
                        remain > 300 ? 300 : remain))) {
                    continue;
                }
                for (;;) {
                    uint8_t buffer[2048];
                    Endpoint from{};
                    const int got = sock.recvFrom(buffer, sizeof(buffer), from);
                    if (got <= 0) break;
                    const std::string response(
                        reinterpret_cast<const char*>(buffer),
                        static_cast<size_t>(got));
                    std::string found;
                    if (!wire::parseSsdpLocation(response, found)) continue;
                    wire::HttpUrl url{};
                    if (!wire::parseHttpUrl(found, url)) continue;
                    Endpoint described{};
                    if (!Endpoint::parse(url.host, url.port, described))
                        continue;
                    if (described.sa.sin_addr.s_addr
                        != from.sa.sin_addr.s_addr) {
                        continue;
                    }
                    const bool isGateway =
                        gateway.sa.sin_addr.s_addr != 0u
                        && described.sa.sin_addr.s_addr
                            == gateway.sa.sin_addr.s_addr;
                    if (!isGateway
                        && !qnet::isPrivateBE(described.sa.sin_addr.s_addr)) {
                        continue;
                    }
                    if (std::find(locations.begin(), locations.end(), found)
                        == locations.end() && locations.size() < 6u) {
                        locations.push_back(found);
                    }
                }
                if (!locations.empty()) break;
            }
        }
        if (impl->stop.load()) return;
        if (locations.empty()) {
            impl->setStatus(MappingState::Unavailable, nullptr,
                            "no router answered UPnP discovery", 0);
            return;
        }

        int lastStatus = 0;
        int lastUpnpError = 0;
        bool sawService = false;
        for (const std::string& location : locations) {
            if (impl->stop.load()) return;
            wire::HttpUrl descriptionUrl{};
            if (!wire::parseHttpUrl(location, descriptionUrl)) continue;
            std::string get = "GET ";
            get += descriptionUrl.path;
            get += " HTTP/1.1\r\nHOST: ";
            get += descriptionUrl.host;
            get += "\r\nCONNECTION: close\r\n\r\n";
            const std::string described = httpExchange(descriptionUrl, get);
            std::string body;
            wire::IgdService service{};
            if (described.empty() || !wire::splitHttpBody(described, body)
                || !wire::findWanConnectionService(body, service)) {
                continue;
            }
            wire::HttpUrl control{};
            if (!wire::resolveControlUrl(descriptionUrl, service.urlBase,
                                         service.controlUrl, control)) {
                continue;
            }
            sawService = true;

            uint32_t lease = kLeaseSeconds;
            uint16_t externalPort = port;
            bool added = false;
            std::string renewReq;

            for (int attempt = 0; attempt < 2 && !added; ++attempt) {
                if (impl->stop.load()) return;
                wire::AddMapping mapping{};
                mapping.externalPort = externalPort;
                mapping.internalPort = port;
                mapping.internalClient = localAddress;
                mapping.description = label;
                mapping.leaseSeconds = lease;
                const std::string add = wire::buildSoapRequest(
                    control, service.serviceType, "AddPortMapping",
                    wire::buildAddPortMappingBody(service.serviceType, mapping));
                const std::string reply = httpExchange(control, add);
                const int status = wire::parseHttpStatus(reply);
                lastStatus = status;
                if (status >= 200 && status < 300) {
                    added = true;
                    renewReq = add;
                    break;
                }
                const int upnpError = wire::parseUpnpErrorCode(reply);
                lastUpnpError = upnpError;
                if (upnpError == 725 && lease != 0u) {
                    lease = 0u;
                    continue;
                }
                break;
            }

            if (!added && lastUpnpError == 718 && allowAlternateExternalPort
                && !impl->stop.load()) {
                if (service.supportsAddAny) {
                    wire::AddMapping mapping{};
                    mapping.externalPort = port;
                    mapping.internalPort = port;
                    mapping.internalClient = localAddress;
                    mapping.description = label;
                    mapping.leaseSeconds = lease;
                    const std::string anyReq = wire::buildSoapRequest(
                        control, service.serviceType, "AddAnyPortMapping",
                        wire::buildAddAnyPortMappingBody(service.serviceType,
                                                         mapping));
                    const std::string anyReply = httpExchange(control, anyReq);
                    uint16_t reserved = 0;
                    if (wire::parseReservedPortResponse(anyReply, reserved)) {
                        externalPort = reserved;
                        added = true;
                        mapping.externalPort = externalPort;
                        renewReq = wire::buildSoapRequest(
                            control, service.serviceType, "AddPortMapping",
                            wire::buildAddPortMappingBody(service.serviceType,
                                                          mapping));
                    }
                }
                for (uint16_t delta = 1;
                     !added && delta <= 4 && !impl->stop.load(); ++delta) {
                    const uint32_t cand =
                        static_cast<uint32_t>(port) + delta;
                    if (cand > 65535u) break;
                    wire::AddMapping mapping{};
                    mapping.externalPort = static_cast<uint16_t>(cand);
                    mapping.internalPort = port;
                    mapping.internalClient = localAddress;
                    mapping.description = label;
                    mapping.leaseSeconds = lease;
                    const std::string add = wire::buildSoapRequest(
                        control, service.serviceType, "AddPortMapping",
                        wire::buildAddPortMappingBody(service.serviceType,
                                                      mapping));
                    const std::string reply = httpExchange(control, add);
                    const int status = wire::parseHttpStatus(reply);
                    lastStatus = status;
                    if (status >= 200 && status < 300) {
                        externalPort = static_cast<uint16_t>(cand);
                        added = true;
                        renewReq = add;
                        break;
                    }
                    const int upnpError = wire::parseUpnpErrorCode(reply);
                    lastUpnpError = upnpError;
                    if (upnpError != 718) break;
                }
            }

            if (added) {
                const uint32_t extIp =
                    queryUpnpExternalIp(control, service.serviceType);
                const bool cgnat = isCgnatOrPrivateBE(extIp);
                impl->mappedByUpnp = true;
                impl->control = control;
                impl->serviceType = service.serviceType;
                impl->mappedExternal = externalPort;
                char ipSuffix[80]{};
                formatExternalIpSuffix(extIp, cgnat, ipSuffix,
                                       sizeof(ipSuffix));
                char text[240];
                std::snprintf(text, sizeof(text),
                              "the router opened UDP %u for this session%s",
                              static_cast<unsigned>(externalPort), ipSuffix);
                impl->setStatus(MappingState::Mapped, "UPnP", text,
                                externalPort, extIp, cgnat);
                if (lease == 0u) {
                    while (sleepStoppableMs(impl->stop, 3600000ull)) {}
                    return;
                }
                while (sleepStoppableMs(impl->stop, kRenewIntervalMs)) {
                    (void)httpExchange(control, renewReq);
                }
                return;
            }
        }

        char text[200];
        if (!sawService) {
            std::snprintf(text, sizeof(text),
                          "the router did not describe a mappable internet "
                          "connection");
        } else if (lastUpnpError == 718) {
            std::snprintf(text, sizeof(text),
                          "UDP %u is already mapped to another machine on "
                          "this network",
                          static_cast<unsigned>(port));
        } else if (lastUpnpError != 0) {
            std::snprintf(text, sizeof(text),
                          "the router refused the mapping (UPnP error %d)",
                          lastUpnpError);
        } else if (lastStatus != 0) {
            std::snprintf(text, sizeof(text),
                          "the router refused the mapping (HTTP %d)",
                          lastStatus);
        } else {
            std::snprintf(text, sizeof(text),
                          "the router did not answer the mapping request");
        }
        impl->setStatus(MappingState::Unavailable, nullptr, text, 0);
    });
}

void PortMapper::release() {
    if (_impl == nullptr) return;
    Impl* impl = _impl;
    _impl = nullptr;
    impl->stop.store(true);
    if (impl->worker.joinable()) impl->worker.join();

    if (impl->mappedByPcp && impl->internalPort != 0) {
        Endpoint gateway{};
        uint32_t localIp = impl->localIpv4BE;
        std::string ignored;
        if (gatewayAndLocalAddress(gateway, localIp, ignored)
            && gateway.sa.sin_addr.s_addr != 0) {
            UdpSock sock;
            if (sock.open(0)) {
                Endpoint pcp = gateway;
                pcp.sa.sin_port = htons(kNatPmpPort);
                uint8_t request[wire::kPcpRequestBytes];
                wire::encodePcpMapRequest(impl->localIpv4BE != 0u
                                              ? impl->localIpv4BE : localIp,
                                          impl->internalPort, 0, 0,
                                          impl->pcpNonce, request);
                sock.sendTo(pcp, request, sizeof(request));
            }
        }
    } else if (impl->mappedByUpnp && impl->mappedExternal != 0) {
        const std::string del = wire::buildSoapRequest(
            impl->control, impl->serviceType, "DeletePortMapping",
            wire::buildDeletePortMappingBody(impl->serviceType,
                                             impl->mappedExternal));
        (void)httpExchange(impl->control, del, 400ull);
    } else if (impl->mappedByNatPmp && impl->internalPort != 0) {
        Endpoint gateway{};
        uint32_t ignoredIp = 0;
        std::string ignored;
        if (gatewayAndLocalAddress(gateway, ignoredIp, ignored)
            && gateway.sa.sin_addr.s_addr != 0) {
            UdpSock sock;
            if (sock.open(0)) {
                Endpoint pmp = gateway;
                pmp.sa.sin_port = htons(kNatPmpPort);
                uint8_t request[wire::kNatPmpRequestBytes];
                wire::encodeNatPmpUdpRequest(impl->internalPort, 0, 0,
                                             request);
                sock.sendTo(pmp, request, sizeof(request));
            }
        }
    }
    delete impl;
}

}
