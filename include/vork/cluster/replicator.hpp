#pragma once

// Deterministic last-writer-wins replication over logical-clock versions.
// Local mutations are recorded and queued asynchronously to alive peers;
// remote mutations are applied only when their version wins and are forwarded
// once to other peers (versions suppress echo loops).

#include "types.hpp"
#include "../db/vordb.hpp"

#include <cstdint>
#include <functional>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace vork::cluster {

enum class ReplicaOp : std::uint8_t {
    Put = 1,
    Erase = 2
};

struct ReplicaMutation {
    ReplicaOp op{ReplicaOp::Put};
    std::string vault;
    std::string table;
    std::string key;
    VorCell value{std::string{}};
    HlcTimestamp version;
};

struct ReplicationStats {
    std::uint64_t applied{0};
    std::uint64_t ignored{0};
    std::uint64_t sent{0};
};

class Replicator {
public:
    using ApplyFn = std::function<bool(const ReplicaMutation&)>;
    using AlivePeersFn = std::function<std::vector<std::string>()>;
    using SendFn = std::function<bool(std::string_view, std::span<const std::uint8_t>)>;

    Replicator(std::string node_id, ApplyFn apply, AlivePeersFn alive_peers, SendFn send);
    ~Replicator();

    Replicator(const Replicator&) = delete;
    Replicator& operator=(const Replicator&) = delete;

    void recordLocalPut(std::string_view vault,
                        std::string_view table,
                        std::string_view key,
                        const VorCell& value);
    void recordLocalErase(std::string_view vault,
                          std::string_view table,
                          std::string_view key);

    // Called when a peer connection becomes active; sends the current state so
    // late joiners and reconnecting peers converge.
    void onPeerAlive(std::string_view peer_id);

    // Handles a replication frame received from a peer. Returns false when the
    // frame is malformed.
    bool handleFrame(std::string_view from_peer, std::span<const std::uint8_t> payload);

    // True when the given version is still the winning version for the key.
    // Used by the apply callback after acquiring the vault lock so a stale
    // remote mutation can never overwrite a newer local write.
    [[nodiscard]] bool isCurrentVersion(std::string_view vault,
                                        std::string_view table,
                                        std::string_view key,
                                        const HlcTimestamp& version) const;

    [[nodiscard]] ReplicationStats stats() const;
    [[nodiscard]] std::size_t trackedKeys() const;

private:
    struct Entry {
        ReplicaMutation mutation;
    };

    struct DecodedMutation {
        ReplicaMutation mutation;
        bool valid{false};
    };

    [[nodiscard]] static std::string stateKey(std::string_view vault,
                                              std::string_view table,
                                              std::string_view key);
    [[nodiscard]] static std::vector<std::uint8_t> encodeMutation(const ReplicaMutation& m);
    [[nodiscard]] static std::vector<std::uint8_t> encodeSync(
        const std::vector<ReplicaMutation>& entries);
    [[nodiscard]] static bool decodePayload(std::span<const std::uint8_t> payload,
                                            std::vector<ReplicaMutation>& out);

    void broadcast(const ReplicaMutation& mutation, std::string_view except_peer);
    void sendStateTo(std::string_view peer_id);

    mutable std::mutex mtx_;
    HlcClock clock_;
    ApplyFn apply_;
    AlivePeersFn alive_peers_;
    SendFn send_;
    std::unordered_map<std::string, Entry> state_;
    std::uint64_t applied_{0};
    std::uint64_t ignored_{0};
    std::uint64_t sent_{0};
};

} // namespace vork::cluster
