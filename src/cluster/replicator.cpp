#include "vork/cluster/replicator.hpp"

#include "vork/ipc/protocol.hpp"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <span>
#include <utility>

namespace vork::cluster {
namespace {

constexpr std::uint8_t kMsgMutation = 0x40;
constexpr std::uint8_t kMsgSync = 0x41;
constexpr std::size_t kMaxSyncEntries = 4096;
constexpr std::size_t kSyncChunkEntries = 64;
constexpr std::size_t kSyncChunkBytes = 512 * 1024;

void writeMutationBody(ipc::BufferWriter& w, const ReplicaMutation& m) {
    w.writeU8(static_cast<std::uint8_t>(m.op));
    w.writeString(m.vault);
    w.writeString(m.table);
    w.writeString(m.key);
    w.writeU64(m.version.physical_ns);
    w.writeU32(m.version.logical);
    w.writeString(m.version.node_id);
    if (m.op == ReplicaOp::Put) w.writeCell(m.value);
}

bool readMutationBody(ipc::BufferReader& r, ReplicaMutation& out) {
    std::uint8_t op_raw = 0;
    std::uint32_t logical = 0;
    if (!r.readU8(op_raw) || (op_raw != static_cast<std::uint8_t>(ReplicaOp::Put) &&
                              op_raw != static_cast<std::uint8_t>(ReplicaOp::Erase))) {
        return false;
    }
    out.op = static_cast<ReplicaOp>(op_raw);
    if (!r.readString(out.vault) || !r.readString(out.table) ||
        !r.readString(out.key) || !r.readU64(out.version.physical_ns) ||
        !r.readU32(logical) || !r.readString(out.version.node_id)) {
        return false;
    }
    out.version.logical = logical;
    if (!ipc::isValidVaultName(out.vault) || !ipc::isValidTableName(out.table) ||
        !ipc::isValidKey(out.key) || out.version.node_id.empty() ||
        out.version.node_id.size() > 128) {
        return false;
    }
    if (out.op == ReplicaOp::Put) {
        if (!r.readCell(out.value)) return false;
    }
    return true;
}

} // namespace

Replicator::Replicator(std::string node_id, ApplyFn apply,
                       AlivePeersFn alive_peers, SendFn send)
    : clock_(std::move(node_id)),
      apply_(std::move(apply)),
      alive_peers_(std::move(alive_peers)),
      send_(std::move(send)) {}

Replicator::~Replicator() = default;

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

std::vector<std::uint8_t> Replicator::encodeMutation(const ReplicaMutation& m) {
    ipc::BufferWriter w;
    w.writeU8(kMsgMutation);
    writeMutationBody(w, m);
    return std::move(w).extract();
}

std::vector<std::uint8_t> Replicator::encodeSync(
    const std::vector<ReplicaMutation>& entries) {
    ipc::BufferWriter w;
    w.writeU8(kMsgSync);
    w.writeU32(static_cast<std::uint32_t>(entries.size()));
    for (const auto& m : entries) writeMutationBody(w, m);
    return std::move(w).extract();
}

bool Replicator::decodePayload(std::span<const std::uint8_t> payload,
                               std::vector<ReplicaMutation>& out) {
    out.clear();
    if (payload.empty()) return false;
    ipc::BufferReader r(payload);
    std::uint8_t type = 0;
    if (!r.readU8(type)) return false;
    std::uint32_t count = 1;
    if (type == kMsgMutation) {
        count = 1;
    } else if (type == kMsgSync) {
        if (!r.readU32(count) || count == 0 || count > kMaxSyncEntries) return false;
    } else {
        return false;
    }
    out.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        ReplicaMutation m;
        if (!readMutationBody(r, m)) {
            out.clear();
            return false;
        }
        out.push_back(std::move(m));
    }
    if (r.remaining() != 0) {
        out.clear();
        return false;
    }
    return true;
}

void Replicator::recordLocalPut(std::string_view vault,
                                std::string_view table,
                                std::string_view key,
                                const VorCell& value) {
    ReplicaMutation mutation;
    mutation.op = ReplicaOp::Put;
    mutation.vault = std::string(vault);
    mutation.table = std::string(table);
    mutation.key = std::string(key);
    mutation.value = value;
    {
        std::lock_guard lock(mtx_);
        mutation.version = clock_.now();
        state_[stateKey(vault, table, key)] = Entry{mutation};
    }
    broadcast(mutation, {});
}

void Replicator::recordLocalErase(std::string_view vault,
                                  std::string_view table,
                                  std::string_view key) {
    ReplicaMutation mutation;
    mutation.op = ReplicaOp::Erase;
    mutation.vault = std::string(vault);
    mutation.table = std::string(table);
    mutation.key = std::string(key);
    {
        std::lock_guard lock(mtx_);
        mutation.version = clock_.now();
        state_[stateKey(vault, table, key)] = Entry{mutation};
    }
    broadcast(mutation, {});
}

void Replicator::broadcast(const ReplicaMutation& mutation,
                           std::string_view except_peer) {
    if (!alive_peers_ || !send_) return;
    const auto peers = alive_peers_();
    if (peers.empty()) return;
    const auto frame = encodeMutation(mutation);
    std::uint64_t accepted = 0;
    for (const auto& peer : peers) {
        if (peer.empty() || peer == except_peer) continue;
        if (send_(peer, frame)) ++accepted;
    }
    if (accepted > 0) {
        std::lock_guard lock(mtx_);
        sent_ += accepted;
    }
}

void Replicator::onPeerAlive(std::string_view peer_id) {
    if (peer_id.empty() || !send_) return;
    std::vector<ReplicaMutation> entries;
    {
        std::lock_guard lock(mtx_);
        entries.reserve(state_.size());
        for (const auto& [_, entry] : state_) {
            entries.push_back(entry.mutation);
        }
    }
    if (entries.empty()) return;

    std::uint64_t accepted = 0;
    std::size_t index = 0;
    while (index < entries.size()) {
        std::vector<ReplicaMutation> chunk;
        std::size_t approx_bytes = 0;
        while (index < entries.size() && chunk.size() < kSyncChunkEntries) {
            const auto& m = entries[index];
            std::size_t estimate = m.vault.size() + m.table.size() + m.key.size() +
                                   m.version.node_id.size() + 64;
            if (m.op == ReplicaOp::Put) {
                std::visit([&](const auto& v) {
                    using T = std::decay_t<decltype(v)>;
                    if constexpr (std::is_same_v<T, std::string>) estimate += v.size();
                    else if constexpr (std::is_same_v<T, std::vector<std::uint8_t>>) estimate += v.size();
                }, m.value);
            }
            if (!chunk.empty() && approx_bytes + estimate > kSyncChunkBytes) break;
            approx_bytes += estimate;
            chunk.push_back(m);
            ++index;
        }
        const auto frame = encodeSync(chunk);
        if (send_(peer_id, frame)) ++accepted;
    }
    if (accepted > 0) {
        std::lock_guard lock(mtx_);
        sent_ += accepted;
    }
}

bool Replicator::handleFrame(std::string_view from_peer,
                             std::span<const std::uint8_t> payload) {
    std::vector<ReplicaMutation> incoming;
    if (!decodePayload(payload, incoming)) return false;

    std::vector<ReplicaMutation> winners;
    std::uint64_t ignored_now = 0;
    {
        std::lock_guard lock(mtx_);
        for (auto& mutation : incoming) {
            (void)clock_.observe(mutation.version);
            const std::string key = stateKey(mutation.vault, mutation.table, mutation.key);
            auto it = state_.find(key);
            if (it != state_.end() && !(it->second.mutation.version < mutation.version)) {
                ++ignored_;
                ++ignored_now;
                continue;
            }
            state_[key] = Entry{mutation};
            winners.push_back(std::move(mutation));
            ++applied_;
        }
    }
    (void)ignored_now;

    if (winners.empty()) return true;

    if (apply_) {
        for (const auto& mutation : winners) {
            (void)apply_(mutation);
        }
    }

    if (alive_peers_ && send_) {
        const auto peers = alive_peers_();
        if (!peers.empty()) {
            std::size_t index = 0;
            std::uint64_t accepted = 0;
            while (index < winners.size()) {
                const std::size_t count = std::min(kSyncChunkEntries, winners.size() - index);
                std::vector<ReplicaMutation> chunk(winners.begin() + static_cast<std::ptrdiff_t>(index),
                                                   winners.begin() + static_cast<std::ptrdiff_t>(index + count));
                index += count;
                const auto frame = encodeSync(chunk);
                for (const auto& peer : peers) {
                    if (peer.empty() || peer == from_peer) continue;
                    if (send_(peer, frame)) ++accepted;
                }
            }
            if (accepted > 0) {
                std::lock_guard lock(mtx_);
                sent_ += accepted;
            }
        }
    }
    return true;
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
    return ReplicationStats{applied_, ignored_, sent_};
}

std::size_t Replicator::trackedKeys() const {
    std::lock_guard lock(mtx_);
    return state_.size();
}

} // namespace vork::cluster
