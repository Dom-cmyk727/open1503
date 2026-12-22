// LAN game discovery over UDP broadcast (and localhost loopback discovery for single-PC testing).
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <anno/net/protocol.hpp>
#include <anno/net/transport.hpp>

namespace anno::net {

struct LanGameListing {
    std::uint32_t session_id = 0;
    Endpoint host_endpoint;
    std::string host_name;
    std::string map_name;
    std::uint8_t current_players = 0;
    std::uint8_t max_players = 6;
    bool in_progress = false;
    bool enhanced_rules = true;
    std::uint32_t ping_ms = 0;
    std::uint64_t last_seen_ms = 0;
};

/// Advertises a hosted OPEN1503 session on the local network.
class LanAdvertiser {
  public:
    explicit LanAdvertiser(std::unique_ptr<ITransport> transport = nullptr);
    [[nodiscard]] bool start(std::uint16_t discovery_port = kDefaultDiscoveryPort);
    void stop();
    void update_info(const LanGameListing& info);
    void poll(std::uint64_t now_ms);

  private:
    std::vector<std::uint8_t> build_advertise_packet() const;

    std::unique_ptr<ITransport> transport_;
    LanGameListing info_;
    std::uint16_t discovery_port_ = kDefaultDiscoveryPort;
    std::uint64_t last_broadcast_ms_ = 0;
    bool active_ = false;
};

/// Discovers OPEN1503 sessions on the LAN and localhost.
class LanBrowser {
  public:
    explicit LanBrowser(std::unique_ptr<ITransport> transport = nullptr);
    [[nodiscard]] bool start(std::uint16_t discovery_port = kDefaultDiscoveryPort);
    void stop();
    void send_probe(std::uint64_t now_ms);
    void poll(std::uint64_t now_ms);
    void clear() {
        games_.clear();
        last_probe_ms_ = 0;
    }
    [[nodiscard]] const std::vector<LanGameListing>& games() const { return games_; }

  private:
    std::unique_ptr<ITransport> transport_;
    std::uint16_t discovery_port_ = kDefaultDiscoveryPort;
    std::uint64_t last_probe_ms_ = 0;
    std::vector<LanGameListing> games_;
    bool active_ = false;
};

} // namespace anno::net
