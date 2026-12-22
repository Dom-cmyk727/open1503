#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <atomic>
#include <charconv>
#include <cstdio>
#include <cstring>

#include <anno/net/transport.hpp>

namespace anno::net {

namespace {

#ifdef _WIN32
using NativeSocket = SOCKET;
using SockLen = int;
constexpr NativeSocket kInvalidSocket = INVALID_SOCKET;
constexpr int kSocketError = SOCKET_ERROR;
// SIO_UDP_CONNRESET disables Windows ICMP Port Unreachable errors poisoning recvfrom() on UDP.
constexpr DWORD kSioUdpConnReset = 0x9800000Cu;

void close_native_socket(NativeSocket s) { ::closesocket(s); }

class WinsockGuard {
  public:
    static void ensure_initialized() {
        static WinsockGuard instance;
        (void)instance;
    }

  private:
    WinsockGuard() {
        WSADATA wsa{};
        (void)WSAStartup(MAKEWORD(2, 2), &wsa);
    }
    ~WinsockGuard() { WSACleanup(); }
};
#else
using NativeSocket = int;
using SockLen = socklen_t;
constexpr NativeSocket kInvalidSocket = -1;
constexpr int kSocketError = -1;

void close_native_socket(NativeSocket s) { ::close(s); }

class WinsockGuard {
  public:
    static void ensure_initialized() {}
};
#endif

} // namespace

std::optional<Endpoint> Endpoint::parse(std::string_view text, std::uint16_t default_port) {
    if (text.empty()) {
        return std::nullopt;
    }
    std::string_view host = text;
    std::uint16_t port = default_port;
    if (const std::size_t colon = text.rfind(':'); colon != std::string_view::npos) {
        host = text.substr(0, colon);
        const std::string_view port_str = text.substr(colon + 1);
        std::uint32_t parsed_port = 0;
        const auto [ptr, ec] =
            std::from_chars(port_str.data(), port_str.data() + port_str.size(), parsed_port);
        if (ec != std::errc{} || ptr != port_str.data() + port_str.size() || parsed_port > 65535) {
            return std::nullopt;
        }
        port = static_cast<std::uint16_t>(parsed_port);
    }
    if (host == "localhost") {
        return Endpoint::loopback(port);
    }
    std::string host_z(host);
    in_addr addr{};
    if (inet_pton(AF_INET, host_z.c_str(), &addr) == 1) {
        return Endpoint{ntohl(addr.s_addr), port};
    }
    // Resolve IPv4 hostnames / DDNS / VPN MagicDNS names via getaddrinfo.
    WinsockGuard::ensure_initialized();
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    addrinfo* res = nullptr;
    if (::getaddrinfo(host_z.c_str(), nullptr, &hints, &res) == 0 && res != nullptr) {
        std::optional<Endpoint> found;
        for (addrinfo* p = res; p != nullptr; p = p->ai_next) {
            if (p->ai_family == AF_INET && p->ai_addr != nullptr) {
                const auto* sin = reinterpret_cast<const sockaddr_in*>(p->ai_addr);
                found = Endpoint{ntohl(sin->sin_addr.s_addr), port};
                break;
            }
        }
        ::freeaddrinfo(res);
        if (found) {
            return found;
        }
    }
    return std::nullopt;
}

std::string Endpoint::ip_string() const {
    char buf[32];
    std::snprintf(buf, sizeof buf, "%u.%u.%u.%u", (ip >> 24) & 0xFFu, (ip >> 16) & 0xFFu,
                  (ip >> 8) & 0xFFu, ip & 0xFFu);
    return buf;
}

std::string Endpoint::to_string() const {
    char buf[48];
    std::snprintf(buf, sizeof buf, "%u.%u.%u.%u:%u", (ip >> 24) & 0xFFu, (ip >> 16) & 0xFFu,
                  (ip >> 8) & 0xFFu, ip & 0xFFu, static_cast<unsigned>(port));
    return buf;
}

UdpTransport::UdpTransport() { WinsockGuard::ensure_initialized(); }

UdpTransport::~UdpTransport() { close(); }

bool UdpTransport::bind(std::uint16_t port, bool enable_broadcast) {
    return bind_address(Endpoint{INADDR_ANY, port}, enable_broadcast);
}

bool UdpTransport::bind_loopback(std::uint16_t port) {
    return bind_address(Endpoint::loopback(port), false);
}

bool UdpTransport::bind_address(Endpoint local, bool enable_broadcast) {
    close();
    NativeSocket s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == kInvalidSocket) {
        return false;
    }
    int reuse = 1;
    (void)::setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse),
                       sizeof reuse);
    // 4 MiB send/receive buffers prevent Windows default 64 KB UDP drops under 7-peer fanout
    // and multi-megabyte snapshot bursts.
    int sock_buf = 4 * 1024 * 1024;
    (void)::setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&sock_buf),
                       sizeof sock_buf);
    (void)::setsockopt(s, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&sock_buf),
                       sizeof sock_buf);
    if (enable_broadcast) {
        int bcast = 1;
        (void)::setsockopt(s, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&bcast),
                           sizeof bcast);
    }
#ifdef _WIN32
    BOOL new_behavior = FALSE;
    DWORD bytes_returned = 0;
    (void)::WSAIoctl(s, kSioUdpConnReset, &new_behavior, sizeof new_behavior, nullptr, 0,
                     &bytes_returned, nullptr, nullptr);

    u_long non_blocking = 1;
    if (::ioctlsocket(s, FIONBIO, &non_blocking) != 0) {
        close_native_socket(s);
        return false;
    }
#else
    const int flags = ::fcntl(s, F_GETFL, 0);
    if (flags < 0 || ::fcntl(s, F_SETFL, flags | O_NONBLOCK) != 0) {
        close_native_socket(s);
        return false;
    }
#endif

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(local.ip);
    addr.sin_port = htons(local.port);
    if (::bind(s, reinterpret_cast<const sockaddr*>(&addr), sizeof addr) == kSocketError) {
        close_native_socket(s);
        return false;
    }

    SockLen namelen = sizeof addr;
    if (::getsockname(s, reinterpret_cast<sockaddr*>(&addr), &namelen) == 0) {
        port_ = ntohs(addr.sin_port);
    } else {
        port_ = local.port;
    }
    sock_ = static_cast<std::uintptr_t>(s);
    return true;
}

bool UdpTransport::send(const Endpoint& to, std::span<const std::uint8_t> data) {
    if (!is_open() || data.empty()) {
        return false;
    }
    sockaddr_in dst{};
    dst.sin_family = AF_INET;
    dst.sin_addr.s_addr = htonl(to.ip);
    dst.sin_port = htons(to.port);
#ifdef _WIN32
    const int sent = ::sendto(static_cast<NativeSocket>(sock_),
                              reinterpret_cast<const char*>(data.data()),
                              static_cast<int>(data.size()), 0,
                              reinterpret_cast<const sockaddr*>(&dst), sizeof dst);
    return sent == static_cast<int>(data.size());
#else
    const ssize_t sent = ::sendto(static_cast<NativeSocket>(sock_), data.data(), data.size(), 0,
                                  reinterpret_cast<const sockaddr*>(&dst), sizeof dst);
    return sent == static_cast<ssize_t>(data.size());
#endif
}

bool UdpTransport::recv(Endpoint& from, std::vector<std::uint8_t>& out) {
    if (!is_open()) {
        return false;
    }
    std::uint8_t buf[2048];
    sockaddr_in src{};
    SockLen srclen = sizeof src;
#ifdef _WIN32
    const int n = ::recvfrom(static_cast<NativeSocket>(sock_), reinterpret_cast<char*>(buf),
                             static_cast<int>(sizeof buf), 0,
                             reinterpret_cast<sockaddr*>(&src), &srclen);
#else
    const ssize_t n = ::recvfrom(static_cast<NativeSocket>(sock_), buf, sizeof buf, 0,
                                 reinterpret_cast<sockaddr*>(&src), &srclen);
#endif
    if (n <= 0) {
        return false;
    }
    from.ip = ntohl(src.sin_addr.s_addr);
    from.port = ntohs(src.sin_port);
    out.assign(buf, buf + n);
    return true;
}

void UdpTransport::close() {
    if (is_open()) {
        close_native_socket(static_cast<NativeSocket>(sock_));
        sock_ = ~std::uintptr_t{0};
        port_ = 0;
    }
}

bool UdpTransport::is_open() const { return sock_ != ~std::uintptr_t{0}; }

std::vector<std::string> UdpTransport::local_ipv4_addresses() {
    WinsockGuard::ensure_initialized();
    std::vector<std::string> out;
    char host[256]{};
    if (::gethostname(host, sizeof host) == 0) {
        addrinfo hints{};
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_DGRAM;
        addrinfo* res = nullptr;
        if (::getaddrinfo(host, nullptr, &hints, &res) == 0 && res != nullptr) {
            for (addrinfo* p = res; p != nullptr; p = p->ai_next) {
                if (p->ai_family == AF_INET) {
                    const auto* sin = reinterpret_cast<const sockaddr_in*>(p->ai_addr);
                    const Endpoint ep{ntohl(sin->sin_addr.s_addr), 0};
                    if (ep.ip != 0x7F000001u) {
                        out.push_back(ep.ip_string());
                    }
                }
            }
            ::freeaddrinfo(res);
        }
    }
    if (out.empty()) {
        out.push_back("127.0.0.1");
    }
    return out;
}

std::vector<std::uint8_t>
UdpTransport::build_stun_binding_request(const std::array<std::uint8_t, 12>& txid) {
    // RFC 5389: Binding Request (0x0001), len=0, magic cookie 0x2112A442, 96-bit transaction ID
    std::vector<std::uint8_t> req(20u, 0u);
    req[0] = 0x00u;
    req[1] = 0x01u;
    req[2] = 0x00u;
    req[3] = 0x00u;
    req[4] = 0x21u;
    req[5] = 0x12u;
    req[6] = 0xA4u;
    req[7] = 0x42u;
    std::memcpy(req.data() + 8, txid.data(), 12u);
    return req;
}

std::optional<Endpoint>
UdpTransport::parse_stun_binding_response(std::span<const std::uint8_t> pkt,
                                          const std::array<std::uint8_t, 12>& txid) {
    if (pkt.size() < 20u) {
        return std::nullopt;
    }
    // Binding Success Response (0x0101) + RFC 5389 magic cookie + matching txid
    if (pkt[0] != 0x01u || pkt[1] != 0x01u || pkt[4] != 0x21u || pkt[5] != 0x12u ||
        pkt[6] != 0xA4u || pkt[7] != 0x42u) {
        return std::nullopt;
    }
    if (std::memcmp(pkt.data() + 8, txid.data(), 12u) != 0) {
        return std::nullopt;
    }
    const std::uint16_t msg_len =
        static_cast<std::uint16_t>((static_cast<std::uint16_t>(pkt[2]) << 8) | pkt[3]);
    if (20u + msg_len > pkt.size()) {
        return std::nullopt;
    }
    std::size_t off = 20u;
    const std::size_t end = 20u + msg_len;
    std::optional<Endpoint> mapped_fallback;
    while (off + 4u <= end) {
        const std::uint16_t attr_type =
            static_cast<std::uint16_t>((static_cast<std::uint16_t>(pkt[off]) << 8) | pkt[off + 1]);
        const std::uint16_t attr_len = static_cast<std::uint16_t>(
            (static_cast<std::uint16_t>(pkt[off + 2]) << 8) | pkt[off + 3]);
        off += 4u;
        if (off + attr_len > end) {
            break;
        }
        if ((attr_type == 0x0020u || attr_type == 0x0001u) && attr_len >= 8u &&
            pkt[off + 1] == 0x01u) { // IPv4 family
            std::uint16_t port = static_cast<std::uint16_t>(
                (static_cast<std::uint16_t>(pkt[off + 2]) << 8) | pkt[off + 3]);
            std::uint32_t ip = (static_cast<std::uint32_t>(pkt[off + 4]) << 24) |
                               (static_cast<std::uint32_t>(pkt[off + 5]) << 16) |
                               (static_cast<std::uint32_t>(pkt[off + 6]) << 8) |
                               static_cast<std::uint32_t>(pkt[off + 7]);
            if (attr_type == 0x0020u) { // XOR-MAPPED-ADDRESS
                port ^= 0x2112u;
                ip ^= 0x2112A442u;
                return Endpoint{ip, port};
            }
            mapped_fallback = Endpoint{ip, port};
        }
        off += (attr_len + 3u) & ~std::size_t{3u};
    }
    return mapped_fallback;
}

} // namespace anno::net
