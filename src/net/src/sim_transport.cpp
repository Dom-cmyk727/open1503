#include <algorithm>

#include <anno/net/transport.hpp>

namespace anno::net {

SimNetwork::SimNetwork(std::uint64_t seed) : rng_state_(seed == 0 ? 1u : seed) {}

std::uint32_t SimNetwork::next_rand() {
    // xorshift64*
    std::uint64_t x = rng_state_;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    rng_state_ = x;
    return static_cast<std::uint32_t>((x * 2685821657736338717ULL) >> 32);
}

std::unique_ptr<SimTransport> SimNetwork::create_endpoint(std::uint32_t ip_host_order) {
    const std::uint32_t ip = ip_host_order != 0 ? ip_host_order : next_auto_ip_++;
    return std::make_unique<SimTransport>(*this, ip);
}

bool SimNetwork::register_endpoint(const Endpoint& ep) {
    auto& node = nodes_[ep];
    node.open = true;
    node.killed = false;
    return true;
}

void SimNetwork::unregister_endpoint(const Endpoint& ep) {
    auto it = nodes_.find(ep);
    if (it != nodes_.end()) {
        it->second.open = false;
        it->second.rx.clear();
    }
}

void SimNetwork::cut_endpoint(const Endpoint& ep, std::uint64_t until_ms) {
    auto it = nodes_.find(ep);
    if (it != nodes_.end()) {
        it->second.cut_until_ms = until_ms;
    }
}

void SimNetwork::restore_endpoint(const Endpoint& ep) {
    auto it = nodes_.find(ep);
    if (it != nodes_.end()) {
        it->second.cut_until_ms = 0;
    }
}

void SimNetwork::kill_endpoint(const Endpoint& ep) {
    auto it = nodes_.find(ep);
    if (it != nodes_.end()) {
        it->second.killed = true;
        it->second.open = false;
        it->second.rx.clear();
    }
}

bool SimNetwork::enqueue(const Endpoint& from, const Endpoint& to,
                         std::span<const std::uint8_t> data) {
    auto src = nodes_.find(from);
    if (src == nodes_.end() || !src->second.open || src->second.killed) {
        return false;
    }
    ++packets_sent_;
    if (src->second.cut_until_ms > now_ms_) {
        ++packets_dropped_;
        return true;
    }
    auto deliver_one = [&](const Endpoint& dest) {
        auto it = nodes_.find(dest);
        if (it == nodes_.end() || !it->second.open || it->second.killed) {
            return;
        }
        if (it->second.cut_until_ms > now_ms_) {
            ++packets_dropped_;
            return;
        }
        if (cond_.loss_permille > 0 && (next_rand() % 1000u) < cond_.loss_permille) {
            ++packets_dropped_;
            return;
        }
        std::uint64_t delay = cond_.base_latency_ms;
        if (cond_.jitter_ms > 0) {
            delay += next_rand() % (cond_.jitter_ms + 1u);
        }
        if (cond_.reorder_permille > 0 && (next_rand() % 1000u) < cond_.reorder_permille) {
            delay += 15 + (next_rand() % 40u);
        }
        std::vector<std::uint8_t> copy(data.begin(), data.end());
        in_flight_.push_back(InFlight{now_ms_ + delay, next_order_++, from, dest, copy});
        if (cond_.duplicate_permille > 0 && (next_rand() % 1000u) < cond_.duplicate_permille) {
            in_flight_.push_back(
                InFlight{now_ms_ + delay + 1 + (next_rand() % 10u), next_order_++, from, dest,
                         std::move(copy)});
        }
    };

    if (to.ip == 0xFFFFFFFFu) {
        for (const auto& [ep, node] : nodes_) {
            if (ep.port == to.port && ep != from) {
                deliver_one(ep);
            }
        }
    } else {
        deliver_one(to);
    }
    return true;
}

void SimNetwork::advance_to(std::uint64_t now_ms) {
    now_ms_ = now_ms;
    std::vector<InFlight> due;
    std::vector<InFlight> remaining;
    remaining.reserve(in_flight_.size());
    for (auto& pkt : in_flight_) {
        if (pkt.deliver_ms <= now_ms_) {
            due.push_back(std::move(pkt));
        } else {
            remaining.push_back(std::move(pkt));
        }
    }
    in_flight_ = std::move(remaining);
    std::sort(due.begin(), due.end(), [](const InFlight& a, const InFlight& b) {
        if (a.deliver_ms != b.deliver_ms) {
            return a.deliver_ms < b.deliver_ms;
        }
        return a.order < b.order;
    });
    for (auto& pkt : due) {
        auto it = nodes_.find(pkt.to);
        if (it != nodes_.end() && it->second.open && !it->second.killed &&
            it->second.cut_until_ms <= now_ms_) {
            it->second.rx.emplace_back(pkt.from, std::move(pkt.data));
        }
    }
}

bool SimNetwork::dequeue(const Endpoint& self, Endpoint& from, std::vector<std::uint8_t>& out) {
    auto it = nodes_.find(self);
    if (it == nodes_.end() || !it->second.open || it->second.killed || it->second.rx.empty()) {
        return false;
    }
    auto [src, bytes] = std::move(it->second.rx.front());
    it->second.rx.pop_front();
    from = src;
    out = std::move(bytes);
    return true;
}

SimTransport::SimTransport(SimNetwork& net, std::uint32_t ip_host_order)
    : net_(net), ep_{ip_host_order, 0} {}

SimTransport::~SimTransport() { close(); }

bool SimTransport::bind(std::uint16_t port, bool /*enable_broadcast*/) {
    close();
    ep_.port = port != 0 ? port : net_.next_auto_port_++;
    open_ = net_.register_endpoint(ep_);
    return open_;
}

bool SimTransport::send(const Endpoint& to, std::span<const std::uint8_t> data) {
    return open_ && net_.enqueue(ep_, to, data);
}

bool SimTransport::recv(Endpoint& from, std::vector<std::uint8_t>& out) {
    return open_ && net_.dequeue(ep_, from, out);
}

void SimTransport::close() {
    if (open_) {
        net_.unregister_endpoint(ep_);
        open_ = false;
    }
}

} // namespace anno::net
