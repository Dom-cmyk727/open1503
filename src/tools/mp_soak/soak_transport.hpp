// The soak pumps every session on one thread. As with SimNetwork, the network must
// outlive its endpoints. Only the simulated path uses the seed, WAN profile and clock.
#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <span>
#include <vector>

#include <anno/net/transport.hpp>

namespace anno::mp_soak {

class SoakNetwork {
    class LoopbackEndpoint final : public net::ITransport {
      public:
        explicit LoopbackEndpoint(SoakNetwork& network) : network_(network) {}
        ~LoopbackEndpoint() override { close(); }

        bool bind(std::uint16_t /*port*/, bool /*enable_broadcast*/) override {
            close();
            // Host and clients get ephemeral loopback ports even when MpSession::host
            // requests a fixed port and broadcast.
            if (!udp_.bind_loopback()) {
                return false;
            }
            const auto ep = udp_.local_endpoint();
            if (ep.port == 0 || ep != net::Endpoint::loopback(ep.port) ||
                !network_.live_.emplace(ep, this).second) {
                udp_.close();
                return false;
            }
            return true;
        }

        [[nodiscard]] std::uint16_t local_port() const override { return udp_.local_port(); }
        [[nodiscard]] net::Endpoint local_endpoint() const override {
            return udp_.local_endpoint();
        }
        [[nodiscard]] bool is_open() const override { return udp_.is_open(); }

        bool send(const net::Endpoint& to, std::span<const std::uint8_t> data) override {
            if (!is_open()) {
                return false;
            }
            ++network_.attempts_;
            // The registry contains only this run's live 127.0.0.1 endpoints.
            if (!network_.live_.contains(to) || !udp_.send(to, data)) {
                ++network_.dropped_;
                return false;
            }
            return true;
        }

        bool recv(net::Endpoint& from, std::vector<std::uint8_t>& out) override {
            while (udp_.recv(from, out)) {
                if (network_.live_.contains(from)) {
                    return true;
                }
            }
            return false;
        }

        void close() override {
            if (udp_.is_open()) {
                network_.live_.erase(udp_.local_endpoint());
                udp_.close();
            }
        }

      private:
        SoakNetwork& network_;
        net::UdpTransport udp_;
    };

  public:
    SoakNetwork(std::uint64_t seed, const net::SimNetConditions& conditions, bool loopback)
        : sim_(seed), loopback_(loopback) {
        sim_.set_conditions(conditions);
    }
    SoakNetwork(const SoakNetwork&) = delete;
    SoakNetwork& operator=(const SoakNetwork&) = delete;

    [[nodiscard]] std::unique_ptr<net::ITransport> create_endpoint() {
        if (loopback_) {
            return std::make_unique<LoopbackEndpoint>(*this);
        }
        return sim_.create_endpoint();
    }

    void advance_to(std::uint64_t now_ms) {
        if (!loopback_) {
            sim_.advance_to(now_ms);
        }
    }

    void kill_endpoint(const net::Endpoint& ep) {
        if (!loopback_) {
            sim_.kill_endpoint(ep);
        } else if (auto it = live_.find(ep); it != live_.end()) {
            // Close before MpSession::disconnect so it cannot send a graceful leave.
            it->second->close();
        }
    }

    // UDP reports attempted sends and locally rejected/failed sends (including sends
    // to killed endpoints). A successful send cannot establish datagram delivery.
    [[nodiscard]] std::uint64_t packets_sent() const {
        return loopback_ ? attempts_ : sim_.packets_sent();
    }
    [[nodiscard]] std::uint64_t packets_dropped() const {
        return loopback_ ? dropped_ : sim_.packets_dropped();
    }

  private:
    net::SimNetwork sim_;
    bool loopback_;
    std::map<net::Endpoint, LoopbackEndpoint*> live_;
    std::uint64_t attempts_ = 0;
    std::uint64_t dropped_ = 0;
};

} // namespace anno::mp_soak
