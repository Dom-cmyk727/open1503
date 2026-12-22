// The soak sends only gameplay commands here. Speed changes are host controls,
// counted separately in the host's per-wire execution results.
#pragma once

struct CommandAudit {
    struct Pending {
        std::uint32_t issuer;
        std::uint16_t wire;
        double when;
        bool disconnected = false;
        bool rollback = false;
        std::uint64_t prior_turn = 0;
    };
    // Host-local entry sequences and client command sequences are independent.
    // Reconnecting to the same seat obtains a new peer identity.
    using Key = std::tuple<std::uint32_t, bool, std::uint32_t>;
    struct Echo {
        std::uint64_t turn;
        Key key;
        Pending order;
    };
    std::deque<Echo> recent;
    std::uint16_t observed_epoch = 0;
    std::uint64_t expired_through = 0, rolled_back = 0, replayed = 0;
    bool history_expired = false;
    std::map<Key, Pending> pending;
    std::uint64_t matched = 0, repeated_or_unknown = 0, issuer_errors = 0;
    double max_wall_ms = 0;

    // At promotion, a lagging successor may have never seen the last few
    // bundles of the failed authority. Only this discarded suffix is eligible
    // for replay. A second echo in the retained history is still an error.
    void authority(const net::MpSession& host) {
        if (host.epoch() == observed_epoch) return;
        observed_epoch = host.epoch();
        const auto base = host.executed_turn();
        if (base < expired_through) history_expired = true;
        const auto before = rolled_back;
        while (!recent.empty() && recent.back().turn > base) {
            auto& e = recent.back();
            e.order.rollback = true;
            e.order.prior_turn = e.turn;
            std::fprintf(stderr, "[mp-soak] rollback turn=%llu peer=%u direct_host=%d seq=%u\n",
                         static_cast<unsigned long long>(e.turn), std::get<0>(e.key),
                         std::get<1>(e.key) ? 1 : 0, std::get<2>(e.key));
            if (!pending.emplace(e.key, e.order).second) ++repeated_or_unknown;
            --matched;
            ++rolled_back;
            recent.pop_back();
        }
        std::fprintf(stderr, "[mp-soak] authority epoch=%u base=%llu discarded_orders=%llu\n",
                     static_cast<unsigned>(observed_epoch), static_cast<unsigned long long>(base),
                     static_cast<unsigned long long>(rolled_back - before));
    }

    void submit(SoakPeer& p, sim::Body body, double now) {
        const auto& m = *p.mp;
        const Key key{m.local_peer_id(), m.is_host(),
                      m.is_host() ? m.next_turn_entry_seq() : m.next_local_cmd_seq()};
        const Pending order{static_cast<std::uint32_t>(m.local_seat() + 1u),
                            sim::wire_type(body), now};
        if (!p.mp->submit_command(std::move(body))) {
            ++p.refused_submissions;
            return;
        }
        ++p.cmds_submitted;
        if (!pending.emplace(key, order).second) ++repeated_or_unknown;
    }

    void observe(const net::MpSession& host, const net::AuthoritativeTurn& turn, double now) {
        while (!recent.empty() && recent.front().turn + 4096u < turn.turn) {
            expired_through = recent.front().turn;
            recent.pop_front();
        }
        for (std::size_t i = 0; i < turn.entries.size(); ++i) {
            const auto& e = turn.entries[i];
            if (std::holds_alternative<sim::SetSpeedCmd>(e.command.body)) continue;
            const auto seq = i < turn.entry_client_seqs.size() ? turn.entry_client_seqs[i] : 0u;
            const auto pid = i < turn.entry_client_peer_ids.size() ? turn.entry_client_peer_ids[i] : 0u;
            const Key key{seq ? pid : host.local_peer_id(), !seq, seq ? seq : e.seq};
            const auto it = pending.find(key);
            if (it == pending.end()) {
                if (repeated_or_unknown < 8)
                    std::fprintf(stderr, "[mp-soak] unexpected echo epoch=%u turn=%llu peer=%u seq=%u\n",
                                 static_cast<unsigned>(host.epoch()), static_cast<unsigned long long>(turn.turn),
                                 std::get<0>(key), std::get<2>(key));
                ++repeated_or_unknown;
                continue;
            }
            if (it->second.issuer != e.command.issuer.v || it->second.wire != sim::wire_type(e.command.body))
                ++issuer_errors;
            max_wall_ms = std::max(max_wall_ms, (now - it->second.when) * 1000.0);
            if (it->second.rollback) ++replayed;
            recent.push_back({turn.turn, key, it->second});
            ++matched;
            pending.erase(it);
        }
    }

    void disconnect(std::uint32_t peer) {
        for (auto& echo : recent)
            if (std::get<0>(echo.key) == peer) echo.order.disconnected = true;
        for (auto& [key, order] : pending)
            if (std::get<0>(key) == peer) order.disconnected = true;
    }

    std::size_t disconnected_pending() const {
        return static_cast<std::size_t>(std::count_if(pending.begin(), pending.end(),
            [](const auto& pair) { return pair.second.disconnected; }));
    }
};
