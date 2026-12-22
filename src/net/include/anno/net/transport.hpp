// Transport abstraction for OPEN1503 multiplayer: real Winsock2 UDP and deterministic
// in-memory chaos network simulator (latency, jitter, packet loss, cuts, host kills).
#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace anno::net {

struct Endpoint {
    std::uint32_t ip = 0; // IPv4 address in host byte order (e.g. 0x7F000001 = 127.0.0.1)
    std::uint16_t port = 0;

    [[nodiscard]] static constexpr Endpoint loopback(std::uint16_t p) {
        return Endpoint{0x7F000001u, p};
    }
    [[nodiscard]] static constexpr Endpoint broadcast(std::uint16_t p) {
        return Endpoint{0xFFFFFFFFu, p};
    }
    [[nodiscard]] static std::optional<Endpoint> parse(std::string_view text,
                                                       std::uint16_t default_port = 15030);
    [[nodiscard]] std::string to_string() const;
    [[nodiscard]] std::string ip_string() const;

    friend auto operator<=>(const Endpoint&, const Endpoint&) = default;
};

class ITransport {
  public:
    virtual ~ITransport() = default;
    [[nodiscard]] virtual bool bind(std::uint16_t port, bool enable_broadcast = true) = 0;
    [[nodiscard]] virtual std::uint16_t local_port() const = 0;
    [[nodiscard]] virtual Endpoint local_endpoint() const = 0;
    virtual bool send(const Endpoint& to, std::span<const std::uint8_t> data) = 0;
    virtual bool recv(Endpoint& from, std::vector<std::uint8_t>& out) = 0;
    virtual void close() = 0;
    [[nodiscard]] virtual bool is_open() const = 0;
};

/// Real non-blocking Windows Winsock2 IPv4 UDP transport.
class UdpTransport final : public ITransport {
  public:
    UdpTransport();
    ~UdpTransport() override;
    UdpTransport(const UdpTransport&) = delete;
    UdpTransport& operator=(const UdpTransport&) = delete;

    [[nodiscard]] bool bind(std::uint16_t port, bool enable_broadcast = true) override;
    /// Bind only to 127.0.0.1 with broadcast disabled. Port zero requests an ephemeral port.
    [[nodiscard]] bool bind_loopback(std::uint16_t port = 0);
    [[nodiscard]] std::uint16_t local_port() const override { return port_; }
    [[nodiscard]] Endpoint local_endpoint() const override { return Endpoint::loopback(port_); }
    bool send(const Endpoint& to, std::span<const std::uint8_t> data) override;
    bool recv(Endpoint& from, std::vector<std::uint8_t>& out) override;
    void close() override;
    [[nodiscard]] bool is_open() const override;

    /// Best-effort local LAN IPv4 addresses for display in the multiplayer menu/lobby.
    [[nodiscard]] static std::vector<std::string> local_ipv4_addresses();

    /// RFC 5389 STUN Binding Request builder (20 bytes) and response parser for discovering
    /// the host's public IPv4:port over the exact game UDP socket (zero dependencies).
    [[nodiscard]] static std::vector<std::uint8_t>
    build_stun_binding_request(const std::array<std::uint8_t, 12>& txid);
    [[nodiscard]] static std::optional<Endpoint>
    parse_stun_binding_response(std::span<const std::uint8_t> packet,
                                const std::array<std::uint8_t, 12>& txid);

  private:
    [[nodiscard]] bool bind_address(Endpoint local, bool enable_broadcast);
    std::uintptr_t sock_ = ~std::uintptr_t{0};
    std::uint16_t port_ = 0;
};

/// Deterministic in-memory packet-switched network for chaos/stress testing without sockets.
struct SimNetConditions {
    std::uint32_t base_latency_ms = 0;
    std::uint32_t jitter_ms = 0;
    std::uint32_t loss_permille = 0;      // 0..1000 (e.g. 20 = 2.0% loss)
    std::uint32_t duplicate_permille = 0; // 0..1000
    std::uint32_t reorder_permille = 0;   // 0..1000 (adds extra delay)
};

class SimTransport;

class SimNetwork {
  public:
    explicit SimNetwork(std::uint64_t seed = 0x1503CAFEu);

    std::unique_ptr<SimTransport> create_endpoint(std::uint32_t ip_host_order = 0);

    void set_conditions(const SimNetConditions& cond) { cond_ = cond; }
    [[nodiscard]] const SimNetConditions& conditions() const { return cond_; }

    /// Advances simulated network clock to `now_ms`, delivering due packets.
    void advance_to(std::uint64_t now_ms);
    [[nodiscard]] std::uint64_t now_ms() const { return now_ms_; }

    /// Cuts traffic to/from `ep` until `until_ms` (simulates temporary disconnect / outage).
    void cut_endpoint(const Endpoint& ep, std::uint64_t until_ms);
    void restore_endpoint(const Endpoint& ep);
    void kill_endpoint(const Endpoint& ep);

    [[nodiscard]] std::uint64_t packets_sent() const { return packets_sent_; }
    [[nodiscard]] std::uint64_t packets_dropped() const { return packets_dropped_; }

  private:
    friend class SimTransport;
    struct InFlight {
        std::uint64_t deliver_ms = 0;
        std::uint64_t order = 0;
        Endpoint from;
        Endpoint to;
        std::vector<std::uint8_t> data;
    };
    struct NodeInbox {
        std::deque<std::pair<Endpoint, std::vector<std::uint8_t>>> rx;
        bool open = false;
        bool killed = false;
        std::uint64_t cut_until_ms = 0;
    };

    std::uint32_t next_rand();
    bool register_endpoint(const Endpoint& ep);
    void unregister_endpoint(const Endpoint& ep);
    bool enqueue(const Endpoint& from, const Endpoint& to, std::span<const std::uint8_t> data);
    bool dequeue(const Endpoint& self, Endpoint& from, std::vector<std::uint8_t>& out);

    std::uint64_t rng_state_ = 1;
    std::uint64_t now_ms_ = 0;
    std::uint64_t next_order_ = 0;
    std::uint32_t next_auto_ip_ = 0x0A000001u; // 10.0.0.1+
    std::uint16_t next_auto_port_ = 20000;
    SimNetConditions cond_{};
    std::map<Endpoint, NodeInbox> nodes_;
    std::vector<InFlight> in_flight_;
    std::uint64_t packets_sent_ = 0;
    std::uint64_t packets_dropped_ = 0;
};

class SimTransport final : public ITransport {
  public:
    SimTransport(SimNetwork& net, std::uint32_t ip_host_order);
    ~SimTransport() override;

    [[nodiscard]] bool bind(std::uint16_t port, bool enable_broadcast = true) override;
    [[nodiscard]] std::uint16_t local_port() const override { return ep_.port; }
    [[nodiscard]] Endpoint local_endpoint() const override { return ep_; }
    bool send(const Endpoint& to, std::span<const std::uint8_t> data) override;
    bool recv(Endpoint& from, std::vector<std::uint8_t>& out) override;
    void close() override;
    [[nodiscard]] bool is_open() const override { return open_; }

  private:
    SimNetwork& net_;
    Endpoint ep_;
    bool open_ = false;
};

} // namespace anno::net
