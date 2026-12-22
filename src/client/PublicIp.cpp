#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <wininet.h>

#include "PublicIp.h"
#include "../Log.h"
#include "../net/SecureRandom.h"
#include "../net/Sockets.h"
#include "../net/Stun.h"

#include <atomic>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

namespace qclient::public_ip {
namespace {

struct State {
    std::atomic<bool> started{false};
    std::atomic<bool> inFlight{false};
    std::mutex mutex;
    std::string result;
};

State& state() {
    // the worker can outlive the menu at shutdown: its mutex and string live for the whole process
    static State* const instance = new State();
    return *instance;
}

struct WinInet {
    HMODULE module = nullptr;
    HINTERNET(WINAPI* open)(LPCSTR, DWORD, LPCSTR, LPCSTR, DWORD) = nullptr;
    BOOL(WINAPI* setOption)(HINTERNET, DWORD, LPVOID, DWORD) = nullptr;
    HINTERNET(WINAPI* openUrl)(HINTERNET, LPCSTR, LPCSTR, DWORD, DWORD,
                               DWORD_PTR) = nullptr;
    BOOL(WINAPI* readFile)(HINTERNET, LPVOID, DWORD, LPDWORD) = nullptr;
    BOOL(WINAPI* closeHandle)(HINTERNET) = nullptr;
    BOOL(WINAPI* queryInfo)(HINTERNET, DWORD, LPVOID, LPDWORD,
                            LPDWORD) = nullptr;

    bool complete() const {
        return module && open && setOption && openUrl && readFile
            && closeHandle && queryInfo;
    }
};

template <typename Fn>
void bindProc(HMODULE module, const char* name, Fn& slot) {
    slot = reinterpret_cast<Fn>(::GetProcAddress(module, name));
}

const WinInet& wininet() {
    static const WinInet resolved = [] {
        WinInet found;
        found.module = ::LoadLibraryW(L"wininet.dll");
        if (!found.module) return found;
        bindProc(found.module, "InternetOpenA", found.open);
        bindProc(found.module, "InternetSetOptionA", found.setOption);
        bindProc(found.module, "InternetOpenUrlA", found.openUrl);
        bindProc(found.module, "InternetReadFile", found.readFile);
        bindProc(found.module, "InternetCloseHandle", found.closeHandle);
        bindProc(found.module, "HttpQueryInfoA", found.queryInfo);
        return found;
    }();
    return resolved;
}

std::string fetchOne(const char* urlText) {
    const WinInet& api = wininet();
    if (!api.complete()) return {};

    HINTERNET internet = api.open(
        "qoh99caster/1.0", INTERNET_OPEN_TYPE_PRECONFIG,
        nullptr, nullptr, 0);
    if (!internet) return {};

    DWORD timeoutMs = 3000;
    api.setOption(internet, INTERNET_OPTION_CONNECT_TIMEOUT,
                  &timeoutMs, sizeof(timeoutMs));
    api.setOption(internet, INTERNET_OPTION_SEND_TIMEOUT,
                  &timeoutMs, sizeof(timeoutMs));
    api.setOption(internet, INTERNET_OPTION_RECEIVE_TIMEOUT,
                  &timeoutMs, sizeof(timeoutMs));

    HINTERNET request = api.openUrl(
        internet, urlText, nullptr, 0,
        INTERNET_FLAG_RELOAD | INTERNET_FLAG_NO_CACHE_WRITE
            | INTERNET_FLAG_PRAGMA_NOCACHE
            | INTERNET_FLAG_NO_UI,
        0);
    std::string body;
    DWORD statusCode = 0;
    bool haveStatus = false;
    bool cleanEof = false;
    if (request) {
        DWORD statusBytes = sizeof(statusCode);
        haveStatus = api.queryInfo(
            request,
            HTTP_QUERY_STATUS_CODE | HTTP_QUERY_FLAG_NUMBER,
            &statusCode, &statusBytes, nullptr) != FALSE;
        char buffer[128] = {};
        while (body.size() < 256) {
            DWORD got = 0;
            if (!api.readFile(request, buffer, sizeof(buffer), &got))
                break;
            if (got == 0) {
                cleanEof = true;
                break;
            }
            body.append(buffer, got);
        }
        api.closeHandle(request);
    }
    api.closeHandle(internet);

    std::string canonical;
    const std::uint32_t effectiveStatus =
        haveStatus ? static_cast<std::uint32_t>(statusCode) : 0u;
    return normalizeHttpIpv4Response(
               effectiveStatus, cleanEof, body, canonical)
        ? canonical : std::string{};
}

std::string fetchViaStun() {
    if (!qnet::netInit()) return {};
    struct WsaGuard {
        ~WsaGuard() { qnet::netShutdown(); }
    } wsaGuard;

    qnet::UdpSock sock;
    if (!sock.open(0)) return {};

    uint8_t txId[qnet::stun::kStunTxIdBytes]{};
    bool degraded = false;
    if (!qnet::secureRandomBytes(txId, sizeof(txId), degraded)) {
        const uint64_t seed = qnet::nowUs();
        std::memcpy(txId, &seed, sizeof(seed));
        const uint32_t pid = static_cast<uint32_t>(GetCurrentProcessId());
        std::memcpy(txId + 8, &pid, sizeof(pid));
    }
    uint8_t request[qnet::stun::kStunRequestBytes]{};
    qnet::stun::buildStunBindingRequest(txId, request);

    struct Target {
        const char* host;
        uint16_t port;
    };
    static constexpr Target kServers[] = {
        { "stun.l.google.com", 19302 },
        { "stun1.l.google.com", 19302 },
        { "stun.cloudflare.com", 3478 },
        { "stun.stunprotocol.org", 3478 },
    };

    size_t sent = 0;
    for (const Target& srv : kServers) {
        qnet::ResolvedEndpoint resolved{};
        qnet::ResolveError err = qnet::ResolveError::None;
        std::string detail;
        if (!qnet::resolveEndpoint(srv.host, srv.port, 400u, resolved, err, detail))
            continue;
        if (sock.sendTo(resolved.endpoint, request, sizeof(request)))
            ++sent;
    }
    if (sent == 0) return {};

    const uint64_t deadlineUs = qnet::nowUs() + 1400000ull;
    while (qnet::nowUs() < deadlineUs) {
        const uint64_t now = qnet::nowUs();
        const uint64_t remainMs = (deadlineUs > now)
            ? ((deadlineUs - now) / 1000ull)
            : 0ull;
        if (!sock.waitReadable(static_cast<int>(remainMs > 150ull ? 150ull : remainMs)))
            continue;
        uint8_t buf[512]{};
        qnet::Endpoint from{};
        const int n = sock.recvFrom(buf, sizeof(buf), from);
        if (n < static_cast<int>(qnet::stun::kStunRequestBytes)) continue;
        qnet::stun::StunBindingResult parsed{};
        if (qnet::stun::parseStunBindingResponse(
                buf, static_cast<size_t>(n), txId, parsed)) {
            return qnet::formatIpv4BE(parsed.ipv4BE);
        }
    }
    return {};
}

}

bool advisoryOnly() {
    return true;
}

bool httpBackendAvailable() { return wininet().complete(); }

const char* httpBackendStatus() {
    const WinInet& api = wininet();
    if (!api.module) return "wininet.dll not present (advisory lookup disabled)";
    if (!api.complete())
        return "wininet.dll is missing required entry points "
               "(advisory lookup disabled)";
    return "wininet.dll loaded dynamically";
}

bool normalizeIpv4(const std::string& text, std::string& canonical) {
    const std::size_t first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return false;
    const std::size_t last = text.find_last_not_of(" \t\r\n");
    const std::string trimmed = text.substr(first, last - first + 1);

    IN_ADDR address{};
    if (InetPtonA(AF_INET, trimmed.c_str(), &address) != 1) return false;
    char out[INET_ADDRSTRLEN] = {};
    if (!InetNtopA(AF_INET, &address, out, sizeof(out))) return false;
    canonical = out;
    return true;
}

bool normalizeHttpIpv4Response(std::uint32_t statusCode, bool cleanEof,
                               const std::string& body,
                               std::string& canonical) {
    if (!cleanEof || statusCode < 200u || statusCode >= 300u)
        return false;
    return normalizeIpv4(body, canonical);
}

namespace {

void beginLookup(bool refreshExisting) {
    State& shared = state();
    if (!refreshExisting && shared.started.exchange(true)) return;
    shared.started.store(true);
    bool expected = false;
    if (!shared.inFlight.compare_exchange_strong(expected, true)) return;
    {
        std::lock_guard<std::mutex> lock(shared.mutex);
        shared.result.clear();
    }

    char overrideText[64] = {};
    const DWORD overrideLength = GetEnvironmentVariableA(
        "QOH99_PUBLIC_IP_OVERRIDE", overrideText,
        static_cast<DWORD>(sizeof(overrideText)));
    std::string canonicalOverride;
    if (overrideLength > 0 && overrideLength < sizeof(overrideText)
        && normalizeIpv4(overrideText, canonicalOverride)) {
        std::lock_guard<std::mutex> lock(shared.mutex);
        shared.result = canonicalOverride;
        shared.inFlight.store(false);
        QLOG("[public-ip] using validated environment override %s",
             canonicalOverride.c_str());
        return;
    }

    try {
        std::thread([&shared]() {
            // direct udp stun bypasses http proxies and works under wine without wininet tls
            std::string found = fetchViaStun();
            if (found.empty() && httpBackendAvailable()) {
                found = fetchOne("https://api.ipify.org/");
                if (found.empty())
                    found = fetchOne("https://ipv4.icanhazip.com/");
            }
            {
                std::lock_guard<std::mutex> lock(shared.mutex);
                shared.result = found.empty() ? "n/a" : found;
            }
            shared.inFlight.store(false);
            // detached worker: do not touch function-static logging here, it may already be destroyed at shutdown
        }).detach();
    } catch (...) {
        std::lock_guard<std::mutex> lock(shared.mutex);
        shared.result = "n/a";
        shared.inFlight.store(false);
        QLOG("[public-ip] could not start discovery worker");
    }
}

}

void start() {
    beginLookup(false);
}

void refresh() {
    beginLookup(true);
}

bool pending() {
    return state().inFlight.load();
}

std::string value() {
    State& shared = state();
    std::lock_guard<std::mutex> lock(shared.mutex);
    return shared.result;
}

}
