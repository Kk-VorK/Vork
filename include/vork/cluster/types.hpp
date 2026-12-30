#pragma once

// Shared cluster configuration, logical clock and status types.

#include "../net/secure_channel.hpp"

#include <array>
#include <chrono>
#include <compare>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace vork::cluster {

enum class PeerState : std::uint8_t {
    Alive = 0,
    Suspect = 1,
    Dead = 2
};

[[nodiscard]] inline const char* peerStateName(PeerState state) noexcept {
    switch (state) {
        case PeerState::Alive: return "ALIVE";
        case PeerState::Suspect: return "SUSPECT";
        case PeerState::Dead: return "DEAD";
    }
    return "DEAD";
}

struct PeerAddress {
    std::string host;
    std::uint16_t port{0};

    [[nodiscard]] std::string toString() const {
        return host + ":" + std::to_string(port);
    }

    [[nodiscard]] bool operator==(const PeerAddress& other) const = default;
};

// Parses "host:port" (IPv4 or hostname, bracketed IPv6 is tolerated by
// stripping brackets). Port 0 is accepted only when allow_zero_port is true.
[[nodiscard]] bool parseAddress(std::string_view text,
                                PeerAddress& out,
                                bool allow_zero_port = false) noexcept;

struct ClusterConfig {
    bool enabled{false};
    std::string node_id;
    std::string bind_host{"0.0.0.0"};
    std::uint16_t bind_port{7946};
    std::string advertise_host;
    std::uint16_t advertise_port{0};
    std::vector<PeerAddress> seeds;
    net::ClusterKey cluster_key{};
    bool key_configured{false};
    std::chrono::milliseconds heartbeat_interval{200};
    std::chrono::milliseconds suspect_timeout{1000};
    std::chrono::milliseconds dead_timeout{2500};
    std::size_t max_peer_queue{1024};

    // Reads VORK_CLUSTER_ENABLED, VORK_NODE_ID, VORK_CLUSTER_BIND,
    // VORK_CLUSTER_ADVERTISE, VORK_CLUSTER_SEEDS and VORK_CLUSTER_KEY (plus
    // optional VORK_CLUSTER_HEARTBEAT_MS / SUSPECT_MS / DEAD_MS /
    // QUEUE_MAX). Returns false with a diagnostic on invalid configuration.
    [[nodiscard]] static bool fromEnvironment(ClusterConfig& out,
                                              std::string* error = nullptr);
};

// Hybrid logical clock timestamp with deterministic node-id tie break.
struct HlcTimestamp {
    std::uint64_t physical_ns{0};
    std::uint32_t logical{0};
    std::string node_id;

    [[nodiscard]] auto operator<=>(const HlcTimestamp& other) const = default;
    [[nodiscard]] bool operator==(const HlcTimestamp& other) const = default;
};

class HlcClock {
public:
    explicit HlcClock(std::string node_id);

    [[nodiscard]] HlcTimestamp now();
    // Advances the local clock past a remote timestamp and returns the
    // clock's current physical/logical pair (keeping the local node id).
    [[nodiscard]] HlcTimestamp observe(const HlcTimestamp& remote);

private:
    std::mutex mtx_;
    std::string node_id_;
    std::uint64_t last_physical_ns_{0};
    std::uint32_t last_logical_{0};
};

struct ClusterPeerInfo {
    std::string node_id;
    std::string address;
    PeerState state{PeerState::Dead};
    std::uint64_t incarnation{0};
    std::int64_t last_seen_ms_ago{0};
};

struct ClusterStatusInfo {
    bool enabled{false};
    std::string node_id;
    std::string bind_address;
    std::string advertise_address;
    std::uint64_t heartbeat_ms{0};
    std::uint64_t suspect_timeout_ms{0};
    std::uint64_t dead_timeout_ms{0};
    std::uint64_t alive_peers{0};
    std::uint64_t suspect_peers{0};
    std::uint64_t dead_peers{0};
    std::uint64_t queued_messages{0};
    std::uint64_t dropped_messages{0};
    std::uint64_t applied_mutations{0};
    std::uint64_t ignored_mutations{0};
    std::vector<ClusterPeerInfo> peers;
};

} // namespace vork::cluster
