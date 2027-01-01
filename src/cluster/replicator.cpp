#include "vork/cluster/replicator.hpp"

#include "vork/ipc/protocol.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <iterator>
#include <limits>
#include <span>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace vork::cluster {
namespace {

constexpr std::uint8_t kMsgMutation = 0x40;
constexpr std::uint8_t kMsgSync = 0x41;
constexpr std::uint8_t kMsgDigest = 0x42;
constexpr std::uint8_t kMsgRequest = 0x43;
constexpr std::uint8_t kMsgAck = 0x44;
constexpr std::size_t kMaxSyncEntries = 4096;
constexpr std::size_t kMaxRequestEntries = 2048;
constexpr std::size_t kMaxDigestChunks = 4096;
constexpr std::size_t kMaxDigestChunkEntries = 64;
constexpr std::size_t kSyncChunkEntries = 64;
constexpr std::size_t kSyncChunkBytes = 512 * 1024;

std::uint64_t nowWallNs() noexcept {
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(now).count();
    return ns > 0 ? static_cast<std::uint64_t>(ns) : 0;
}

void writeVersion(ipc::BufferWriter& w, const HlcTimestamp& version) {
    w.writeU64(version.physical_ns);
    w.writeU32(version.logical);
    w.writeString(version.node_id);
}

bool readVersion(ipc::BufferReader& r, HlcTimestamp& out) {
    std::uint32_t logical = 0;
    if (!r.readU64(out.physical_ns) || !r.readU32(logical) ||
        !r.readString(out.node_id)) {
        return false;
    }
    out.logical = logical;
    return !out.node_id.empty() && out.node_id.size() <= 128;
}

void writeMutationBody(ipc::BufferWriter& w, const ReplicaMutation& m) {
    w.writeU8(static_cast<std::uint8_t>(m.op));
    w.writeString(m.vault);
    w.writeString(m.table);
    w.writeString(m.key);
    writeVersion(w, m.version);
    if (m.op == ReplicaOp::Put) w.writeCell(m.value);
}

bool readMutationBody(ipc::BufferReader& r, ReplicaMutation& out) {
    std::uint8_t op_raw = 0;
    if (!r.readU8(op_raw) || (op_raw != static_cast<std::uint8_t>(ReplicaOp::Put) &&
                              op_raw != static_cast<std::uint8_t>(ReplicaOp::Erase))) {
        return false;
    }
    out.op = static_cast<ReplicaOp>(op_raw);
    if (!r.readString(out.vault) || !r.readString(out.table) ||
        !r.readString(out.key) || !readVersion(r, out.version)) {
        return false;
    }
    if (!ipc::isValidVaultName(out.vault) || !ipc::isValidTableName(out.table) ||
        !ipc::isValidKey(out.key)) {
        return false;
    }
    if (out.op == ReplicaOp::Put) {
        if (!r.readCell(out.value)) return false;
    }
    return true;
}

bool readDigestEntry(ipc::BufferReader& r, ReplicaMutation& out) {
    std::uint8_t op_raw = 0;
    if (!r.readU8(op_raw) || (op_raw != static_cast<std::uint8_t>(ReplicaOp::Put) &&
                              op_raw != static_cast<std::uint8_t>(ReplicaOp::Erase))) {
        return false;
    }
    out.op = static_cast<ReplicaOp>(op_raw);
    if (!r.readString(out.vault) || !r.readString(out.table) ||
        !r.readString(out.key) || !readVersion(r, out.version)) {
        return false;
    }
    return ipc::isValidVaultName(out.vault) && ipc::isValidTableName(out.table) &&
           ipc::isValidKey(out.key);
}

std::size_t approxMutationBytes(const ReplicaMutation& m) {
    std::size_t estimate = m.vault.size() + m.table.size() + m.key.size() +
                           m.version.node_id.size() + 64;
    if (m.op == ReplicaOp::Put) {
        std::visit([&](const auto& v) {
            using T = std::decay_t<decltype(v)>;
            if constexpr (std::is_same_v<T, std::string> ||
                          std::is_same_v<T, std::vector<std::uint8_t>>) {
                estimate += v.size();
            }
        }, m.value);
    }
    return estimate;
}

} // namespace

Replicator::Replicator(std::string node_id,
                       WriteMode write_mode,
                       std::chrono::milliseconds ack_timeout,
                       std::chrono::milliseconds tombstone_ttl,
                       ApplyFn apply,
                       AlivePeersFn alive_peers,
                       SendFn send,
                       MemberCountFn member_count)
    : clock_(std::move(node_id)),
      write_mode_(write_mode),
      ack_timeout_(ack_timeout),
      tombstone_ttl_(tombstone_ttl),
      apply_(std::move(apply)),
      alive_peers_(std::move(alive_peers)),
      send_(std::move(send)),
      member_count_(std::move(member_count)) {}

Replicator::~Replicator() {
    std::lock_guard lock(ack_mtx_);
    pending_acks_.clear();
}

std::string Replicator::stateKey(std::string_view vault,
                                 std::string_view table,
                                 std::string_view key) {
    std::string out;
    out.reserve(vault.size() + table.size() + key.size() + 2);
    out.append(vault);
    out.push_back('\0');
    out.append(table);
    out.push_back('\0');
    out.append(key);
    return out;
}

std::vector<std::uint8_t> Replicator::encodeMutation(const ReplicaMutation& m,
                                                     std::uint64_t ack_id) {
    ipc::BufferWriter w;
    w.writeU8(kMsgMutation);
    w.writeU64(ack_id);
    writeMutationBody(w, m);
    return std::move(w).extract();
}

std::vector<std::uint8_t> Replicator::encodeSync(
    std::span<const ReplicaMutation> entries) {
    ipc::BufferWriter w;
    w.writeU8(kMsgSync);
    w.writeU32(static_cast<std::uint32_t>(entries.size()));
    for (const auto& m : entries) writeMutationBody(w, m);
    return std::move(w).extract();
}

std::vector<std::uint8_t> Replicator::encodeDigest(
    std::span<const ReplicaMutation> entries,
    std::uint64_t snapshot_id,
    std::uint32_t total_chunks,
    std::uint32_t chunk_index) {
    // Digest entries share the ReplicaMutation wire layout (without the value).
    ipc::BufferWriter w;
    w.writeU8(kMsgDigest);
    w.writeU64(snapshot_id);
    w.writeU32(total_chunks);
    w.writeU32(chunk_index);
    w.writeU32(static_cast<std::uint32_t>(entries.size()));
    for (const auto& e : entries) {
        w.writeU8(static_cast<std::uint8_t>(e.op));
        w.writeString(e.vault);
        w.writeString(e.table);
        w.writeString(e.key);
        writeVersion(w, e.version);
    }
    return std::move(w).extract();
}

std::vector<std::uint8_t> Replicator::encodeRequest(
    std::span<const MutationRef> refs) {
    ipc::BufferWriter w;
    w.writeU8(kMsgRequest);
    w.writeU32(static_cast<std::uint32_t>(refs.size()));
    for (const auto& ref : refs) {
        w.writeString(ref.vault);
        w.writeString(ref.table);
        w.writeString(ref.key);
    }
    return std::move(w).extract();
}

std::vector<std::uint8_t> Replicator::encodeAck(std::uint64_t ack_id) {
    ipc::BufferWriter w;
    w.writeU8(kMsgAck);
    w.writeU64(ack_id);
    return std::move(w).extract();
}

std::size_t Replicator::cleanupTombstonesLocked(std::uint64_t now_wall_ns) {
    if (tombstone_ttl_.count() <= 0) return 0;
    const auto ttl_ns = static_cast<std::uint64_t>(tombstone_ttl_.count()) *
                        1'000'000ULL;
    std::size_t pruned = 0;
    for (auto it = state_.begin(); it != state_.end();) {
        const auto& m = it->second.mutation;
        bool expired = false;
        if (m.op == ReplicaOp::Erase && m.version.physical_ns != 0 &&
            now_wall_ns > m.version.physical_ns) {
            expired = (now_wall_ns - m.version.physical_ns) > ttl_ns;
        }
        if (expired) {
            it = state_.erase(it);
            ++pruned;
        } else {
            ++it;
        }
    }
    return pruned;
}

std::size_t Replicator::pruneExpiredTombstones() {
    const auto now_ns = nowWallNs();
    std::lock_guard lock(mtx_);
    return cleanupTombstonesLocked(now_ns);
}

std::vector<ReplicaMutation> Replicator::snapshotState() {
    const auto now_ns = nowWallNs();
    std::vector<ReplicaMutation> snapshot;
    {
        std::lock_guard lock(mtx_);
        cleanupTombstonesLocked(now_ns);
        snapshot.reserve(state_.size());
        for (const auto& [_, entry] : state_) {
            snapshot.push_back(entry.mutation);
        }
    }
    return snapshot;
}

void Replicator::sendDigestToPeer(std::string_view peer_id,
                                  const std::vector<ReplicaMutation>& snapshot,
                                  std::uint64_t snapshot_id) {
    if (peer_id.empty() || !send_) return;

    const std::span<const ReplicaMutation> all(snapshot);
    std::vector<std::pair<std::size_t, std::size_t>> chunks;
    const auto addChunk = [&](std::size_t begin, std::size_t count) {
        chunks.emplace_back(begin, count);
    };
    std::size_t index = 0;
    while (index < snapshot.size()) {
        const std::size_t begin = index;
        std::size_t count = 0;
        std::size_t approx_bytes = 0;
        while (index < snapshot.size() && count < kMaxDigestChunkEntries) {
            const auto& m = snapshot[index];
            const std::size_t estimate = approxMutationBytes(m);
            if (count > 0 && approx_bytes + estimate > kSyncChunkBytes) break;
            approx_bytes += estimate;
            ++index;
            ++count;
        }
        addChunk(begin, count);
    }

    if (chunks.empty()) {
        const auto frame = encodeDigest({}, snapshot_id, 0, 0);
        if (send_(peer_id, frame)) {
            std::lock_guard lock(mtx_);
            ++sent_;
            ++anti_entropy_syncs_;
        }
        return;
    }
    if (chunks.size() > kMaxDigestChunks) {
        // Avoid unbounded digest amplification; periodic rounds retry state.
        chunks.resize(kMaxDigestChunks);
    }

    const auto total_chunks = static_cast<std::uint32_t>(chunks.size());
    std::uint64_t accepted = 0;
    for (std::size_t i = 0; i < chunks.size(); ++i) {
        const auto [begin, count] = chunks[i];
        const auto frame = encodeDigest(
            all.subspan(begin, count), snapshot_id, total_chunks,
            static_cast<std::uint32_t>(i));
        if (send_(peer_id, frame)) ++accepted;
    }
    if (accepted > 0) {
        std::lock_guard lock(mtx_);
        sent_ += accepted;
        ++anti_entropy_syncs_;
    }
}

void Replicator::sendSyncToPeer(std::string_view peer_id,
                                const std::vector<ReplicaMutation>& mutations) {
    if (peer_id.empty() || mutations.empty() || !send_) return;
    const std::span<const ReplicaMutation> all(mutations);
    std::size_t index = 0;
    std::uint64_t accepted_frames = 0;
    std::uint64_t sent_entries = 0;
    while (index < mutations.size()) {
        const std::size_t begin = index;
        std::size_t count = 0;
        std::size_t approx_bytes = 0;
        while (index < mutations.size() && count < kSyncChunkEntries) {
            const auto& m = mutations[index];
            const std::size_t estimate = approxMutationBytes(m);
            if (count > 0 && approx_bytes + estimate > kSyncChunkBytes) break;
            approx_bytes += estimate;
            ++index;
            ++count;
        }
        const auto frame = encodeSync(all.subspan(begin, count));
        if (send_(peer_id, frame)) {
            ++accepted_frames;
            sent_entries += count;
        }
    }
    if (accepted_frames > 0) {
        std::lock_guard lock(mtx_);
        sent_ += accepted_frames;
        mutations_sent_ += sent_entries;
    }
}

void Replicator::sendRequestToPeer(std::string_view peer_id,
                                   const std::vector<MutationRef>& refs) {
    if (peer_id.empty() || refs.empty() || !send_) return;
    const std::span<const MutationRef> all(refs);
    std::size_t index = 0;
    std::uint64_t accepted = 0;
    while (index < refs.size()) {
        const std::size_t count = std::min(kMaxRequestEntries, refs.size() - index);
        const auto frame = encodeRequest(all.subspan(index, count));
        index += count;
        if (send_(peer_id, frame)) ++accepted;
    }
    if (accepted > 0) {
        std::lock_guard lock(mtx_);
        sent_ += accepted;
    }
}

LocalMutation Replicator::stageLocal(ReplicaMutation mutation) {
    LocalMutation staged;
    std::lock_guard lock(mtx_);
    mutation.version = clock_.now();
    state_[stateKey(mutation.vault, mutation.table, mutation.key)] = Entry{mutation};
    staged.message_id = next_ack_id_++;
    staged.mutation = std::move(mutation);
    return staged;
}

LocalMutation Replicator::stageLocalPut(std::string_view vault,
                                        std::string_view table,
                                        std::string_view key,
                                        const VorCell& value) {
    ReplicaMutation mutation;
    mutation.op = ReplicaOp::Put;
    mutation.vault = std::string(vault);
    mutation.table = std::string(table);
    mutation.key = std::string(key);
    mutation.value = value;
    return stageLocal(std::move(mutation));
}

LocalMutation Replicator::stageLocalErase(std::string_view vault,
                                          std::string_view table,
                                          std::string_view key) {
    ReplicaMutation mutation;
    mutation.op = ReplicaOp::Erase;
    mutation.vault = std::string(vault);
    mutation.table = std::string(table);
    mutation.key = std::string(key);
    return stageLocal(std::move(mutation));
}

bool Replicator::dispatchLocal(LocalMutation staged, std::string* error) {
    if (error) error->clear();

    const std::uint64_t msg_id = staged.message_id;
    const bool quorum = write_mode_ == WriteMode::Majority;
    std::size_t required_peer_acks = 0;
    if (quorum) {
        std::size_t members = 0;
        if (member_count_) {
            members = member_count_();
        } else if (alive_peers_) {
            members = alive_peers_().size() + 1;
        } else {
            members = 1;
        }
        required_peer_acks = members / 2;
    }

    if (quorum && required_peer_acks > 0) {
        std::lock_guard lock(ack_mtx_);
        PendingAck pending;
        pending.required = required_peer_acks;
        pending_acks_[msg_id] = std::move(pending);
    }

    const auto frame = encodeMutation(staged.mutation, msg_id);
    std::vector<std::string> peers;
    if (alive_peers_) peers = alive_peers_();
    std::uint64_t accepted = 0;
    if (send_) {
        for (const auto& peer : peers) {
            if (peer.empty()) continue;
            if (send_(peer, frame)) ++accepted;
        }
    }
    if (accepted > 0) {
        std::lock_guard lock(mtx_);
        sent_ += accepted;
        mutations_sent_ += accepted;
    }

    if (!quorum || required_peer_acks == 0) return true;

    bool reached = false;
    std::size_t acked = 0;
    {
        std::unique_lock lock(ack_mtx_);
        auto check = [&] {
            auto it = pending_acks_.find(msg_id);
            if (it == pending_acks_.end()) return false;
            acked = it->second.acked.size();
            return acked >= required_peer_acks;
        };
        reached = ack_cv_.wait_for(lock, ack_timeout_, check);
        auto it = pending_acks_.find(msg_id);
        if (it != pending_acks_.end()) acked = it->second.acked.size();
        pending_acks_.erase(msg_id);
    }
    if (!reached && error) {
        *error = "cluster write quorum not reached: received " +
                 std::to_string(acked) + " of " +
                 std::to_string(required_peer_acks) +
                 " required peer acknowledgement(s) within " +
                 std::to_string(ack_timeout_.count()) + " ms";
    }
    return reached;
}

bool Replicator::recordLocalPut(std::string_view vault,
                                std::string_view table,
                                std::string_view key,
                                const VorCell& value,
                                std::string* error) {
    auto staged = stageLocalPut(vault, table, key, value);
    return dispatchLocal(std::move(staged), error);
}

bool Replicator::recordLocalErase(std::string_view vault,
                                  std::string_view table,
                                  std::string_view key,
                                  std::string* error) {
    auto staged = stageLocalErase(vault, table, key);
    return dispatchLocal(std::move(staged), error);
}

void Replicator::onPeerAlive(std::string_view peer_id) {
    if (peer_id.empty() || !send_) return;
    auto snapshot = snapshotState();
    std::uint64_t snapshot_id = 0;
    {
        std::lock_guard lock(mtx_);
        snapshot_id = next_snapshot_id_++;
    }
    sendDigestToPeer(peer_id, snapshot, snapshot_id);
}

std::size_t Replicator::triggerAntiEntropy() {
    // Periodic replication cycles also compact expired tombstones even when
    // no peers are currently alive (snapshotState prunes again when needed).
    (void)pruneExpiredTombstones();
    if (!alive_peers_ || !send_) return 0;
    std::vector<std::string> peers = alive_peers_();
    if (peers.empty()) return 0;

    auto snapshot = snapshotState();
    std::uint64_t snapshot_id = 0;
    {
        std::lock_guard lock(mtx_);
        snapshot_id = next_snapshot_id_++;
    }

    std::size_t targeted = 0;
    for (const auto& peer : peers) {
        if (peer.empty()) continue;
        sendDigestToPeer(peer, snapshot, snapshot_id);
        ++targeted;
    }
    return targeted;
}

bool Replicator::processDigest(std::string_view from_peer,
                               const std::vector<DigestEntry>& entries) {
    if (from_peer.empty() || !send_) return false;

    std::vector<ReplicaMutation> to_send;
    std::vector<MutationRef> needed;
    {
        std::lock_guard lock(mtx_);
        cleanupTombstonesLocked(nowWallNs());
        std::unordered_map<std::string, const DigestEntry*> remote;
        remote.reserve(entries.size());
        for (const auto& entry : entries) {
            remote[stateKey(entry.vault, entry.table, entry.key)] = &entry;
        }
        for (const auto& [key, local_entry] : state_) {
            auto it = remote.find(key);
            if (it == remote.end() ||
                it->second->version < local_entry.mutation.version) {
                to_send.push_back(local_entry.mutation);
            }
        }
        for (const auto& entry : entries) {
            const auto key = stateKey(entry.vault, entry.table, entry.key);
            auto it = state_.find(key);
            if (it == state_.end() || it->second.mutation.version < entry.version) {
                MutationRef ref;
                ref.vault = entry.vault;
                ref.table = entry.table;
                ref.key = entry.key;
                needed.push_back(std::move(ref));
            }
        }
    }

    if (!to_send.empty()) sendSyncToPeer(from_peer, to_send);
    if (!needed.empty()) sendRequestToPeer(from_peer, needed);
    return true;
}

bool Replicator::processRequest(std::string_view from_peer,
                                const std::vector<MutationRef>& refs) {
    if (from_peer.empty() || !send_) return false;
    std::vector<ReplicaMutation> found;
    {
        std::lock_guard lock(mtx_);
        found.reserve(refs.size());
        for (const auto& ref : refs) {
            auto it = state_.find(stateKey(ref.vault, ref.table, ref.key));
            if (it != state_.end()) found.push_back(it->second.mutation);
        }
    }
    if (!found.empty()) sendSyncToPeer(from_peer, found);
    return true;
}

bool Replicator::handleAck(std::string_view from_peer, std::uint64_t ack_id) {
    std::lock_guard lock(ack_mtx_);
    auto it = pending_acks_.find(ack_id);
    if (it == pending_acks_.end()) return true;
    it->second.acked.insert(std::string(from_peer));
    ack_cv_.notify_all();
    return true;
}

void Replicator::processIncomingMutations(std::vector<ReplicaMutation> incoming,
                                          std::string_view from_peer) {
    std::vector<ReplicaMutation> winners;
    const auto now_ns = nowWallNs();
    {
        std::lock_guard lock(mtx_);
        for (auto& mutation : incoming) {
            (void)clock_.observe(mutation.version);
            const auto key = stateKey(mutation.vault, mutation.table, mutation.key);
            auto it = state_.find(key);
            if (it != state_.end()) {
                const bool current_newer_or_equal =
                    !(it->second.mutation.version < mutation.version);
                if (current_newer_or_equal) {
                    ++ignored_;
                    if (!(it->second.mutation.version == mutation.version)) {
                        ++conflicts_resolved_;
                    }
                    continue;
                }
                ++conflicts_resolved_;
            }
            state_[key] = Entry{mutation};
            if (mutation.version.physical_ns != 0 &&
                now_ns >= mutation.version.physical_ns) {
                replication_lag_ms_ =
                    (now_ns - mutation.version.physical_ns) / 1'000'000ULL;
            }
            winners.push_back(std::move(mutation));
            ++applied_;
        }
    }

    if (winners.empty()) return;
    if (apply_) {
        for (const auto& mutation : winners) {
            (void)apply_(mutation);
        }
    }

    if (!alive_peers_ || !send_) return;
    const auto peers = alive_peers_();
    if (peers.empty()) return;

    const std::span<const ReplicaMutation> winner_span(winners);
    const auto forward = [&](std::span<const ReplicaMutation> chunk) {
        const auto frame = encodeSync(chunk);
        std::uint64_t accepted = 0;
        for (const auto& peer : peers) {
            if (peer.empty() || peer == from_peer) continue;
            if (send_(peer, frame)) ++accepted;
        }
        if (accepted > 0) {
            std::lock_guard lock(mtx_);
            sent_ += accepted;
            mutations_sent_ += accepted * chunk.size();
        }
    };

    std::size_t index = 0;
    while (index < winners.size()) {
        const std::size_t begin = index;
        std::size_t count = 0;
        std::size_t approx_bytes = 0;
        while (index < winners.size() && count < kSyncChunkEntries) {
            const auto& m = winners[index];
            const std::size_t estimate = approxMutationBytes(m);
            if (count > 0 && approx_bytes + estimate > kSyncChunkBytes) break;
            approx_bytes += estimate;
            ++index;
            ++count;
        }
        forward(winner_span.subspan(begin, count));
    }
}

bool Replicator::handleFrame(std::string_view from_peer,
                             std::span<const std::uint8_t> payload) {
    if (payload.empty()) return false;
    const std::uint8_t type = payload[0];
    ipc::BufferReader r(payload);
    std::uint8_t read_type = 0;
    if (!r.readU8(read_type) || read_type != type) return false;

    if (type == kMsgMutation) {
        std::uint64_t msg_id = 0;
        ReplicaMutation mutation;
        if (!r.readU64(msg_id) || !readMutationBody(r, mutation) ||
            r.remaining() != 0) {
            return false;
        }
        {
            std::lock_guard lock(mtx_);
            ++mutations_received_;
        }
        std::vector<ReplicaMutation> incoming;
        incoming.reserve(1);
        incoming.push_back(std::move(mutation));
        processIncomingMutations(std::move(incoming), from_peer);
        if (msg_id != 0 && send_) {
            const auto ack = encodeAck(msg_id);
            (void)send_(from_peer, ack);
        }
        return true;
    }

    if (type == kMsgSync) {
        std::uint32_t count = 0;
        if (!r.readU32(count) || count == 0 ||
            count > kMaxSyncEntries) {
            return false;
        }
        std::vector<ReplicaMutation> incoming;
        incoming.reserve(count);
        for (std::uint32_t i = 0; i < count; ++i) {
            ReplicaMutation m;
            if (!readMutationBody(r, m)) return false;
            incoming.push_back(std::move(m));
        }
        if (r.remaining() != 0) return false;
        {
            std::lock_guard lock(mtx_);
            mutations_received_ += incoming.size();
        }
        processIncomingMutations(std::move(incoming), from_peer);
        return true;
    }

    if (type == kMsgDigest) {
        std::uint64_t snapshot_id = 0;
        std::uint32_t total_chunks = 0;
        std::uint32_t chunk_index = 0;
        std::uint32_t count = 0;
        if (!r.readU64(snapshot_id) || !r.readU32(total_chunks) ||
            !r.readU32(chunk_index) || !r.readU32(count)) {
            return false;
        }
        if (total_chunks == 0) {
            if (count != 0 || r.remaining() != 0) return false;
            {
                std::lock_guard lock(mtx_);
                digest_assemblies_.erase(std::string(from_peer));
            }
            return processDigest(from_peer, {});
        }
        if (total_chunks > kMaxDigestChunks || chunk_index >= total_chunks ||
            count > kMaxDigestChunkEntries) {
            return false;
        }
        std::vector<DigestEntry> entries;
        entries.reserve(count);
        for (std::uint32_t i = 0; i < count; ++i) {
            ReplicaMutation m;
            if (!readDigestEntry(r, m)) return false;
            DigestEntry entry;
            entry.op = m.op;
            entry.vault = std::move(m.vault);
            entry.table = std::move(m.table);
            entry.key = std::move(m.key);
            entry.version = std::move(m.version);
            entries.push_back(std::move(entry));
        }
        if (r.remaining() != 0) return false;

        std::vector<DigestEntry> assembled;
        bool complete = false;
        {
            std::lock_guard lock(mtx_);
            auto& assembly = digest_assemblies_[std::string(from_peer)];
            if (assembly.snapshot_id != snapshot_id ||
                assembly.total_chunks != total_chunks) {
                assembly = DigestAssembly{};
                assembly.snapshot_id = snapshot_id;
                assembly.total_chunks = total_chunks;
            }
            if (assembly.received_chunks >= total_chunks) return false;
            auto [it, inserted] =
                assembly.chunks.emplace(chunk_index, std::move(entries));
            if (!inserted) return true;
            ++assembly.received_chunks;
            if (assembly.received_chunks == assembly.total_chunks) {
                std::size_t total_entries = 0;
                for (std::uint32_t i = 0; i < total_chunks; ++i) {
                    auto chunk_it = assembly.chunks.find(i);
                    if (chunk_it == assembly.chunks.end()) return false;
                    total_entries += chunk_it->second.size();
                }
                if (total_entries > kMaxDigestChunks * kMaxDigestChunkEntries) {
                    return false;
                }
                assembled.reserve(total_entries);
                for (std::uint32_t i = 0; i < total_chunks; ++i) {
                    auto& chunk = assembly.chunks[i];
                    assembled.insert(assembled.end(),
                                     std::make_move_iterator(chunk.begin()),
                                     std::make_move_iterator(chunk.end()));
                }
                digest_assemblies_.erase(std::string(from_peer));
                complete = true;
            }
        }
        if (!complete) return true;
        return processDigest(from_peer, assembled);
    }

    if (type == kMsgRequest) {
        std::uint32_t count = 0;
        if (!r.readU32(count) || count == 0 || count > kMaxRequestEntries) {
            return false;
        }
        std::vector<MutationRef> refs;
        refs.reserve(count);
        for (std::uint32_t i = 0; i < count; ++i) {
            MutationRef ref;
            if (!r.readString(ref.vault) || !r.readString(ref.table) ||
                !r.readString(ref.key) || !ipc::isValidVaultName(ref.vault) ||
                !ipc::isValidTableName(ref.table) || !ipc::isValidKey(ref.key)) {
                return false;
            }
            refs.push_back(std::move(ref));
        }
        if (r.remaining() != 0) return false;
        return processRequest(from_peer, refs);
    }

    if (type == kMsgAck) {
        std::uint64_t ack_id = 0;
        if (!r.readU64(ack_id) || r.remaining() != 0) return false;
        return handleAck(from_peer, ack_id);
    }

    return false;
}

bool Replicator::isCurrentVersion(std::string_view vault,
                                  std::string_view table,
                                  std::string_view key,
                                  const HlcTimestamp& version) const {
    std::lock_guard lock(mtx_);
    const auto it = state_.find(stateKey(vault, table, key));
    return it != state_.end() && !(it->second.mutation.version < version) &&
           !(version < it->second.mutation.version);
}

ReplicationStats Replicator::stats() const {
    std::lock_guard lock(mtx_);
    ReplicationStats out;
    out.applied = applied_;
    out.ignored = ignored_;
    out.sent = sent_;
    out.mutations_sent = mutations_sent_;
    out.mutations_received = mutations_received_;
    out.conflicts_resolved = conflicts_resolved_;
    out.anti_entropy_syncs = anti_entropy_syncs_;
    out.replication_lag_ms = replication_lag_ms_;
    return out;
}

std::size_t Replicator::trackedKeys() const {
    std::lock_guard lock(mtx_);
    return state_.size();
}

} // namespace vork::cluster
