// Included beside SoakPeer in the soak runner's anonymous namespace.
#pragma once

// The host stops emitting turns at a cadence boundary. The network stays live:
// delayed turn bundles, verification reports and reliable controls must drain.
struct Completion {
    double start_s = 0;
    bool started = false, holding = false;
    std::uint64_t next_turn = 0, pause_ms = 0, tick = 0;
    std::uint16_t epoch = 0;
    unsigned barriers = 0;
    std::array<std::uint64_t, 2> turns{}, hashes{};
    std::string waiting = "workload";

    bool done() const { return barriers == 2; }

    void begin(double now, std::uint64_t turn, std::uint64_t cadence) {
        started = true;
        start_s = now;
        next_turn = turn + cadence;
        waiting = "waiting for all peers";
    }

    static bool same_ownership(const net::MpSession& a, const net::MpSession& b) {
        if (a.seats().size() != b.seats().size()) return false;
        for (std::size_t i = 0; i < a.seats().size(); ++i) {
            const auto& x = a.seats()[i];
            const auto& y = b.seats()[i];
            if (x.seat_index != y.seat_index || x.player_id != y.player_id ||
                x.kind != y.kind || x.colour != y.colour || x.connected != y.connected ||
                x.ai_takeover != y.ai_takeover || x.name != y.name || x.peer_id != y.peer_id)
                return false;
        }
        return true;
    }

    void pump(const std::vector<std::unique_ptr<SoakPeer>>& peers, SoakPeer* host,
              bool scheduled, std::uint64_t now_ms, std::uint64_t cadence,
              app::SimPool& pool, std::string& fault) {
        if (!host) {
            waiting = "host election";
            return;
        }
        auto& authority = *host->mp;
        const auto turn = authority.executed_turn();
        // A recovery between checkpoints invalidates the first witness. Never
        // hold pause while waiting for a future command or seat event to run.
        auto retry = [&](const std::string& why) {
            if (holding) authority.request_pause(false);
            holding = false;
            barriers = 0;
            turns = {};
            hashes = {};
            next_turn = turn + cadence;
            waiting = why;
        };
        if (scheduled) return retry("pending fault, activation, resume or reconnect");
        if (epoch && authority.epoch() != epoch) retry("authority changed");
        epoch = authority.epoch();
        std::set<std::uint8_t> seats;
        unsigned hosts = 0;
        for (const auto& ptr : peers) {
            const auto& p = *ptr;
            if (!p.active || !p.mp || !p.world || p.mp->phase() != net::SessionPhase::Playing)
                return retry("missing playing peer " + p.name);
            auto& m = *p.mp;
            if (m.is_host()) ++hosts;
            if (p.host_snap_job || !p.host_snap_reqs.empty() || p.client_snap_fut ||
                p.pending_jip_activation || m.recovery_pending())
                return retry("recovery pending on " + p.name);
            if (m.commands_pending()) return retry("commands pending on " + p.name);
            if (m.epoch() != epoch || m.host_seat() != authority.host_seat() ||
                m.speed_percent() != authority.speed_percent())
                return retry("authority or speed on " + p.name);
            const auto seat = m.local_seat();
            if (seat >= authority.seats().size() || !seats.insert(seat).second)
                return retry("invalid or duplicate seat on " + p.name);
            const auto& owner = authority.seats()[seat];
            if (owner.kind != net::SeatKind::Human || !owner.connected || owner.ai_takeover ||
                owner.name != p.name || owner.peer_id != m.local_peer_id() || !same_ownership(m, authority))
                return retry("seat ownership on " + p.name);
        }
        if (hosts != 1 || authority.local_seat() != authority.host_seat())
            return retry("expected one host");
        if (!holding) {
            waiting = "advancing to fresh verification turn " + std::to_string(next_turn);
            if (turn < next_turn || turn % cadence || authority.current_turn() != turn) return;
            holding = true;
            authority.request_pause(true);
            pause_ms = now_ms;
            return;
        }
        for (const auto& ptr : peers) {
            const auto& m = *ptr->mp;
            if (!m.is_paused() || m.executed_turn() != turn || m.current_turn() != turn) {
                waiting = "waiting for turn " + std::to_string(turn) + " on " + ptr->name;
                // A late pre-pause bundle may have restored the old pause flag.
                if (now_ms - pause_ms >= 500) {
                    authority.request_pause(true);
                    pause_ms = now_ms;
                }
                return;
            }
        }

        // Recompute every hash from the live world, independently of cached
        // comparisons or snapshot validation. Include the host exactly once.
        std::optional<std::uint64_t> expected;
        for (const auto& ptr : peers) {
            const auto pid = sim::PlayerId{static_cast<std::uint32_t>(ptr->mp->local_seat() + 1u)};
            const auto* player = ptr->world->players().find(pid);
            if (!player || (player->kind != 8 && player->kind != 11) ||
                (player->flags_a0 & 0x80000000u) ||
                ptr->world->config().host_player.v != static_cast<std::uint32_t>(authority.host_seat() + 1u)) {
                fault = "simulation authority differs from live human ownership on " + ptr->name;
                return;
            }
            ptr->world->prepare_hash(pool);
            const auto h = ptr->world->state_hash();
            if (expected && *expected != h) {
                fault = "completion hash mismatch at turn " + std::to_string(turn) + " on " + ptr->name;
                return;
            }
            expected = h;
        }
        turns[barriers] = turn;
        hashes[barriers] = *expected;
        tick = host->world->clock().tick();
        ++barriers;
        std::fprintf(stderr, "[mp-soak] barrier=%u epoch=%u turn=%llu peers=%zu hash=%016llx\n",
                     barriers, static_cast<unsigned>(epoch), static_cast<unsigned long long>(turn),
                     peers.size(), static_cast<unsigned long long>(*expected));
        if (done()) {
            waiting = "none";
        } else {
            authority.request_pause(false);
            holding = false;
            next_turn = turn + 2 * cadence;
            waiting = "resume and verify two more intervals";
        }
    }
};
