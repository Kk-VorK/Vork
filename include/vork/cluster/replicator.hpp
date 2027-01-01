#pragma once

// Deterministic last-writer-wins replication over logical-clock versions.
// Local mutations are recorded and queued asynchronously to alive peers;
// remote mutations are applied only when their version wins and are forwarded
// once to other peers (versions suppress echo loops).
//
// Resilience features:
//   * Digest/anti-entropy synchronization exchanges compact key/version
//     summaries on peer (re)connection and periodically (or on demand).
//   * Recent tombstones are retained with a configurable cleanup TTL so a node
//     returning from a partition cannot resurrect a key it deleted.
//   * Optional majority/quorum write mode waits for encrypted ACK frames from
//     a majority of known cluster members with a configurable timeout.

#include "types.hpp"
#include "../db/vordb.hpp"

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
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
    std::uint64_t mutations_sent{0};
    std::uint64_t mutations_received{0};
    std::uint64_t conflicts_resolved{0};
    std::uint64_t anti_entropy_syncs{0};
    std::uint64_t replication_lag_ms{0};
};

// Local mutation staged in replicator state (timestamp assigned in order)
// while the caller still serializes vault mutations. Dispatch afterwards, once
// external vault locks are released, to encode/send and wait for quorum ACKs.
struct LocalMutation {
    ReplicaMutation mutation;
    std::uint64_t message_id{0};
};

class Replicator {
public:
    using ApplyFn = std::function<bool(const ReplicaMutation&)>;
    using AlivePeersFn = std::function<std::vector<std::string>()>;
    using SendFn = std::function<bool(std::string_view, std::span<const std::uint8_t>)>;
    using MemberCountFn = std::function<std::size_t()>;

    Replicator(std::string node_id,
               WriteMode write_mode,
               std::chrono::milliseconds ack_timeout,
               std::chrono::milliseconds tombstone_ttl,
               ApplyFn apply,
               AlivePeersFn alive_peers,
               SendFn send,
               MemberCountFn member_count = {});
    ~Replicator();

    Replicator(const Replicator&) = delete;
    Replicator& operator=(const Replicator&) = delete;

    // Returns false in quorum mode when the required majority of peer
    // acknowledgements is not reached before ack_timeout. `error`, when
    // provided, receives a diagnostic suitable for the IPC error payload.
    bool recordLocalPut(std::string_view vault,
                        std::string_view table,
                        std::string_view key,
                        const VorCell& value,
                        std::string* error = nullptr);
    bool recordLocalErase(std::string_view vault,
                          std::string_view table,
                          std::string_view key,
                          std::string* error = nullptr);

    // Non-blocking first stage for callers holding an external vault lock:
    // assigns the HLC version and records state, returning a mutation that can
    // be dispatched after releasing the external lock.
    [[nodiscard]] LocalMutation stageLocalPut(std::string_view vault,
                                              std::string_view table,
                                              std::string_view key,
                                              const VorCell& value);
    [[nodiscard]] LocalMutation stageLocalErase(std::string_view vault,
                                                std::string_view table,
                                                std::string_view key);

    // Encodes and broadcasts a staged mutation, waiting for quorum ACKs when
    // configured. Safe to call without holding any vault lock.
    bool dispatchLocal(LocalMutation staged, std::string* error = nullptr);

    // Removes in-memory erase tombstones older than tombstone_ttl_ and returns
    // the number of pruned entries. Called by periodic/anti-entropy cycles.
    std::size_t pruneExpiredTombstones();

    // Called when a peer connection becomes active; sends an anti-entropy
    // digest to that peer so late joiners and reconnecting peers converge.
    void onPeerAlive(std::string_view peer_id);

    // Triggers an immediate anti-entropy round to all alive peers. Returns the
    // number of alive peers targeted.
    std::size_t triggerAntiEntropy();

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

    struct DigestEntry {
        ReplicaOp op{ReplicaOp::Put};
        std::string vault;
        std::string table;
        std::string key;
        HlcTimestamp version;
    };

    struct MutationRef {
        std::string vault;
        std::string table;
        std::string key;
    };

    struct DigestAssembly {
        std::uint64_t snapshot_id{0};
        std::uint32_t total_chunks{0};
        std::uint32_t received_chunks{0};
        std::unordered_map<std::uint32_t, std::vector<DigestEntry>> chunks;
    };

    struct PendingAck {
        std::size_t required{0};
        std::unordered_set<std::string> acked;
    };

    [[nodiscard]] static std::string stateKey(std::string_view vault,
                                              std::string_view table,
                                              std::string_view key);
    [[nodiscard]] static std::vector<std::uint8_t> encodeMutation(
        const ReplicaMutation& m, std::uint64_t ack_id);
    [[nodiscard]] static std::vector<std::uint8_t> encodeSync(
        std::span<const ReplicaMutation> entries);
    [[nodiscard]] static std::vector<std::uint8_t> encodeDigest(
        std::span<const ReplicaMutation> entries,
        std::uint64_t snapshot_id,
        std::uint32_t total_chunks,
        std::uint32_t chunk_index);
    [[nodiscard]] static std::vector<std::uint8_t> encodeRequest(
        std::span<const MutationRef> refs);
    [[nodiscard]] static std::vector<std::uint8_t> encodeAck(std::uint64_t ack_id);

    [[nodiscard]] LocalMutation stageLocal(ReplicaMutation mutation);
    std::size_t cleanupTombstonesLocked(std::uint64_t now_wall_ns);
    std::vector<ReplicaMutation> snapshotState();
    void sendDigestToPeer(std::string_view peer_id,
                          const std::vector<ReplicaMutation>& snapshot,
                          std::uint64_t snapshot_id);
    void sendSyncToPeer(std::string_view peer_id,
                        const std::vector<ReplicaMutation>& mutations);
    void sendRequestToPeer(std::string_view peer_id,
                           const std::vector<MutationRef>& refs);
    void processIncomingMutations(std::vector<ReplicaMutation> incoming,
                                  std::string_view from_peer);
    bool processDigest(std::string_view from_peer,
                       const std::vector<DigestEntry>& entries);
    bool processRequest(std::string_view from_peer,
                        const std::vector<MutationRef>& refs);
    bool handleAck(std::string_view from_peer, std::uint64_t ack_id);

    mutable std::mutex mtx_;
    HlcClock clock_;
    WriteMode write_mode_{WriteMode::Async};
    std::chrono::milliseconds ack_timeout_{2000};
    std::chrono::milliseconds tombstone_ttl_{std::chrono::hours(24)};
    ApplyFn apply_;
    AlivePeersFn alive_peers_;
    SendFn send_;
    MemberCountFn member_count_;
    std::unordered_map<std::string, Entry> state_;
    std::unordered_map<std::string, DigestAssembly> digest_assemblies_;
    std::uint64_t next_snapshot_id_{1};
    std::uint64_t next_ack_id_{1};
    std::uint64_t applied_{0};
    std::uint64_t ignored_{0};
    std::uint64_t sent_{0};
    std::uint64_t mutations_sent_{0};
    std::uint64_t mutations_received_{0};
    std::uint64_t conflicts_resolved_{0};
    std::uint64_t anti_entropy_syncs_{0};
    std::uint64_t replication_lag_ms_{0};

    std::mutex ack_mtx_;
    std::condition_variable ack_cv_;
    std::unordered_map<std::uint64_t, PendingAck> pending_acks_;
};

} // namespace vork::cluster
