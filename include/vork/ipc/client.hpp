#pragma once

#include "../cluster/types.hpp"
#include "../db/vordb.hpp"
#include "protocol.hpp"

#include <array>
#include <cstdint>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace vork::ipc {

struct RemoteTelemetry {
    std::size_t page_size_bytes{0};
    uint64_t mlock_locked_blocks{0};
    uint64_t dump_excluded_blocks{0};
    uint64_t mlock_degradations{0};
    uint64_t active_vaults{0};
};

struct OverlayInfo {
    bool mounted{false};
    std::string view;
    std::string upper;
    std::string base;
};

struct RemoteMetric {
    std::string name;
    uint64_t requests{0};
    uint64_t errors{0};
    uint64_t mean_us{0};
    uint64_t p50_us{0};
    uint64_t p95_us{0};
    uint64_t p99_us{0};
    uint64_t max_us{0};
};

struct RemoteMetrics {
    std::vector<RemoteMetric> ipc;
};

// Thread-safe proxy client to communicate with vorkd over a Unix Domain Socket.
// Mirrors the VorDB interface exactly so applications stay transport-agnostic.
class VorClient {
private:
    std::string socket_path_;
    std::string vault_;
    mutable std::mutex mtx_socket_;
    platform::SocketHandle sock_fd_{platform::kInvalidSocket};
    uint32_t seq_counter_{1};
    mutable std::string last_error_;

    void closeConnectionLocked() noexcept {
        if (sock_fd_ != platform::kInvalidSocket) {
            platform::close_socket(sock_fd_);
            sock_fd_ = platform::kInvalidSocket;
        }
    }

    bool ensureConnectionLocked() noexcept {
        if (sock_fd_ != platform::kInvalidSocket) return true;
        auto fd = platform::connect_unix(socket_path_);
        if (!fd) return false;
        sock_fd_ = *fd;
        return true;
    }

    static bool readExact(platform::SocketHandle fd, void* dst, std::size_t len) noexcept {
        if (len == 0) return true;
        return platform::recv_all(
            fd, std::span<std::uint8_t>(static_cast<std::uint8_t*>(dst), len));
    }

    static bool writeExact(platform::SocketHandle fd, const void* src, std::size_t len) noexcept {
        if (len == 0) return true;
        return platform::send_all(
            fd, std::span<const std::uint8_t>(static_cast<const std::uint8_t*>(src), len));
    }

    bool transact(RouteCode route,
                  const std::vector<uint8_t>& req_payload,
                  OpCode& resp_op,
                  std::vector<uint8_t>& resp_payload) {
        std::lock_guard lock(mtx_socket_);

        // Single automatic retry if the socket was closed due to inactivity or daemon restart
        for (int attempt = 0; attempt < 2; ++attempt) {
            if (!ensureConnectionLocked()) return false;

            const uint32_t seq = seq_counter_++;
            KIPCHeader req_header;
            req_header.version = PROTOCOL_VERSION;
            req_header.route = route;
            req_header.payload_len = static_cast<uint32_t>(req_payload.size());
            req_header.sequence_id = seq;
            auto out_header = req_header.serialize();

            if (!writeExact(sock_fd_, out_header.data(), out_header.size()) ||
                (!req_payload.empty() && !writeExact(sock_fd_, req_payload.data(), req_payload.size()))) {
                closeConnectionLocked();
                continue;
            }

            std::array<uint8_t, HEADER_SIZE> in_header{};
            if (!readExact(sock_fd_, in_header.data(), HEADER_SIZE)) {
                closeConnectionLocked();
                continue;
            }

            KIPCHeader resp_header;
            if (!KIPCHeader::deserialize(in_header, resp_header) || resp_header.sequence_id != seq) {
                closeConnectionLocked();
                return false;
            }

            resp_payload.resize(resp_header.payload_len);
            if (resp_header.payload_len > 0 &&
                !readExact(sock_fd_, resp_payload.data(), resp_header.payload_len)) {
                closeConnectionLocked();
                return false;
            }

            const auto status = resp_header.route.toOpCode();
            if (!status) {
                closeConnectionLocked();
                return false;
            }
            resp_op = *status;
            return true;
        }
        return false;
    }

    static bool parseQueryResults(BufferReader& reader,
                                  std::vector<VorDB::QueryResult>& out) {
        uint32_t count = 0;
        if (!reader.readU32(count)) return false;
        out.clear();
        out.reserve(count);

        for (uint32_t i = 0; i < count; ++i) {
            VorDB::QueryResult item;
            if (!reader.readString(item.key) ||
                !reader.readCell(item.value) ||
                !reader.readI64(item.timestamp_ns)) {
                return false;
            }
            out.push_back(std::move(item));
        }
        return true;
    }

public:
    explicit VorClient(std::string vault = "default",
                       std::string socket_path = platform::default_paths().socket.string())
        : socket_path_(std::move(socket_path)), vault_(std::move(vault)) {}

    ~VorClient() {
        std::lock_guard lock(mtx_socket_);
        closeConnectionLocked();
    }

    VorClient(const VorClient&) = delete;
    VorClient& operator=(const VorClient&) = delete;

    [[nodiscard]] const std::string& vault() const noexcept { return vault_; }
    [[nodiscard]] const std::string& socketPath() const noexcept { return socket_path_; }
    [[nodiscard]] const std::string& lastError() const noexcept { return last_error_; }

    [[nodiscard]] bool ping() {
        OpCode resp_op{};
        std::vector<uint8_t> resp;
        if (!transact(routes::Ping, {}, resp_op, resp) || resp_op != OpCode::OK) return false;
        BufferReader reader(resp);
        std::string greeting;
        return reader.readString(greeting) && greeting == "PONG_KLIBD_V2";
    }

    [[nodiscard]] bool telemetry(RemoteTelemetry& out) {
        OpCode resp_op{};
        std::vector<uint8_t> resp;
        if (!transact(routes::Telemetry, {}, resp_op, resp) || resp_op != OpCode::OK) return false;

        BufferReader reader(resp);
        uint64_t page_size = 0;
        if (!reader.readU64(page_size) ||
            !reader.readU64(out.mlock_locked_blocks) ||
            !reader.readU64(out.dump_excluded_blocks) ||
            !reader.readU64(out.mlock_degradations) ||
            !reader.readU64(out.active_vaults)) {
            return false;
        }
        out.page_size_bytes = static_cast<std::size_t>(page_size);
        return true;
    }

    bool saveNow() {
        BufferWriter w;
        w.writeString(vault_);
        OpCode resp_op{};
        std::vector<uint8_t> resp;
        return transact(routes::SaveNow, std::move(w).extract(), resp_op, resp) && resp_op == OpCode::OK;
    }

    // ------------------------------------------------------------------------
    // Overlay Vaults
    // ------------------------------------------------------------------------
    bool mountOverlay(std::string_view view, std::string_view upper, std::string_view base) {
        BufferWriter w;
        w.writeString(view);
        w.writeString(upper);
        w.writeString(base);
        OpCode resp_op{};
        std::vector<uint8_t> resp;
        return transact(routes::MountOverlay, std::move(w).extract(), resp_op, resp) &&
               resp_op == OpCode::OK;
    }

    bool unmountOverlay(std::string_view view) {
        BufferWriter w;
        w.writeString(view);
        OpCode resp_op{};
        std::vector<uint8_t> resp;
        return transact(routes::UnmountOverlay, std::move(w).extract(), resp_op, resp) &&
               resp_op == OpCode::OK;
    }

    bool mergeOverlay(std::string_view view,
                      std::string_view target = {},
                      uint64_t* merged_records = nullptr) {
        BufferWriter w;
        w.writeString(view);
        w.writeString(target);
        OpCode resp_op{};
        std::vector<uint8_t> resp;
        if (!transact(routes::MergeOverlay, std::move(w).extract(), resp_op, resp) ||
            resp_op != OpCode::OK) {
            return false;
        }
        if (merged_records != nullptr) {
            BufferReader r(resp);
            uint64_t count = 0;
            if (!r.readU64(count)) return false;
            *merged_records = count;
        }
        return true;
    }

    [[nodiscard]] bool overlayInfo(std::string_view view, OverlayInfo& out) {
        BufferWriter w;
        w.writeString(view);
        OpCode resp_op{};
        std::vector<uint8_t> resp;
        if (!transact(routes::OverlayStatus, std::move(w).extract(), resp_op, resp) ||
            resp_op != OpCode::OK) {
            return false;
        }
        BufferReader r(resp);
        uint8_t mounted = 0;
        if (!r.readU8(mounted) || !r.readString(out.view) ||
            !r.readString(out.upper) || !r.readString(out.base)) {
            return false;
        }
        out.mounted = (mounted == 1);
        return true;
    }

    // ------------------------------------------------------------------------
    // Cluster status (authenticated daemon query)
    // ------------------------------------------------------------------------
    [[nodiscard]] bool clusterStatus(vork::cluster::ClusterStatusInfo& out) {
        BufferWriter w;
        OpCode resp_op{};
        std::vector<uint8_t> resp;
        if (!transact(routes::ClusterStatus, {}, resp_op, resp) ||
            resp_op != OpCode::OK) {
            return false;
        }
        BufferReader r(resp);
        uint8_t enabled = 0;
        uint32_t peer_count = 0;
        if (!r.readU8(enabled) || !r.readString(out.node_id) ||
            !r.readString(out.bind_address) || !r.readString(out.advertise_address) ||
            !r.readU64(out.heartbeat_ms) || !r.readU64(out.suspect_timeout_ms) ||
            !r.readU64(out.dead_timeout_ms) || !r.readU32(peer_count)) {
            return false;
        }
        out.enabled = (enabled != 0);
        out.peers.clear();
        out.peers.reserve(std::min<uint32_t>(peer_count, 4096));
        for (uint32_t i = 0; i < peer_count; ++i) {
            vork::cluster::ClusterPeerInfo p;
            uint8_t state = 0;
            if (!r.readString(p.node_id) || !r.readString(p.address) ||
                !r.readU8(state) || state > 2 ||
                !r.readU64(p.incarnation) || !r.readI64(p.last_seen_ms_ago)) {
                return false;
            }
            p.state = static_cast<vork::cluster::PeerState>(state);
            out.peers.push_back(std::move(p));
        }
        if (!r.readU64(out.queued_messages) || !r.readU64(out.dropped_messages) ||
            !r.readU64(out.applied_mutations) || !r.readU64(out.ignored_mutations) ||
            !r.readU64(out.mutations_sent) || !r.readU64(out.mutations_received) ||
            !r.readU64(out.conflicts_resolved) || !r.readU64(out.anti_entropy_syncs) ||
            !r.readU64(out.replication_lag_ms) || !r.readU64(out.tracked_keys) ||
            !r.readString(out.write_mode) || !r.readU64(out.ack_timeout_ms)) {
            return false;
        }
        out.alive_peers = 0;
        out.suspect_peers = 0;
        out.dead_peers = 0;
        for (const auto& p : out.peers) {
            if (p.state == vork::cluster::PeerState::Alive) ++out.alive_peers;
            else if (p.state == vork::cluster::PeerState::Suspect) ++out.suspect_peers;
            else ++out.dead_peers;
        }
        return true;
    }

    // Trigger an immediate anti-entropy digest exchange with all alive peers.
    bool clusterSync(uint64_t* targeted_peers = nullptr) {
        OpCode resp_op{};
        std::vector<uint8_t> resp;
        if (!transact(routes::ClusterSync, {}, resp_op, resp) ||
            resp_op != OpCode::OK) {
            return false;
        }
        if (targeted_peers != nullptr) {
            BufferReader r(resp);
            uint64_t targeted = 0;
            if (!r.readU64(targeted)) return false;
            *targeted_peers = targeted;
        }
        return true;
    }

    // ------------------------------------------------------------------------
    // Verified backups, verification and hot master-key rotation
    // ------------------------------------------------------------------------
    // All three return the daemon's JSON result document in `json_out`.
    // `true` means the operation was executed and the JSON was received; check
    // `"ok":true` inside the document for the vault-level outcome.
    bool backup(std::string& json_out, const std::string& output_path = {}) {
        BufferWriter w;
        w.writeString(vault_);
        w.writeString(output_path);
        OpCode resp_op{};
        std::vector<uint8_t> resp;
        last_error_.clear();
        if (!transact(routes::VaultBackup, std::move(w).extract(), resp_op, resp)) {
            last_error_ = "backup_ipc_failed";
            return false;
        }
        if (resp_op != OpCode::OK) {
            last_error_ = (resp_op == OpCode::ERR_ACCESS) ? "access_denied"
                                                          : "backup_failed";
            return false;
        }
        BufferReader r(resp);
        return r.readString(json_out);
    }

    bool backupVerify(std::string& json_out, const std::string& path = {}) {
        BufferWriter w;
        w.writeString(vault_);
        w.writeString(path);
        OpCode resp_op{};
        std::vector<uint8_t> resp;
        last_error_.clear();
        if (!transact(routes::VaultBackupVerify, std::move(w).extract(), resp_op, resp)) {
            last_error_ = "backup_verify_ipc_failed";
            return false;
        }
        if (resp_op != OpCode::OK) {
            last_error_ = (resp_op == OpCode::ERR_ACCESS) ? "access_denied"
                                                          : "backup_verify_failed";
            return false;
        }
        BufferReader r(resp);
        return r.readString(json_out);
    }

    bool rekey(std::string& json_out,
               const std::string& new_key,
               const std::string& old_key = {},
               const std::string& safety_backup = {}) {
        BufferWriter w;
        w.writeString(vault_);
        w.writeString(new_key);
        w.writeString(safety_backup);
        w.writeString(old_key);
        OpCode resp_op{};
        std::vector<uint8_t> resp;
        last_error_.clear();
        if (!transact(routes::VaultRekey, std::move(w).extract(), resp_op, resp)) {
            last_error_ = "rekey_ipc_failed";
            return false;
        }
        if (resp_op != OpCode::OK) {
            last_error_ = (resp_op == OpCode::ERR_ACCESS) ? "access_denied"
                                                          : "rekey_failed";
            return false;
        }
        BufferReader r(resp);
        return r.readString(json_out);
    }

    [[nodiscard]] bool metrics(RemoteMetrics& out) {
        OpCode resp_op{};
        std::vector<uint8_t> resp;
        out.ipc.clear();
        if (!transact(routes::Metrics, {}, resp_op, resp) || resp_op != OpCode::OK) {
            return false;
        }
        BufferReader r(resp);
        uint32_t count = 0;
        if (!r.readU32(count) || count > 4096) return false;
        out.ipc.reserve(count);
        for (uint32_t i = 0; i < count; ++i) {
            RemoteMetric m;
            if (!r.readString(m.name) || !r.readU64(m.requests) ||
                !r.readU64(m.errors) || !r.readU64(m.mean_us) ||
                !r.readU64(m.p50_us) || !r.readU64(m.p95_us) ||
                !r.readU64(m.p99_us) || !r.readU64(m.max_us)) {
                return false;
            }
            out.ipc.push_back(std::move(m));
        }
        return true;
    }

    // ------------------------------------------------------------------------
    // Table Management
    // ------------------------------------------------------------------------
    bool createTable(std::string_view table) {
        BufferWriter w;
        w.writeString(vault_);
        w.writeString(table);
        OpCode resp_op{};
        std::vector<uint8_t> resp;
        if (!transact(routes::CreateTable, std::move(w).extract(), resp_op, resp) || resp_op != OpCode::OK) {
            return false;
        }
        BufferReader r(resp);
        uint8_t ok = 0;
        return r.readU8(ok) && ok == 1;
    }

    bool dropTable(std::string_view table) {
        BufferWriter w;
        w.writeString(vault_);
        w.writeString(table);
        OpCode resp_op{};
        std::vector<uint8_t> resp;
        if (!transact(routes::DropTable, std::move(w).extract(), resp_op, resp) || resp_op != OpCode::OK) {
            return false;
        }
        BufferReader r(resp);
        uint8_t ok = 0;
        return r.readU8(ok) && ok == 1;
    }

    [[nodiscard]] bool hasTable(std::string_view table) {
        BufferWriter w;
        w.writeString(vault_);
        w.writeString(table);
        OpCode resp_op{};
        std::vector<uint8_t> resp;
        if (!transact(routes::HasTable, std::move(w).extract(), resp_op, resp) || resp_op != OpCode::OK) {
            return false;
        }
        BufferReader r(resp);
        uint8_t ok = 0;
        return r.readU8(ok) && ok == 1;
    }

    [[nodiscard]] std::vector<std::string> tables() {
        BufferWriter w;
        w.writeString(vault_);
        OpCode resp_op{};
        std::vector<uint8_t> resp;
        std::vector<std::string> list;
        if (!transact(routes::Tables, std::move(w).extract(), resp_op, resp) || resp_op != OpCode::OK) {
            return list;
        }
        BufferReader r(resp);
        uint32_t count = 0;
        if (!r.readU32(count)) return list;
        list.reserve(count);
        for (uint32_t i = 0; i < count; ++i) {
            std::string t;
            if (!r.readString(t)) break;
            list.push_back(std::move(t));
        }
        return list;
    }

    // ------------------------------------------------------------------------
    // Multi-Table CRUD Operations (Identical signature to VorDB)
    // ------------------------------------------------------------------------
    bool put(std::string_view table, std::string_view key, const VorCell& value) {
        BufferWriter w;
        w.writeString(vault_);
        w.writeString(table);
        w.writeString(key);
        w.writeCell(value);
        OpCode resp_op{};
        std::vector<uint8_t> resp;
        last_error_.clear();
        if (transact(routes::Put, std::move(w).extract(), resp_op, resp) &&
            resp_op == OpCode::OK) {
            return true;
        }
        if (resp_op == OpCode::ERR_INTERNAL && !resp.empty()) {
            BufferReader r(resp);
            std::string message;
            if (r.readString(message)) last_error_ = std::move(message);
        }
        if (last_error_.empty()) last_error_ = "put_failed";
        return false;
    }

    bool get(std::string_view table, std::string_view key, VorCell& output) {
        BufferWriter w;
        w.writeString(vault_);
        w.writeString(table);
        w.writeString(key);
        OpCode resp_op{};
        std::vector<uint8_t> resp;
        if (!transact(routes::Get, std::move(w).extract(), resp_op, resp) || resp_op != OpCode::OK) {
            return false;
        }
        BufferReader r(resp);
        return r.readCell(output);
    }

    bool erase(std::string_view table, std::string_view key) {
        BufferWriter w;
        w.writeString(vault_);
        w.writeString(table);
        w.writeString(key);
        OpCode resp_op{};
        std::vector<uint8_t> resp;
        last_error_.clear();
        if (transact(routes::Erase, std::move(w).extract(), resp_op, resp) &&
            resp_op == OpCode::OK) {
            return true;
        }
        if (resp_op == OpCode::ERR_INTERNAL && !resp.empty()) {
            BufferReader r(resp);
            std::string message;
            if (r.readString(message)) last_error_ = std::move(message);
        }
        if (last_error_.empty()) last_error_ = "erase_failed";
        return false;
    }

    [[nodiscard]] bool contains(std::string_view key, std::string_view table = VorDB::DEFAULT_TABLE) {
        BufferWriter w;
        w.writeString(vault_);
        w.writeString(table);
        w.writeString(key);
        OpCode resp_op{};
        std::vector<uint8_t> resp;
        if (!transact(routes::Contains, std::move(w).extract(), resp_op, resp) || resp_op != OpCode::OK) {
            return false;
        }
        BufferReader r(resp);
        uint8_t ok = 0;
        return r.readU8(ok) && ok == 1;
    }

    [[nodiscard]] std::vector<std::string> keys(std::string_view table = VorDB::DEFAULT_TABLE) {
        BufferWriter w;
        w.writeString(vault_);
        w.writeString(table);
        OpCode resp_op{};
        std::vector<uint8_t> resp;
        std::vector<std::string> list;
        if (!transact(routes::Keys, std::move(w).extract(), resp_op, resp) || resp_op != OpCode::OK) {
            return list;
        }
        BufferReader r(resp);
        uint32_t count = 0;
        if (!r.readU32(count)) return list;
        list.reserve(count);
        for (uint32_t i = 0; i < count; ++i) {
            std::string k;
            if (!r.readString(k)) break;
            list.push_back(std::move(k));
        }
        return list;
    }

    [[nodiscard]] std::size_t size(std::string_view table = VorDB::DEFAULT_TABLE) {
        BufferWriter w;
        w.writeString(vault_);
        w.writeString(table);
        OpCode resp_op{};
        std::vector<uint8_t> resp;
        if (!transact(routes::Size, std::move(w).extract(), resp_op, resp) || resp_op != OpCode::OK) {
            return 0;
        }
        BufferReader r(resp);
        uint64_t n = 0;
        return r.readU64(n) ? static_cast<std::size_t>(n) : 0;
    }

    [[nodiscard]] std::size_t totalRecords() {
        return size("");
    }

    bool clear() {
        BufferWriter w;
        w.writeString(vault_);
        OpCode resp_op{};
        std::vector<uint8_t> resp;
        return transact(routes::ClearVault, std::move(w).extract(), resp_op, resp) && resp_op == OpCode::OK;
    }

    // ------------------------------------------------------------------------
    // Prefix, Range and Timeline Queries
    // ------------------------------------------------------------------------
    [[nodiscard]] std::vector<VorDB::QueryResult> scanPrefix(
        std::string_view table,
        std::string_view prefix,
        std::size_t limit = 0) {
        BufferWriter w;
        w.writeString(vault_);
        w.writeString(table);
        w.writeString(prefix);
        w.writeU32(static_cast<uint32_t>(limit));

        OpCode resp_op{};
        std::vector<uint8_t> resp;
        std::vector<VorDB::QueryResult> out;
        if (!transact(routes::ScanPrefix, std::move(w).extract(), resp_op, resp) || resp_op != OpCode::OK) {
            return out;
        }
        BufferReader r(resp);
        parseQueryResults(r, out);
        return out;
    }

    [[nodiscard]] std::vector<VorDB::QueryResult> scanRange(
        std::string_view table,
        std::string_view inclusive_start,
        std::string_view exclusive_end,
        std::size_t limit = 0) {
        BufferWriter w;
        w.writeString(vault_);
        w.writeString(table);
        w.writeString(inclusive_start);
        w.writeString(exclusive_end);
        w.writeU32(static_cast<uint32_t>(limit));

        OpCode resp_op{};
        std::vector<uint8_t> resp;
        std::vector<VorDB::QueryResult> out;
        if (!transact(routes::ScanRange, std::move(w).extract(), resp_op, resp) || resp_op != OpCode::OK) {
            return out;
        }
        BufferReader r(resp);
        parseQueryResults(r, out);
        return out;
    }

    [[nodiscard]] std::vector<VorDB::QueryResult> lastN(
        std::string_view table,
        std::size_t n) {
        BufferWriter w;
        w.writeString(vault_);
        w.writeString(table);
        w.writeU32(static_cast<uint32_t>(n));

        OpCode resp_op{};
        std::vector<uint8_t> resp;
        std::vector<VorDB::QueryResult> out;
        if (!transact(routes::LastN, std::move(w).extract(), resp_op, resp) || resp_op != OpCode::OK) {
            return out;
        }
        BufferReader r(resp);
        parseQueryResults(r, out);
        return out;
    }

    std::size_t purgeBefore(std::string_view table, int64_t timestamp_limit_ns) {
        BufferWriter w;
        w.writeString(vault_);
        w.writeString(table);
        w.writeI64(timestamp_limit_ns);

        OpCode resp_op{};
        std::vector<uint8_t> resp;
        if (!transact(routes::PurgeTtl, std::move(w).extract(), resp_op, resp) || resp_op != OpCode::OK) {
            return 0;
        }
        BufferReader r(resp);
        uint64_t n = 0;
        return r.readU64(n) ? static_cast<std::size_t>(n) : 0;
    }

    // Convenience overloads on DEFAULT_TABLE
    bool put(const std::string& key, const VorCell& value) {
        return put(VorDB::DEFAULT_TABLE, key, value);
    }

    bool get(const std::string& key, VorCell& output) {
        return get(VorDB::DEFAULT_TABLE, key, output);
    }

    bool erase(const std::string& key) {
        return erase(VorDB::DEFAULT_TABLE, key);
    }
};

} // namespace vork::ipc
