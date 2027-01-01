#include "vork/core/platform.hpp"
#include "vork/cluster/membership.hpp"
#include "vork/cluster/replicator.hpp"
#include "vork/db/overlay.hpp"
#include "vork/db/vordb.hpp"
#include "vork/db/wal.hpp"
#include "vork/core/metrics.hpp"
#include "vork/fs/config.hpp"
#include "vork/fs/vault.hpp"
#include "vork/ipc/protocol.hpp"
#include "vork/storage/backup.hpp"
#include "vork/storage/master_key.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <vector>

namespace fs_std = std::filesystem;
using namespace vork;
using namespace vork::ipc;

namespace {

constexpr int MAX_ACTIVE_CLIENTS = 128;
constexpr std::chrono::milliseconds CLIENT_TIMEOUT{15000};

std::atomic<bool> g_running{true};

void signalHandler() noexcept {
    g_running.store(false, std::memory_order_release);
}

struct OverlayStatus {
    bool mounted{false};
    std::string view;
    std::string upper;
    std::string base;
};

struct ManagedVault {
    VorDB db; // standalone vault or overlay upper layer
    std::shared_ptr<VorDB> base;
    std::unique_ptr<OverlayDB> overlay;
    db::WriteAheadLog wal;
    fs_std::path file_path;
    fs_std::path wal_path;
    std::string view_name;
    std::string upper_name;
    std::string base_name;
    std::mutex op_mtx; // serializes mutations, WAL appends, saves and merges
    std::atomic<bool> dirty{false};
    storage::MasterKey master_key;
    bool use_master_key{false};
    bool load_failed{false};

    [[nodiscard]] bool isOverlay() const noexcept { return overlay != nullptr; }
};

void replaceDbContents(const VorDB& src, VorDB& dst) {
    dst.clear();
    for (const auto& table : src.tables()) {
        auto rows = src.scanRange(table, "", "", 0, OutputPort::AuditExport);
        if (rows.empty()) {
            (void)dst.createTable(table);
            continue;
        }
        for (const auto& row : rows) {
            (void)dst.putWithTimestamp(table, row.key, row.value,
                                       row.timestamp_ns, InputPort::IngestBinary);
        }
    }
}

class VaultManager {
private:
    fs_std::path data_dir_;
    storage::MasterKey master_key_;
    bool has_master_key_{false};
    mutable std::shared_mutex mtx_map_;
    std::unordered_map<std::string, std::shared_ptr<ManagedVault>> vaults_;

    [[nodiscard]] static std::string buildInternalKey([[maybe_unused]] std::string_view subject,
                                                      std::string_view name) {
        return std::string(name);
    }

    [[nodiscard]] bool nameReservedLocked(std::string_view name,
                                          std::string_view except_view) const {
        for (const auto& [key, vault] : vaults_) {
            if (key == except_view) continue;
            if (key == name) return true;
            if (!vault->base_name.empty() && vault->base_name == name) return true;
            if (!vault->upper_name.empty() && vault->upper_name == name) return true;
        }
        return false;
    }

    [[nodiscard]] const storage::MasterKey* masterKeyPtr() const noexcept {
        return has_master_key_ ? &master_key_ : nullptr;
    }

    void applyMasterKey(ManagedVault& vault) const {
        if (has_master_key_) {
            vault.master_key = master_key_;
            vault.use_master_key = true;
        }
    }

    std::shared_ptr<ManagedVault> loadUpperVault(const fs_std::path& data_dir,
                                                 std::string_view upper) {
        auto vault = std::make_shared<ManagedVault>();
        applyMasterKey(*vault);
        vault->file_path = data_dir / (std::string(upper) + ".k");
        vault->wal_path  = data_dir / (std::string(upper) + ".w");
        vault->upper_name = std::string(upper);

        if (fs_std::exists(vault->file_path)) {
            if (!fs::KFileVault::loadDB(vault->db, vault->file_path.string(), masterKeyPtr())) {
                vault->load_failed = true;
                std::cerr << "[vorkd] Warning: failed to load " << vault->file_path
                          << ", starting with an empty upper layer.\n";
                vault->db.clear();
            } else {
                std::cout << "[vorkd] Upper layer loaded: " << vault->file_path.filename()
                          << " (" << vault->db.totalRecords() << " records)\n";
            }
        }
        if (fs_std::exists(vault->wal_path)) {
            std::size_t recovered = db::WriteAheadLog::replay(vault->wal_path, vault->db);
            if (recovered > 0) {
                std::cout << "[vorkd] WAL replayed (" << vault->wal_path.filename()
                          << "): " << recovered << " operation(s) applied.\n";
                vault->dirty.store(true, std::memory_order_release);
            }
        }
        vault->wal.configure(vault->wal_path, true);
        return vault;
    }

    static bool saveManaged(ManagedVault& vault, bool force) {
        if (!force && !vault.dirty.load(std::memory_order_acquire)) return true;
        const storage::MasterKey* key =
            vault.use_master_key ? &vault.master_key : nullptr;
        if (fs::KFileVault::saveDB(vault.db, vault.file_path.string(), key)) {
            vault.wal.truncate();
            vault.dirty.store(false, std::memory_order_release);
            return true;
        }
        vault.dirty.store(true, std::memory_order_release);
        std::cerr << "[vorkd] Error saving " << vault.file_path << "\n";
        return false;
    }

public:
    explicit VaultManager(fs_std::path data_dir,
                          const storage::MasterKey* master_key = nullptr)
        : data_dir_(std::move(data_dir)) {
        if (master_key != nullptr && master_key->isSet()) {
            master_key_ = *master_key;
            has_master_key_ = true;
        }
        std::error_code ec;
        fs_std::create_directories(data_dir_, ec);
        fs_std::permissions(data_dir_,
                            fs_std::perms::owner_all | fs_std::perms::group_read | fs_std::perms::group_exec,
                            fs_std::perm_options::replace, ec);
    }

    ~VaultManager() { master_key_.clear(); }

    [[nodiscard]] const storage::MasterKey* masterKey() const noexcept {
        return masterKeyPtr();
    }
    [[nodiscard]] const fs_std::path& dataDir() const noexcept { return data_dir_; }

    // Gets (or loads/rebuilds .k + .w on demand) the vault for an identity and name
    [[nodiscard]] std::shared_ptr<ManagedVault> getOrCreate(std::string_view subject,
                                                            std::string_view name) {
        if (!isValidVaultName(name)) return nullptr;
        std::string internal_key = buildInternalKey(subject, name);

        {
            std::shared_lock lock(mtx_map_);
            if (auto it = vaults_.find(internal_key); it != vaults_.end()) {
                return it->second;
            }
        }

        std::unique_lock lock(mtx_map_);
        if (auto it = vaults_.find(internal_key); it != vaults_.end()) {
            return it->second;
        }
        if (nameReservedLocked(internal_key, internal_key)) return nullptr;

        auto vault = std::make_shared<ManagedVault>();
        applyMasterKey(*vault);
        vault->file_path = data_dir_ / (internal_key + ".k");
        vault->wal_path  = data_dir_ / (internal_key + ".w");
        vault->view_name = internal_key;
        vault->upper_name = internal_key;

        if (fs_std::exists(vault->file_path)) {
            if (!fs::KFileVault::loadDB(vault->db, vault->file_path.string(), masterKeyPtr())) {
                vault->load_failed = true;
                std::cerr << "[vorkd] Warning: failed to load " << vault->file_path
                          << ", starting with an empty vault.\n";
            } else {
                std::cout << "[vorkd] Vault loaded: " << vault->file_path.filename()
                          << " (" << vault->db.totalRecords() << " records)\n";
            }
        }

        // Power-loss recovery: replay operations from the .w journal if present
        if (fs_std::exists(vault->wal_path)) {
            std::size_t recovered = db::WriteAheadLog::replay(vault->wal_path, vault->db);
            if (recovered > 0) {
                std::cout << "[vorkd] WAL replayed (" << vault->wal_path.filename()
                          << "): " << recovered << " operation(s) applied.\n";
                vault->dirty.store(true, std::memory_order_release);
            }
        }

        vault->wal.configure(vault->wal_path, true);
        vaults_[internal_key] = vault;
        return vault;
    }

    bool mountOverlay(std::string_view view,
                      std::string_view upper,
                      std::string_view base) {
        if (!isValidVaultName(view) || !isValidVaultName(upper) || !isValidVaultName(base)) {
            return false;
        }
        if (upper == base || view == base) return false;

        std::unique_lock lock(mtx_map_);
        if (vaults_.contains(std::string(view))) return false;
        if (vaults_.contains(std::string(base))) return false;
        if (upper != view && vaults_.contains(std::string(upper))) return false;
        if (nameReservedLocked(view, view) || nameReservedLocked(upper, view) ||
            nameReservedLocked(base, view)) {
            return false;
        }

        const fs_std::path base_path = data_dir_ / (std::string(base) + ".k");
        if (!fs_std::exists(base_path)) {
            std::cerr << "[vorkd] Overlay mount failed: base vault missing: " << base_path << "\n";
            return false;
        }
        auto base_db = std::make_shared<VorDB>();
        if (!fs::KFileVault::loadDB(*base_db, base_path.string(), masterKeyPtr())) {
            std::cerr << "[vorkd] Overlay mount failed: cannot load base vault: " << base_path << "\n";
            return false;
        }
        const fs_std::path base_wal = data_dir_ / (std::string(base) + ".w");
        if (fs_std::exists(base_wal)) {
            // Replay the base WAL in memory only; never truncate or mutate base files.
            (void)db::WriteAheadLog::replay(base_wal, *base_db);
        }

        auto vault = loadUpperVault(data_dir_, upper);
        vault->view_name = std::string(view);
        vault->upper_name = std::string(upper);
        vault->base_name = std::string(base);
        vault->base = std::move(base_db);
        vault->overlay = std::make_unique<OverlayDB>(vault->db, *vault->base);
        vaults_[std::string(view)] = vault;
        std::cout << "[vorkd] Overlay mounted: " << view << " (upper=" << upper
                  << ", base=" << base << ")\n";
        return true;
    }

    bool unmountOverlay(std::string_view view) {
        std::unique_lock lock(mtx_map_);
        auto it = vaults_.find(std::string(view));
        if (it == vaults_.end() || !it->second->isOverlay()) return false;
        std::lock_guard op_guard(it->second->op_mtx);
        if (!it->second->dirty.load(std::memory_order_acquire) &&
            !fs_std::exists(it->second->file_path)) {
            // Nothing to persist yet.
        } else if (!saveManaged(*it->second, true)) {
            return false;
        }
        it->second->wal.close();
        vaults_.erase(it);
        return true;
    }

    [[nodiscard]] bool overlayInfo(std::string_view view, OverlayStatus& out) const {
        std::shared_lock lock(mtx_map_);
        auto it = vaults_.find(std::string(view));
        out = OverlayStatus{};
        out.view = std::string(view);
        if (it == vaults_.end() || !it->second->isOverlay()) return true;
        out.mounted = true;
        out.upper = it->second->upper_name;
        out.base = it->second->base_name;
        return true;
    }

    bool mergeOverlay(std::string_view view,
                      std::string_view target_in,
                      uint64_t& merged_records) {
        if (target_in.size() > 0 && !isValidVaultName(target_in)) return false;

        std::unique_lock lock(mtx_map_);
        auto it = vaults_.find(std::string(view));
        if (it == vaults_.end() || !it->second->isOverlay()) return false;
        auto& vault = *it->second;
        std::lock_guard op_guard(vault.op_mtx);

        VorDB merged;
        vault.overlay->materialize(merged);
        merged_records = static_cast<uint64_t>(merged.totalRecords());

        const std::string upper = vault.upper_name;
        const std::string base = vault.base_name;
        std::string target = target_in.empty() ? upper : std::string(target_in);

        if (target == view && view != upper) {
            // Target alias for the mounted view: materialize into its upper layer.
            target = upper;
        }

        if (target == base) {
            // Controlled promotion: replace base atomically, then clear upper.
            if (!fs::KFileVault::saveDB(merged, (data_dir_ / base).string(), masterKeyPtr())) return false;
            std::error_code wal_ec;
            fs_std::remove(data_dir_ / (base + ".w"), wal_ec);
            replaceDbContents(merged, *vault.base);
            vault.db.clear();
            const storage::MasterKey* upper_key =
                vault.use_master_key ? &vault.master_key : masterKeyPtr();
            if (!fs::KFileVault::saveDB(vault.db, vault.file_path.string(), upper_key)) return false;
            if (!vault.wal.truncate()) return false;
            vault.dirty.store(false, std::memory_order_release);
            return true;
        }

        if (target == upper) {
            const storage::MasterKey* upper_key =
                vault.use_master_key ? &vault.master_key : masterKeyPtr();
            if (!fs::KFileVault::saveDB(merged, vault.file_path.string(), upper_key)) return false;
            replaceDbContents(merged, vault.db);
            if (!vault.wal.truncate()) return false;
            // Detach: the view now resolves directly to the standalone upper layer.
            vault.overlay.reset();
            vault.base.reset();
            vault.base_name.clear();
            vault.dirty.store(false, std::memory_order_release);
            return true;
        }

        // Standalone snapshot into a different, non-mounted vault name.
        if (!isValidVaultName(target)) return false;
        if (vaults_.contains(target)) return false;
        if (nameReservedLocked(target, view)) return false;
        return fs::KFileVault::saveDB(merged, (data_dir_ / target).string(), masterKeyPtr());
    }

    [[nodiscard]] std::string vaultName(const ManagedVault& vault) const {
        return vault.view_name.empty() ? vault.upper_name : vault.view_name;
    }

    // Builds a standalone, optionally encrypted .k byte stream from live state.
    // Takes only the DB shared lock for a regular vault so readers are never
    // blocked by an online backup.
    bool snapshotVault(ManagedVault& vault,
                       std::vector<uint8_t>& payload,
                       std::string* error = nullptr) {
        std::vector<uint8_t> inner;
        if (vault.isOverlay()) {
            VorDB merged;
            {
                // Serialize overlay reads only long enough to freeze the merged
                // view; serialization and encryption happen outside op_mtx.
                std::lock_guard guard(vault.op_mtx);
                vault.overlay->materialize(merged);
            }
            inner = merged.packDB();
        } else {
            inner = vault.db.packDB();
        }
        if (vault.use_master_key && vault.master_key.isSet()) {
            return storage::sealVaultPayload(inner, vault.master_key, payload, error);
        }
        payload = std::move(inner);
        return true;
    }

    bool backupVault(ManagedVault& vault,
                     const std::string& output_path,
                     storage::BackupResult& out,
                     std::string* error = nullptr) {
        std::vector<uint8_t> payload;
        if (!snapshotVault(vault, payload, error)) {
            out = storage::BackupResult{};
            out.vault = vaultName(vault);
            out.error = error && !error->empty() ? *error : "vault snapshot failed";
            return false;
        }
        std::string target = output_path;
        if (target.empty()) {
            const auto now_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                    std::chrono::system_clock::now().time_since_epoch())
                                    .count();
            std::filesystem::path backup_dir = data_dir_ / "backups";
            target = (backup_dir / (vaultName(vault) + "-backup-" +
                                    std::to_string(now_ns) + ".k")).string();
        }
        storage::BackupOptions options;
        options.output_path = target;
        const storage::MasterKey* key =
            vault.use_master_key ? &vault.master_key : nullptr;
        return storage::writeBackupPayload(
            std::span<const uint8_t>(payload.data(), payload.size()),
            vaultName(vault), target, key, out, options, error);
    }

    bool verifyVault(ManagedVault& vault,
                     const std::string& path,
                     storage::VerifyResult& out,
                     std::string* error = nullptr) {
        if (vault.load_failed) {
            out = storage::VerifyResult{};
            out.path = path.empty() ? vault.file_path.string() : path;
            out.vault = vaultName(vault);
            out.error = "active vault could not be decrypted with the configured master key";
            if (error) *error = out.error;
            return false;
        }
        if (!path.empty()) {
            const storage::MasterKey* key =
                vault.use_master_key ? &vault.master_key : masterKeyPtr();
            return storage::verifyBackupFile(path, key, out, error);
        }
        std::vector<uint8_t> payload;
        if (!snapshotVault(vault, payload, error)) {
            out = storage::VerifyResult{};
            out.path = vault.file_path.string();
            out.vault = vaultName(vault);
            out.error = error && !error->empty() ? *error : "vault snapshot failed";
            return false;
        }
        const storage::MasterKey* key =
            vault.use_master_key ? &vault.master_key : nullptr;
        const bool ok = storage::verifyVaultBytes(
            std::span<const uint8_t>(payload.data(), payload.size()), key, out, error);
        out.path = vault.file_path.string();
        out.vault = vaultName(vault);
        if (out.created_at.empty()) {
            const auto now = std::chrono::system_clock::now().time_since_epoch();
            out.created_at_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(now).count();
            out.created_at = storage::formatTimestampUtc(out.created_at_ns);
        }
        return ok;
    }

    bool rekeyVault(ManagedVault& vault,
                    std::string_view new_key_text,
                    const std::string& safety_backup,
                    std::string_view old_key_text,
                    storage::RekeyResult& out,
                    std::string* error = nullptr) {
        out = storage::RekeyResult{};
        out.vault = vaultName(vault);
        out.path = vault.file_path.string();
        auto fail = [&](std::string msg) {
            out.ok = false;
            out.error = msg;
            if (error) *error = msg;
            return false;
        };

        if (vault.isOverlay()) return fail("cannot rekey an overlay view");
        auto new_key = storage::parseMasterKey(new_key_text);
        if (!new_key || !new_key->isSet()) return fail("new master key is empty or invalid");
        if (!old_key_text.empty()) {
            auto old_key = storage::parseMasterKey(old_key_text);
            if (!old_key) return fail("old master key is invalid");
            if (!vault.use_master_key ||
                !storage::constantTimeEqual(*old_key, vault.master_key)) {
                return fail("old master key does not match the active vault key");
            }
        }
        if (vault.use_master_key && storage::constantTimeEqual(*new_key, vault.master_key)) {
            return fail("new master key must differ from the current key");
        }

        std::lock_guard guard(vault.op_mtx);
        std::vector<uint8_t> inner = vault.db.packDB();
        const auto now_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                std::chrono::system_clock::now().time_since_epoch())
                                .count();

        if (!safety_backup.empty()) {
            std::string backup_path = safety_backup;
            if (backup_path == "true" || backup_path == "auto" || backup_path == "1") {
                backup_path = (data_dir_ / "backups" /
                               (vaultName(vault) + "-pre-rekey-" +
                                std::to_string(now_ns) + ".k")).string();
            }
            std::vector<uint8_t> old_payload;
            const storage::MasterKey* old_key_ptr = nullptr;
            if (vault.use_master_key && vault.master_key.isSet()) {
                if (!storage::sealVaultPayload(inner, vault.master_key, old_payload, error)) {
                    return fail(error && !error->empty() ? *error : "safety backup failed");
                }
                old_key_ptr = &vault.master_key;
            } else {
                old_payload = inner;
            }
            storage::BackupOptions backup_options;
            backup_options.output_path = backup_path;
            storage::BackupResult br;
            if (!storage::writeBackupPayload(
                    std::span<const uint8_t>(old_payload.data(), old_payload.size()),
                    vaultName(vault), backup_path, old_key_ptr, br, backup_options, error)) {
                out.error = br.error.empty() ? "safety backup failed" : br.error;
                if (error && error->empty()) *error = out.error;
                return false;
            }
            out.safety_backup_created = true;
            out.safety_backup_path = br.path;
            out.safety_backup_manifest_path = br.manifest_path;
        }

        std::vector<uint8_t> sealed;
        if (!storage::sealVaultPayload(inner, *new_key, sealed, error)) {
            return fail(error && !error->empty() ? *error : "failed to re-encrypt vault");
        }
        storage::VerifyResult staged;
        std::string staged_error;
        if (!storage::replaceVaultFileVerified(vault.file_path, sealed, *new_key,
                                               staged, &staged_error)) {
            return fail(staged_error.empty() ? "rekey verification failed" : staged_error);
        }
        const bool wal_ok = vault.wal.truncate();
        vault.master_key = *new_key;
        vault.use_master_key = true;
        vault.load_failed = false;
        vault.dirty.store(false, std::memory_order_release);
        new_key->clear();

        out.ok = true;
        out.new_fingerprint = storage::masterKeyFingerprint(vault.master_key);
        out.size_bytes = sealed.size();
        out.table_count = staged.table_count;
        out.key_count = staged.key_count;
        out.tombstone_count = staged.tombstone_count;
        out.created_at_ns = now_ns;
        out.created_at = storage::formatTimestampUtc(now_ns);
        if (!wal_ok) {
            std::cerr << "[vorkd] Warning: vault rekeyed but WAL truncate failed\n";
        }
        return true;
    }

    // Persists only modified vaults (dirty == true) to disk and compacts their .w
    std::size_t saveDirty(bool force_all = false) {
        std::vector<std::shared_ptr<ManagedVault>> list;
        {
            std::shared_lock lock(mtx_map_);
            list.reserve(vaults_.size());
            for (const auto& [_, ptr] : vaults_) {
                list.push_back(ptr);
            }
        }

        std::size_t saved = 0;
        for (const auto& v : list) {
            std::lock_guard op_guard(v->op_mtx);
            bool was_dirty = v->dirty.load(std::memory_order_acquire);
            if (was_dirty || force_all) {
                if (saveManaged(*v, true)) saved++;
            }
        }
        return saved;
    }

    bool saveNow(ManagedVault& vault) {
        std::lock_guard op_guard(vault.op_mtx);
        return saveManaged(vault, true);
    }

    [[nodiscard]] std::size_t activeVaultCount() const {
        std::shared_lock lock(mtx_map_);
        return vaults_.size();
    }
};

class ClusterService {
public:
    ClusterService(cluster::ClusterConfig config, VaultManager& manager)
        : config_(std::move(config)), manager_(manager) {}

    ~ClusterService() { stop(); }

    ClusterService(const ClusterService&) = delete;
    ClusterService& operator=(const ClusterService&) = delete;

    bool start(std::string* error) {
        if (!config_.enabled) {
            enabled_.store(false, std::memory_order_release);
            return true;
        }
        auto node = std::make_unique<cluster::ClusterNode>(config_);
        auto replicator = std::make_unique<cluster::Replicator>(
            config_.node_id,
            config_.write_mode,
            config_.ack_timeout,
            config_.tombstone_ttl,
            [this](const cluster::ReplicaMutation& mutation) { return applyRemote(mutation); },
            [this]() -> std::vector<std::string> {
                return node_ ? node_->alivePeerIds() : std::vector<std::string>{};
            },
            [this](std::string_view peer, std::span<const std::uint8_t> payload) {
                return node_ && node_->sendToPeer(peer, payload);
            },
            [this]() -> std::size_t {
                return node_ ? node_->memberCount() : 1;
            });
        node->setFrameHandler(
            [this](std::string_view from_peer, std::span<const std::uint8_t> frame) {
                if (replicator_) (void)replicator_->handleFrame(from_peer, frame);
            });
        node->setPeerAliveHandler([this](std::string_view peer_id) {
            if (replicator_) replicator_->onPeerAlive(peer_id);
        });
        node_ = std::move(node);
        replicator_ = std::move(replicator);
        if (!node_->start(error)) {
            replicator_.reset();
            node_.reset();
            return false;
        }
        enabled_.store(true, std::memory_order_release);
        startSyncThread();
        return true;
    }

    void stop() {
        enabled_.store(false, std::memory_order_release);
        stopSyncThread();
        if (node_) node_->stop();
        replicator_.reset();
        node_.reset();
    }

    [[nodiscard]] bool enabled() const noexcept {
        return enabled_.load(std::memory_order_acquire);
    }

    bool recordLocalPut(std::string_view vault, std::string_view table,
                        std::string_view key, const VorCell& value,
                        std::string* error = nullptr) {
        if (error) error->clear();
        if (!enabled() || !replicator_) return true;
        return replicator_->recordLocalPut(vault, table, key, value, error);
    }

    bool recordLocalErase(std::string_view vault, std::string_view table,
                          std::string_view key, std::string* error = nullptr) {
        if (error) error->clear();
        if (!enabled() || !replicator_) return true;
        return replicator_->recordLocalErase(vault, table, key, error);
    }

    // Stage local mutation ordering under the caller's vault lock, then
    // dispatch (encode/send/quorum wait) after releasing it.
    bool stageLocalPut(std::string_view vault, std::string_view table,
                       std::string_view key, const VorCell& value,
                       cluster::LocalMutation& out) {
        if (!enabled() || !replicator_) return false;
        out = replicator_->stageLocalPut(vault, table, key, value);
        return true;
    }

    bool stageLocalErase(std::string_view vault, std::string_view table,
                         std::string_view key, cluster::LocalMutation& out) {
        if (!enabled() || !replicator_) return false;
        out = replicator_->stageLocalErase(vault, table, key);
        return true;
    }

    bool dispatchLocal(cluster::LocalMutation staged,
                       std::string* error = nullptr) {
        if (error) error->clear();
        if (!enabled() || !replicator_) return true;
        return replicator_->dispatchLocal(std::move(staged), error);
    }

    bool triggerSync(std::uint64_t& targeted_peers) {
        targeted_peers = 0;
        if (!enabled() || !replicator_) return false;
        targeted_peers = static_cast<std::uint64_t>(replicator_->triggerAntiEntropy());
        return true;
    }

    [[nodiscard]] cluster::ClusterStatusInfo status() const {
        cluster::ClusterStatusInfo info{};
        if (!enabled() || !node_) return info;
        info = node_->status();
        if (replicator_) {
            const auto stats = replicator_->stats();
            info.applied_mutations = stats.applied;
            info.ignored_mutations = stats.ignored;
            info.mutations_sent = stats.mutations_sent;
            info.mutations_received = stats.mutations_received;
            info.conflicts_resolved = stats.conflicts_resolved;
            info.anti_entropy_syncs = stats.anti_entropy_syncs;
            info.replication_lag_ms = stats.replication_lag_ms;
            info.tracked_keys = static_cast<std::uint64_t>(replicator_->trackedKeys());
        }
        return info;
    }

private:
    void startSyncThread() {
        const auto interval = config_.sync_interval;
        if (interval.count() <= 0) return;
        sync_running_.store(true, std::memory_order_release);
        sync_thread_ = std::thread([this, interval] {
            std::unique_lock lock(sync_mtx_);
            while (sync_running_.load(std::memory_order_acquire)) {
                if (sync_cv_.wait_for(lock, interval, [&] {
                        return !sync_running_.load(std::memory_order_acquire);
                    })) {
                    break;
                }
                lock.unlock();
                if (replicator_) (void)replicator_->triggerAntiEntropy();
                lock.lock();
            }
        });
    }

    void stopSyncThread() {
        sync_running_.store(false, std::memory_order_release);
        sync_cv_.notify_all();
        if (sync_thread_.joinable()) sync_thread_.join();
    }

    bool applyRemote(const cluster::ReplicaMutation& mutation) {
        auto vault = manager_.getOrCreate("", mutation.vault);
        if (!vault) return false;
        std::lock_guard guard(vault->op_mtx);
        if (replicator_ &&
            !replicator_->isCurrentVersion(mutation.vault, mutation.table,
                                           mutation.key, mutation.version)) {
            return false;
        }
        if (mutation.op == cluster::ReplicaOp::Put) {
            const auto ts = static_cast<int64_t>(mutation.version.physical_ns);
            const bool ok = vault->db.putWithTimestamp(
                mutation.table, mutation.key, mutation.value, ts,
                InputPort::IngestBinary);
            if (!ok) return false;
            vault->wal.recordPut(mutation.table, mutation.key, mutation.value);
            vault->dirty.store(true, std::memory_order_release);
            return true;
        }
        bool erased = false;
        if (vault->isOverlay()) {
            erased = vault->overlay->erase(mutation.table, mutation.key);
            if (erased) {
                VorCell ignored;
                const bool tombstone =
                    vault->db.lookup(mutation.table, mutation.key, ignored,
                                     OutputPort::AuditExport) ==
                    VorDB::LookupState::Tombstone;
                if (tombstone) vault->wal.recordTombstoneKey(mutation.table, mutation.key);
                else vault->wal.recordErase(mutation.table, mutation.key);
            }
        } else {
            erased = vault->db.erase(mutation.table, mutation.key);
            if (erased) vault->wal.recordErase(mutation.table, mutation.key);
        }
        if (erased) vault->dirty.store(true, std::memory_order_release);
        return true;
    }

    cluster::ClusterConfig config_;
    VaultManager& manager_;
    std::unique_ptr<cluster::ClusterNode> node_;
    std::unique_ptr<cluster::Replicator> replicator_;
    std::atomic<bool> enabled_{false};
    std::atomic<bool> sync_running_{false};
    std::mutex sync_mtx_;
    std::condition_variable sync_cv_;
    std::thread sync_thread_;
};

// Optional ACL by peer identity (PeerIdentity::subject).
// POSIX: uid:<n> (historical numeric lines <n> are also accepted).
// Windows: sid:S-1-5-... (numeric lines are rejected).
// Per-line format: <subject> = <vault>:rw|<vault>:ro[, ...] or <subject> = * [:rw|:ro]
class VaultAcl {
public:
    static constexpr uint8_t ReadBit  = 1u << 0;
    static constexpr uint8_t WriteBit = 1u << 1;
    static constexpr uint8_t ReadWriteBits = static_cast<uint8_t>(ReadBit | WriteBit);

    struct Permission {
        uint8_t bits{0};

        [[nodiscard]] constexpr bool allows(uint8_t required) const noexcept {
            return (bits & required) == required;
        }
    };

private:
    bool active_{false};
    std::unordered_map<std::string, std::unordered_map<std::string, Permission>> rules_;
    std::unordered_map<std::string, Permission> wildcards_;

    static std::string_view trim(std::string_view sv) noexcept {
        while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) sv.remove_prefix(1);
        while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) sv.remove_suffix(1);
        return sv;
    }

    static bool normalizeSubject(std::string_view text, std::string& output) {
        if (text.empty()) return false;
#if defined(_WIN32)
        // On Windows only the SID emitted by peer_identity is allowed; never a numeric UID.
        if (text.size() <= 4 || text.substr(0, 4) != "sid:") return false;
        output = std::string(text);
        return true;
#else
        if (text.substr(0, 4) == "uid:") {
            const std::string_view number = text.substr(4);
            if (number.empty()) return false;
            for (char c : number) {
                if (!std::isdigit(static_cast<unsigned char>(c))) return false;
            }
            output = std::string(text);
            return true;
        }
        for (char c : text) {
            if (!std::isdigit(static_cast<unsigned char>(c))) return false;
        }
        output = "uid:" + std::string(text);
        return true;
#endif
    }

    static bool parseMode(std::string_view mode, Permission& out) noexcept {
        if (mode == "rw" || mode == "*") {
            out = Permission{ReadWriteBits};
            return true;
        }
        if (mode == "ro") {
            out = Permission{ReadBit};
            return true;
        }
        return false;
    }

    static void merge(Permission& dest, Permission src) noexcept {
        dest.bits = static_cast<uint8_t>(dest.bits | src.bits);
    }

public:
    [[nodiscard]] bool isActive() const noexcept { return active_; }
    [[nodiscard]] std::size_t identityCount() const noexcept {
        return rules_.size() + wildcards_.size();
    }

    static std::optional<VaultAcl> load(const std::string& path) {
        std::string source;
        std::string load_error;
        if (!vork::fs::ConfigFile::loadTextAuto(path, source, nullptr, &load_error)) {
            std::cerr << "[vorkd] Could not open --acl-file: " << path;
            if (!load_error.empty()) std::cerr << " (" << load_error << ")";
            std::cerr << "\n";
            return std::nullopt;
        }

        VaultAcl acl;
        acl.active_ = true;
        std::istringstream ifs(source);
        std::string line;
        std::size_t line_number = 0;
        while (std::getline(ifs, line)) {
            ++line_number;
            const std::string_view sv = trim(line);
            if (sv.empty() || sv.front() == '#') continue;

            const auto eq = sv.find('=');
            if (eq == std::string_view::npos) {
                std::cerr << "[vorkd] ACL " << path << ":" << line_number << " -> invalid line\n";
                continue;
            }
            const std::string_view lhs = trim(sv.substr(0, eq));
            std::string subject;
            if (!normalizeSubject(lhs, subject)) {
                std::cerr << "[vorkd] ACL " << path << ":" << line_number
#if defined(_WIN32)
                          << " -> invalid SID (expected sid:S-1-5-...)\n";
#else
                          << " -> invalid UID (expected uid:<n> or <n>)\n";
#endif
                continue;
            }

            std::string_view rhs = trim(sv.substr(eq + 1));
            if (rhs == "*") {
                merge(acl.wildcards_[subject], Permission{ReadWriteBits});
                continue;
            }

            bool any_valid = false;
            std::size_t start = 0;
            while (start < rhs.size()) {
                std::size_t comma = rhs.find(',', start);
                if (comma == std::string_view::npos) comma = rhs.size();
                const std::string_view entry = trim(rhs.substr(start, comma - start));
                start = comma + 1;
                if (entry.empty()) continue;

                const auto colon = entry.find(':');
                const std::string_view name = trim(entry.substr(0, colon));
                const std::string_view mode = (colon == std::string_view::npos)
                                                  ? std::string_view("rw")
                                                  : trim(entry.substr(colon + 1));
                Permission permission{};
                if (!parseMode(mode, permission) || (name != "*" && !isValidVaultName(name))) {
                    std::cerr << "[vorkd] ACL " << path << ":" << line_number
                              << " -> ignored entry: " << entry << "\n";
                    continue;
                }
                if (name == "*") {
                    merge(acl.wildcards_[subject], permission);
                } else {
                    merge(acl.rules_[subject][std::string(name)], permission);
                }
                any_valid = true;
            }
            if (!any_valid) {
                std::cerr << "[vorkd] ACL " << path << ":" << line_number
                          << " -> no valid entries for identity " << subject << "\n";
            }
        }
        security::secureZeroRAM(source.data(), source.size());
        return acl;
    }

    [[nodiscard]] bool allows(std::string_view subject, std::string_view vault,
                              uint8_t required_mask) const noexcept {
        if (!active_) return true;
        const auto it = rules_.find(std::string(subject));
        if (it != rules_.end()) {
            if (const auto b = it->second.find(std::string(vault)); b != it->second.end()) {
                return b->second.allows(required_mask);
            }
        }
        if (const auto wc = wildcards_.find(std::string(subject)); wc != wildcards_.end()) {
            return wc->second.allows(required_mask);
        }
        return false;
    }

    [[nodiscard]] bool allows(std::string_view subject, std::string_view vault,
                              RouteCode route) const noexcept {
        uint8_t required = ReadBit;
        if (route.isWrite()) required = static_cast<uint8_t>(required | WriteBit);
        return allows(subject, vault, required);
    }
};

bool readExact(platform::SocketHandle fd, void* dst, std::size_t len) noexcept {
    if (len == 0) return true;
    return platform::recv_all(
        fd, std::span<std::uint8_t>(static_cast<std::uint8_t*>(dst), len));
}

bool writeExact(platform::SocketHandle fd, const void* src, std::size_t len) noexcept {
    if (len == 0) return true;
    return platform::send_all(
        fd, std::span<const std::uint8_t>(static_cast<const std::uint8_t*>(src), len));
}

bool sendResponse(platform::SocketHandle fd, uint8_t version, OpCode status, uint32_t seq_id,
                  const std::vector<uint8_t>& payload = {}) {
    const auto header = KIPCHeader::forStatus(version, status, seq_id,
                                              static_cast<uint32_t>(payload.size()));
    auto header_bytes = header.serialize();

    if (!writeExact(fd, header_bytes.data(), header_bytes.size())) return false;
    if (!payload.empty() && !writeExact(fd, payload.data(), payload.size())) return false;
    return true;
}

std::string routeMetricName(RouteCode route) {
    const auto op = route.toOpCode();
    if (!op) return "UNKNOWN";
    switch (*op) {
        case OpCode::PING: return "PING";
        case OpCode::PUT: return "PUT";
        case OpCode::GET: return "GET";
        case OpCode::ERASE: return "DEL";
        case OpCode::CONTAINS: return "CONTAINS";
        case OpCode::KEYS: return "KEYS";
        case OpCode::SIZE: return "SIZE";
        case OpCode::SCAN_PREFIX:
        case OpCode::SCAN_RANGE:
        case OpCode::LAST_N: return "SCAN";
        case OpCode::PURGE_TTL: return "PURGE_TTL";
        case OpCode::CREATE_TABLE: return "CREATE_TABLE";
        case OpCode::DROP_TABLE: return "DROP_TABLE";
        case OpCode::HAS_TABLE: return "HAS_TABLE";
        case OpCode::TABLES: return "TABLES";
        case OpCode::CLEAR_VAULT: return "CLEAR_VAULT";
        case OpCode::SAVE_NOW: return "SAVE_NOW";
        case OpCode::TELEMETRY: return "TELEMETRY";
        case OpCode::MOUNT_OVERLAY: return "OVERLAY_MOUNT";
        case OpCode::UNMOUNT_OVERLAY: return "OVERLAY_UNMOUNT";
        case OpCode::MERGE_OVERLAY: return "OVERLAY_MERGE";
        case OpCode::OVERLAY_STATUS: return "OVERLAY_STATUS";
        case OpCode::CLUSTER_STATUS: return "CLUSTER_STATUS";
        case OpCode::CLUSTER_SYNC: return "CLUSTER_SYNC";
        case OpCode::VAULT_BACKUP: return "BACKUP";
        case OpCode::VAULT_BACKUP_VERIFY: return "BACKUP_VERIFY";
        case OpCode::VAULT_REKEY: return "REKEY";
        case OpCode::METRICS: return "METRICS";
        default: return "UNKNOWN";
    }
}

struct RequestContext {
    platform::SocketHandle fd;
    uint8_t version;
    uint32_t sequence_id;
    const std::string& subject;
    const VaultAcl& acl;
    VaultManager& manager;
    RouteCode route;
    BufferReader& reader;
    BufferWriter& writer;
    std::shared_ptr<ManagedVault> vault;
    ClusterService* cluster{nullptr};
    std::chrono::steady_clock::time_point started{std::chrono::steady_clock::now()};
    mutable bool replied{false};

    void reply(OpCode status, std::vector<uint8_t> payload = {}) const {
        if (!replied) {
            replied = true;
            const auto elapsed_ns =
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - started).count();
            const std::uint64_t us = elapsed_ns <= 0
                                         ? 1
                                         : static_cast<std::uint64_t>((elapsed_ns + 999) / 1000);
            core::MetricsRegistry::global().observe(routeMetricName(route), us,
                                                    status == OpCode::OK);
        }
        sendResponse(fd, version, status, sequence_id, payload);
    }

    [[nodiscard]] bool authorize(std::string_view vault_name) const noexcept {
        return acl.allows(subject, vault_name, route);
    }
};

bool validTableName(std::string_view table, bool allow_empty = false) {
    return (allow_empty && table.empty()) || isValidTableName(table);
}

bool readVaultAuthorized(RequestContext& ctx) {
    std::string vault_name;
    if (!ctx.reader.readString(vault_name)) {
        ctx.reply(OpCode::ERR_INVALID);
        return false;
    }
    if (!ctx.authorize(vault_name)) {
        ctx.reply(OpCode::ERR_ACCESS);
        return false;
    }
    ctx.vault = ctx.manager.getOrCreate(ctx.subject, vault_name);
    if (!ctx.vault) {
        ctx.reply(OpCode::ERR_ACCESS);
        return false;
    }
    return true;
}

bool readOverlayViewAuthorized(RequestContext& ctx, std::string& view) {
    if (!ctx.reader.readString(view)) {
        ctx.reply(OpCode::ERR_INVALID);
        return false;
    }
    if (!ctx.authorize(view)) {
        ctx.reply(OpCode::ERR_ACCESS);
        return false;
    }
    return true;
}

void handleUnsupported(RequestContext& ctx) {
    ctx.reply(OpCode::ERR_INVALID);
}

void handlePing(RequestContext& ctx) {
    ctx.writer.writeString("PONG_KLIBD_V2");
    ctx.reply(OpCode::OK, std::move(ctx.writer).extract());
}

void handleTelemetry(RequestContext& ctx) {
    if (ctx.route.mode() == RouteMode::String) {
        const auto metrics = core::MetricsRegistry::global().snapshotAll();
        ctx.writer.writeU32(static_cast<uint32_t>(metrics.size()));
        for (const auto& [name, m] : metrics) {
            ctx.writer.writeString(name);
            ctx.writer.writeU64(m.requests);
            ctx.writer.writeU64(m.errors);
            ctx.writer.writeU64(m.mean_us);
            ctx.writer.writeU64(m.p50_us);
            ctx.writer.writeU64(m.p95_us);
            ctx.writer.writeU64(m.p99_us);
            ctx.writer.writeU64(m.max_us);
        }
        ctx.reply(OpCode::OK, std::move(ctx.writer).extract());
        return;
    }
    if (ctx.route.mode() != RouteMode::Auto) {
        ctx.reply(OpCode::ERR_INVALID);
        return;
    }
    auto tm = VorDB::ramSecurityStatus();
    ctx.writer.writeU64(static_cast<uint64_t>(tm.page_size_bytes));
    ctx.writer.writeU64(tm.mlock_locked_blocks);
    ctx.writer.writeU64(tm.dump_excluded_blocks);
    ctx.writer.writeU64(tm.mlock_degradations);
    ctx.writer.writeU64(static_cast<uint64_t>(ctx.manager.activeVaultCount()));
    ctx.reply(OpCode::OK, std::move(ctx.writer).extract());
}

void handleKvRead(RequestContext& ctx) {
    const auto mode = ctx.route.mode();
    if (mode != RouteMode::Auto && mode != RouteMode::Bool) {
        ctx.reply(OpCode::ERR_INVALID);
        return;
    }
    if (!readVaultAuthorized(ctx)) return;

    if (mode == RouteMode::Auto) {
        std::string table, key;
        if (!ctx.reader.readString(table) || !ctx.reader.readString(key) ||
            !validTableName(table) || !isValidKey(key)) {
            ctx.reply(OpCode::ERR_INVALID);
            return;
        }
        VorCell output;
        bool found = ctx.vault->isOverlay()
                         ? ctx.vault->overlay->get(table, key, output, OutputPort::AuditExport)
                         : ctx.vault->db.get(table, key, output, OutputPort::AuditExport);
        if (found) {
            ctx.writer.writeCell(output);
            ctx.reply(OpCode::OK, std::move(ctx.writer).extract());
        } else {
            ctx.reply(OpCode::NOT_FOUND);
        }
        return;
    }

    std::string table, key;
    if (!ctx.reader.readString(table) || !ctx.reader.readString(key) ||
        !validTableName(table) || !isValidKey(key)) {
        ctx.reply(OpCode::ERR_INVALID);
        return;
    }
    bool has_key = ctx.vault->isOverlay()
                       ? ctx.vault->overlay->contains(key, table)
                       : ctx.vault->db.contains(key, table);
    ctx.writer.writeU8(has_key ? 1 : 0);
    ctx.reply(OpCode::OK, std::move(ctx.writer).extract());
}

void handleKvPut(RequestContext& ctx) {
    if (ctx.route.mode() != RouteMode::Auto) {
        ctx.reply(OpCode::ERR_INVALID);
        return;
    }
    if (!readVaultAuthorized(ctx)) return;

    std::string table, key;
    VorCell value;
    if (!ctx.reader.readString(table) || !ctx.reader.readString(key) ||
        !ctx.reader.readCell(value) || !validTableName(table) || !isValidKey(key)) {
        ctx.reply(OpCode::ERR_INVALID);
        return;
    }
    bool ok = false;
    bool replicate = false;
    cluster::LocalMutation staged;
    std::string cluster_error;
    {
        std::lock_guard op_guard(ctx.vault->op_mtx);
        ok = ctx.vault->isOverlay()
                 ? ctx.vault->overlay->put(table, key, value, InputPort::IngestBinary)
                 : ctx.vault->db.put(table, key, value, InputPort::IngestBinary);
        if (ok) {
            ctx.vault->wal.recordPut(table, key, value);
            ctx.vault->dirty.store(true, std::memory_order_release);
            if (ctx.cluster && !ctx.vault->isOverlay()) {
                replicate = ctx.cluster->stageLocalPut(
                    ctx.vault->view_name, table, key, value, staged);
            }
        }
    }
    if (ok && replicate) {
        if (!ctx.cluster->dispatchLocal(std::move(staged), &cluster_error)) {
            ok = false;
        }
    }
    if (!ok && !cluster_error.empty()) {
        ctx.writer.writeString(cluster_error);
        ctx.reply(OpCode::ERR_INTERNAL, std::move(ctx.writer).extract());
        return;
    }
    ctx.reply(ok ? OpCode::OK : OpCode::ERR_INVALID);
}

void handleKvErase(RequestContext& ctx) {
    if (ctx.route.mode() != RouteMode::Auto) {
        ctx.reply(OpCode::ERR_INVALID);
        return;
    }
    if (!readVaultAuthorized(ctx)) return;

    std::string table, key;
    if (!ctx.reader.readString(table) || !ctx.reader.readString(key) ||
        !validTableName(table) || !isValidKey(key)) {
        ctx.reply(OpCode::ERR_INVALID);
        return;
    }
    bool ok = false;
    bool replicate = false;
    cluster::LocalMutation staged;
    std::string cluster_error;
    {
        std::lock_guard op_guard(ctx.vault->op_mtx);
        ok = ctx.vault->isOverlay()
                 ? ctx.vault->overlay->erase(table, key)
                 : ctx.vault->db.erase(table, key);
        if (ok) {
            bool tombstone = false;
            if (ctx.vault->isOverlay()) {
                VorCell ignored;
                tombstone = ctx.vault->db.lookup(table, key, ignored,
                                                  OutputPort::AuditExport) ==
                            VorDB::LookupState::Tombstone;
            }
            if (tombstone) {
                ctx.vault->wal.recordTombstoneKey(table, key);
            } else {
                ctx.vault->wal.recordErase(table, key);
            }
            ctx.vault->dirty.store(true, std::memory_order_release);
            if (ctx.cluster && !ctx.vault->isOverlay()) {
                replicate = ctx.cluster->stageLocalErase(
                    ctx.vault->view_name, table, key, staged);
            }
        }
    }
    if (ok && replicate) {
        if (!ctx.cluster->dispatchLocal(std::move(staged), &cluster_error)) {
            ok = false;
        }
    }
    if (!ok && !cluster_error.empty()) {
        ctx.writer.writeString(cluster_error);
        ctx.reply(OpCode::ERR_INTERNAL, std::move(ctx.writer).extract());
        return;
    }
    ctx.reply(ok ? OpCode::OK : OpCode::NOT_FOUND);
}

void handleKvKeys(RequestContext& ctx) {
    if (ctx.route.mode() != RouteMode::String) {
        ctx.reply(OpCode::ERR_INVALID);
        return;
    }
    if (!readVaultAuthorized(ctx)) return;

    std::string table;
    if (!ctx.reader.readString(table) || !validTableName(table)) {
        ctx.reply(OpCode::ERR_INVALID);
        return;
    }
    auto list = ctx.vault->isOverlay() ? ctx.vault->overlay->keys(table)
                                       : ctx.vault->db.keys(table);
    ctx.writer.writeU32(static_cast<uint32_t>(list.size()));
    for (const auto& k : list) ctx.writer.writeString(k);
    ctx.reply(OpCode::OK, std::move(ctx.writer).extract());
}

void handleKvSize(RequestContext& ctx) {
    if (ctx.route.mode() != RouteMode::Int64) {
        ctx.reply(OpCode::ERR_INVALID);
        return;
    }
    if (!readVaultAuthorized(ctx)) return;

    std::string table;
    if (!ctx.reader.readString(table) || !validTableName(table, true)) {
        ctx.reply(OpCode::ERR_INVALID);
        return;
    }
    uint64_t n = 0;
    if (ctx.vault->isOverlay()) {
        n = table.empty() ? ctx.vault->overlay->totalRecords()
                          : ctx.vault->overlay->size(table);
    } else {
        n = table.empty() ? ctx.vault->db.totalRecords() : ctx.vault->db.size(table);
    }
    ctx.writer.writeU64(n);
    ctx.reply(OpCode::OK, std::move(ctx.writer).extract());
}

void handleKvScan(RequestContext& ctx) {
    const auto mode = ctx.route.mode();
    if (mode != RouteMode::String && mode != RouteMode::Auto && mode != RouteMode::Moment) {
        ctx.reply(OpCode::ERR_INVALID);
        return;
    }
    if (!readVaultAuthorized(ctx)) return;

    if (mode == RouteMode::String) {
        std::string table, prefix;
        uint32_t limit = 0;
        if (!ctx.reader.readString(table) || !ctx.reader.readString(prefix) ||
            !ctx.reader.readU32(limit) || !validTableName(table) ||
            !isValidKeyText(prefix, true)) {
            ctx.reply(OpCode::ERR_INVALID);
            return;
        }
        auto res = ctx.vault->isOverlay()
                       ? ctx.vault->overlay->scanPrefix(table, prefix, limit,
                                                        OutputPort::AuditExport)
                       : ctx.vault->db.scanPrefix(table, prefix, limit,
                                                  OutputPort::AuditExport);
        ctx.writer.writeU32(static_cast<uint32_t>(res.size()));
        for (const auto& item : res) {
            ctx.writer.writeString(item.key);
            ctx.writer.writeCell(item.value);
            ctx.writer.writeI64(item.timestamp_ns);
        }
        ctx.reply(OpCode::OK, std::move(ctx.writer).extract());
        return;
    }

    if (mode == RouteMode::Auto) {
        std::string table, start, end;
        uint32_t limit = 0;
        if (!ctx.reader.readString(table) || !ctx.reader.readString(start) ||
            !ctx.reader.readString(end) || !ctx.reader.readU32(limit) ||
            !validTableName(table) || !isValidKeyText(start, true) ||
            !isValidKeyText(end, true)) {
            ctx.reply(OpCode::ERR_INVALID);
            return;
        }
        auto res = ctx.vault->isOverlay()
                       ? ctx.vault->overlay->scanRange(table, start, end, limit,
                                                       OutputPort::AuditExport)
                       : ctx.vault->db.scanRange(table, start, end, limit,
                                                 OutputPort::AuditExport);
        ctx.writer.writeU32(static_cast<uint32_t>(res.size()));
        for (const auto& item : res) {
            ctx.writer.writeString(item.key);
            ctx.writer.writeCell(item.value);
            ctx.writer.writeI64(item.timestamp_ns);
        }
        ctx.reply(OpCode::OK, std::move(ctx.writer).extract());
        return;
    }

    std::string table;
    uint32_t n = 0;
    if (!ctx.reader.readString(table) || !ctx.reader.readU32(n) || !validTableName(table)) {
        ctx.reply(OpCode::ERR_INVALID);
        return;
    }
    auto res = ctx.vault->isOverlay()
                   ? ctx.vault->overlay->lastN(table, n, OutputPort::AuditExport)
                   : ctx.vault->db.lastN(table, n, OutputPort::AuditExport);
    ctx.writer.writeU32(static_cast<uint32_t>(res.size()));
    for (const auto& item : res) {
        ctx.writer.writeString(item.key);
        ctx.writer.writeCell(item.value);
        ctx.writer.writeI64(item.timestamp_ns);
    }
    ctx.reply(OpCode::OK, std::move(ctx.writer).extract());
}

void handlePurgeTtl(RequestContext& ctx) {
    if (ctx.route.mode() != RouteMode::Int64) {
        ctx.reply(OpCode::ERR_INVALID);
        return;
    }
    if (!readVaultAuthorized(ctx)) return;

    std::string table;
    int64_t limit_ns = 0;
    if (!ctx.reader.readString(table) || !ctx.reader.readI64(limit_ns) ||
        !validTableName(table)) {
        ctx.reply(OpCode::ERR_INVALID);
        return;
    }
    std::size_t purged = 0;
    std::vector<cluster::LocalMutation> staged_erases;
    {
        std::lock_guard op_guard(ctx.vault->op_mtx);
        if (ctx.vault->isOverlay()) {
            auto rows = ctx.vault->overlay->scanRange(table, "", "", 0,
                                                      OutputPort::AuditExport);
            for (const auto& row : rows) {
                if (row.timestamp_ns >= limit_ns) continue;
                if (!ctx.vault->overlay->erase(table, row.key)) continue;
                VorCell ignored;
                if (ctx.vault->db.lookup(table, row.key, ignored,
                                         OutputPort::AuditExport) ==
                    VorDB::LookupState::Tombstone) {
                    ctx.vault->wal.recordTombstoneKey(table, row.key);
                } else {
                    ctx.vault->wal.recordErase(table, row.key);
                }
                purged++;
            }
        } else {
            auto rows = ctx.vault->db.scanRange(table, "", "", 0,
                                                OutputPort::AuditExport);
            for (const auto& row : rows) {
                if (row.timestamp_ns >= limit_ns) continue;
                if (!ctx.vault->db.erase(table, row.key)) continue;
                ctx.vault->wal.recordErase(table, row.key);
                if (ctx.cluster) {
                    cluster::LocalMutation staged;
                    if (ctx.cluster->stageLocalErase(
                            ctx.vault->view_name, table, row.key, staged)) {
                        staged_erases.push_back(std::move(staged));
                    }
                }
                purged++;
            }
        }
        if (purged > 0) ctx.vault->dirty.store(true, std::memory_order_release);
    }
    // Encode/send and quorum waits run after op_mtx is released.
    if (ctx.cluster) {
        for (auto& staged : staged_erases) {
            (void)ctx.cluster->dispatchLocal(std::move(staged));
        }
    }
    ctx.writer.writeU64(static_cast<uint64_t>(purged));
    ctx.reply(OpCode::OK, std::move(ctx.writer).extract());
}

void handleTableCreate(RequestContext& ctx) {
    if (ctx.route.mode() != RouteMode::Auto) {
        ctx.reply(OpCode::ERR_INVALID);
        return;
    }
    if (!readVaultAuthorized(ctx)) return;

    std::string table;
    if (!ctx.reader.readString(table) || !validTableName(table)) {
        ctx.reply(OpCode::ERR_INVALID);
        return;
    }
    bool ok = false;
    {
        std::lock_guard op_guard(ctx.vault->op_mtx);
        ok = ctx.vault->isOverlay()
                 ? ctx.vault->overlay->createTable(table)
                 : ctx.vault->db.createTable(table);
        if (ok) {
            if (ctx.vault->isOverlay()) ctx.vault->wal.recordCreateTable(table);
            ctx.vault->dirty.store(true, std::memory_order_release);
        }
    }
    ctx.writer.writeU8(ok ? 1 : 0);
    ctx.reply(OpCode::OK, std::move(ctx.writer).extract());
}

void handleTableDrop(RequestContext& ctx) {
    if (ctx.route.mode() != RouteMode::Auto) {
        ctx.reply(OpCode::ERR_INVALID);
        return;
    }
    if (!readVaultAuthorized(ctx)) return;

    std::string table;
    if (!ctx.reader.readString(table) || !validTableName(table)) {
        ctx.reply(OpCode::ERR_INVALID);
        return;
    }
    bool ok = false;
    {
        std::lock_guard op_guard(ctx.vault->op_mtx);
        ok = ctx.vault->isOverlay()
                 ? ctx.vault->overlay->dropTable(table)
                 : ctx.vault->db.dropTable(table);
        if (ok) {
            if (ctx.vault->isOverlay() && ctx.vault->db.isTableDeleted(table)) {
                ctx.vault->wal.recordTombstoneTable(table);
            } else {
                ctx.vault->wal.recordDropTable(table);
            }
            ctx.vault->dirty.store(true, std::memory_order_release);
        }
    }
    ctx.writer.writeU8(ok ? 1 : 0);
    ctx.reply(OpCode::OK, std::move(ctx.writer).extract());
}

void handleTableHas(RequestContext& ctx) {
    if (ctx.route.mode() != RouteMode::Bool) {
        ctx.reply(OpCode::ERR_INVALID);
        return;
    }
    if (!readVaultAuthorized(ctx)) return;

    std::string table;
    if (!ctx.reader.readString(table) || !validTableName(table)) {
        ctx.reply(OpCode::ERR_INVALID);
        return;
    }
    bool exists = ctx.vault->isOverlay()
                      ? ctx.vault->overlay->hasTable(table)
                      : ctx.vault->db.hasTable(table);
    ctx.writer.writeU8(exists ? 1 : 0);
    ctx.reply(OpCode::OK, std::move(ctx.writer).extract());
}

void handleTableList(RequestContext& ctx) {
    if (ctx.route.mode() != RouteMode::String) {
        ctx.reply(OpCode::ERR_INVALID);
        return;
    }
    if (!readVaultAuthorized(ctx)) return;

    auto list = ctx.vault->isOverlay() ? ctx.vault->overlay->tables()
                                       : ctx.vault->db.tables();
    ctx.writer.writeU32(static_cast<uint32_t>(list.size()));
    for (const auto& t : list) ctx.writer.writeString(t);
    ctx.reply(OpCode::OK, std::move(ctx.writer).extract());
}

void handleOverlayMount(RequestContext& ctx) {
    if (ctx.route.mode() != RouteMode::Auto) {
        ctx.reply(OpCode::ERR_INVALID);
        return;
    }
    std::string view, upper, base;
    if (!readOverlayViewAuthorized(ctx, view)) return;
    if (!ctx.reader.readString(upper) || !ctx.reader.readString(base) ||
        !isValidVaultName(upper) || !isValidVaultName(base) || upper == base) {
        ctx.reply(OpCode::ERR_INVALID);
        return;
    }
    ctx.reply(ctx.manager.mountOverlay(view, upper, base) ? OpCode::OK : OpCode::ERR_INVALID);
}

void handleOverlayUnmount(RequestContext& ctx) {
    if (ctx.route.mode() != RouteMode::Auto) {
        ctx.reply(OpCode::ERR_INVALID);
        return;
    }
    std::string view;
    if (!readOverlayViewAuthorized(ctx, view)) return;
    ctx.reply(ctx.manager.unmountOverlay(view) ? OpCode::OK : OpCode::NOT_FOUND);
}

void handleOverlayMerge(RequestContext& ctx) {
    if (ctx.route.mode() != RouteMode::Auto) {
        ctx.reply(OpCode::ERR_INVALID);
        return;
    }
    std::string view;
    if (!readOverlayViewAuthorized(ctx, view)) return;
    std::string target;
    if (!ctx.reader.readString(target)) {
        ctx.reply(OpCode::ERR_INVALID);
        return;
    }
    uint64_t merged_records = 0;
    if (ctx.manager.mergeOverlay(view, target, merged_records)) {
        ctx.writer.writeU64(merged_records);
        ctx.reply(OpCode::OK, std::move(ctx.writer).extract());
    } else {
        ctx.reply(OpCode::ERR_INVALID);
    }
}

void handleOverlayStatus(RequestContext& ctx) {
    if (ctx.route.mode() != RouteMode::Auto) {
        ctx.reply(OpCode::ERR_INVALID);
        return;
    }
    std::string view;
    if (!readOverlayViewAuthorized(ctx, view)) return;
    OverlayStatus info;
    (void)ctx.manager.overlayInfo(view, info);
    ctx.writer.writeU8(info.mounted ? 1 : 0);
    ctx.writer.writeString(info.view);
    ctx.writer.writeString(info.upper);
    ctx.writer.writeString(info.base);
    ctx.reply(OpCode::OK, std::move(ctx.writer).extract());
}

void handleClusterStatus(RequestContext& ctx) {
    if (ctx.route.mode() != RouteMode::Auto) {
        ctx.reply(OpCode::ERR_INVALID);
        return;
    }
    const cluster::ClusterStatusInfo info =
        ctx.cluster ? ctx.cluster->status() : cluster::ClusterStatusInfo{};
    ctx.writer.writeU8(info.enabled ? 1 : 0);
    ctx.writer.writeString(info.node_id);
    ctx.writer.writeString(info.bind_address);
    ctx.writer.writeString(info.advertise_address);
    ctx.writer.writeU64(info.heartbeat_ms);
    ctx.writer.writeU64(info.suspect_timeout_ms);
    ctx.writer.writeU64(info.dead_timeout_ms);
    ctx.writer.writeU32(static_cast<uint32_t>(info.peers.size()));
    for (const auto& peer : info.peers) {
        ctx.writer.writeString(peer.node_id);
        ctx.writer.writeString(peer.address);
        ctx.writer.writeU8(static_cast<uint8_t>(peer.state));
        ctx.writer.writeU64(peer.incarnation);
        ctx.writer.writeI64(peer.last_seen_ms_ago);
    }
    ctx.writer.writeU64(info.queued_messages);
    ctx.writer.writeU64(info.dropped_messages);
    ctx.writer.writeU64(info.applied_mutations);
    ctx.writer.writeU64(info.ignored_mutations);
    ctx.writer.writeU64(info.mutations_sent);
    ctx.writer.writeU64(info.mutations_received);
    ctx.writer.writeU64(info.conflicts_resolved);
    ctx.writer.writeU64(info.anti_entropy_syncs);
    ctx.writer.writeU64(info.replication_lag_ms);
    ctx.writer.writeU64(info.tracked_keys);
    ctx.writer.writeString(info.write_mode);
    ctx.writer.writeU64(info.ack_timeout_ms);
    ctx.reply(OpCode::OK, std::move(ctx.writer).extract());
}

void handleClusterSync(RequestContext& ctx) {
    if (ctx.route.mode() != RouteMode::Auto) {
        ctx.reply(OpCode::ERR_INVALID);
        return;
    }
    std::uint64_t targeted = 0;
    if (!ctx.cluster || !ctx.cluster->triggerSync(targeted)) {
        ctx.reply(OpCode::ERR_INVALID);
        return;
    }
    ctx.writer.writeU64(targeted);
    ctx.reply(OpCode::OK, std::move(ctx.writer).extract());
}

void handleClearVault(RequestContext& ctx) {
    if (ctx.route.mode() != RouteMode::Auto) {
        ctx.reply(OpCode::ERR_INVALID);
        return;
    }
    if (!readVaultAuthorized(ctx)) return;

    {
        std::lock_guard op_guard(ctx.vault->op_mtx);
        if (ctx.vault->isOverlay()) {
            auto base_tables = ctx.vault->overlay->base().tables();
            ctx.vault->overlay->clear();
            ctx.vault->wal.recordClearOverlay(base_tables);
        } else {
            ctx.vault->db.clear();
            ctx.vault->wal.recordClear();
        }
        ctx.vault->dirty.store(true, std::memory_order_release);
    }
    ctx.reply(OpCode::OK);
}

void handleSaveNow(RequestContext& ctx) {
    if (ctx.route.mode() != RouteMode::Auto) {
        ctx.reply(OpCode::ERR_INVALID);
        return;
    }
    if (!readVaultAuthorized(ctx)) return;

    bool ok = ctx.manager.saveNow(*ctx.vault);
    ctx.reply(ok ? OpCode::OK : OpCode::ERR_INTERNAL);
}

void handleVaultBackup(RequestContext& ctx) {
    if (ctx.route.mode() != RouteMode::String) {
        ctx.reply(OpCode::ERR_INVALID);
        return;
    }
    if (!readVaultAuthorized(ctx)) return;
    std::string output_path;
    if (!ctx.reader.readString(output_path)) {
        ctx.reply(OpCode::ERR_INVALID);
        return;
    }
    storage::BackupResult result;
    std::string error;
    const bool ok = ctx.manager.backupVault(*ctx.vault, output_path, result, &error);
    if (!ok && result.error.empty()) result.error = error;
    result.vault = ctx.manager.vaultName(*ctx.vault);
    ctx.writer.writeString(storage::renderBackupJson(result));
    ctx.reply(OpCode::OK, std::move(ctx.writer).extract());
}

void handleVaultBackupVerify(RequestContext& ctx) {
    if (ctx.route.mode() != RouteMode::String) {
        ctx.reply(OpCode::ERR_INVALID);
        return;
    }
    std::string vault_name;
    if (!ctx.reader.readString(vault_name)) {
        ctx.reply(OpCode::ERR_INVALID);
        return;
    }
    if (!ctx.authorize(vault_name)) {
        ctx.reply(OpCode::ERR_ACCESS);
        return;
    }
    ctx.vault = ctx.manager.getOrCreate(ctx.subject, vault_name);
    if (!ctx.vault) {
        ctx.reply(OpCode::ERR_ACCESS);
        return;
    }
    std::string path;
    if (!ctx.reader.readString(path)) {
        ctx.reply(OpCode::ERR_INVALID);
        return;
    }
    storage::VerifyResult result;
    std::string error;
    (void)ctx.manager.verifyVault(*ctx.vault, path, result, &error);
    if (result.error.empty() && !error.empty()) result.error = error;
    ctx.writer.writeString(storage::renderVerifyJson(result));
    ctx.reply(OpCode::OK, std::move(ctx.writer).extract());
}

void handleVaultRekey(RequestContext& ctx) {
    if (ctx.route.mode() != RouteMode::String) {
        ctx.reply(OpCode::ERR_INVALID);
        return;
    }
    if (!readVaultAuthorized(ctx)) return;
    std::string new_key, safety_backup, old_key;
    if (!ctx.reader.readString(new_key) || !ctx.reader.readString(safety_backup) ||
        !ctx.reader.readString(old_key)) {
        ctx.reply(OpCode::ERR_INVALID);
        return;
    }
    storage::RekeyResult result;
    std::string error;
    const bool ok = ctx.manager.rekeyVault(*ctx.vault, new_key, safety_backup,
                                           old_key, result, &error);
    if (!ok && result.error.empty()) result.error = error;
    result.vault = ctx.manager.vaultName(*ctx.vault);
    ctx.writer.writeString(storage::renderRekeyJson(result));
    ctx.reply(OpCode::OK, std::move(ctx.writer).extract());
}

void handleAdminWrite(RequestContext& ctx) {
    if (ctx.route.mode() == RouteMode::Auto) {
        handleSaveNow(ctx);
    } else if (ctx.route.mode() == RouteMode::String) {
        handleVaultBackup(ctx);
    } else {
        ctx.reply(OpCode::ERR_INVALID);
    }
}

void handleAdminRead(RequestContext& ctx) {
    if (ctx.route.mode() == RouteMode::String) {
        handleVaultBackupVerify(ctx);
    } else {
        ctx.reply(OpCode::ERR_INVALID);
    }
}

void handleAdminMerge(RequestContext& ctx) {
    if (ctx.route.mode() == RouteMode::Auto) {
        handleClusterSync(ctx);
    } else if (ctx.route.mode() == RouteMode::String) {
        handleVaultRekey(ctx);
    } else {
        ctx.reply(OpCode::ERR_INVALID);
    }
}

using HandlerFn = void (*)(RequestContext&);
using DispatchMatrix = std::array<std::array<HandlerFn, 8>, 8>;

constexpr std::size_t routeIndex(RouteDomain domain) noexcept {
    return static_cast<std::size_t>(domain);
}

constexpr std::size_t routeIndex(RouteVerb verb) noexcept {
    return static_cast<std::size_t>(verb);
}

const DispatchMatrix kDispatchTable = []() {
    DispatchMatrix matrix{};
    for (auto& row : matrix) row.fill(&handleUnsupported);

    matrix[routeIndex(RouteDomain::System)][routeIndex(RouteVerb::Read)] = &handlePing;
    matrix[routeIndex(RouteDomain::System)][routeIndex(RouteVerb::Stats)] = &handleTelemetry;

    matrix[routeIndex(RouteDomain::KV)][routeIndex(RouteVerb::Read)] = &handleKvRead;
    matrix[routeIndex(RouteDomain::KV)][routeIndex(RouteVerb::Write)] = &handleKvPut;
    matrix[routeIndex(RouteDomain::KV)][routeIndex(RouteVerb::Delete)] = &handleKvErase;
    matrix[routeIndex(RouteDomain::KV)][routeIndex(RouteVerb::List)] = &handleKvKeys;
    matrix[routeIndex(RouteDomain::KV)][routeIndex(RouteVerb::Scan)] = &handleKvScan;
    matrix[routeIndex(RouteDomain::KV)][routeIndex(RouteVerb::Stats)] = &handleKvSize;

    matrix[routeIndex(RouteDomain::Table)][routeIndex(RouteVerb::Read)] = &handleTableHas;
    matrix[routeIndex(RouteDomain::Table)][routeIndex(RouteVerb::Write)] = &handleTableCreate;
    matrix[routeIndex(RouteDomain::Table)][routeIndex(RouteVerb::Delete)] = &handleTableDrop;
    matrix[routeIndex(RouteDomain::Table)][routeIndex(RouteVerb::List)] = &handleTableList;

    matrix[routeIndex(RouteDomain::TTL)][routeIndex(RouteVerb::Delete)] = &handlePurgeTtl;

    matrix[routeIndex(RouteDomain::Overlay)][routeIndex(RouteVerb::Write)] = &handleOverlayMount;
    matrix[routeIndex(RouteDomain::Overlay)][routeIndex(RouteVerb::Delete)] = &handleOverlayUnmount;
    matrix[routeIndex(RouteDomain::Overlay)][routeIndex(RouteVerb::Merge)] = &handleOverlayMerge;
    matrix[routeIndex(RouteDomain::Overlay)][routeIndex(RouteVerb::Stats)] = &handleOverlayStatus;

    matrix[routeIndex(RouteDomain::Admin)][routeIndex(RouteVerb::Read)] = &handleAdminRead;
    matrix[routeIndex(RouteDomain::Admin)][routeIndex(RouteVerb::Write)] = &handleAdminWrite;
    matrix[routeIndex(RouteDomain::Admin)][routeIndex(RouteVerb::Delete)] = &handleClearVault;
    matrix[routeIndex(RouteDomain::Admin)][routeIndex(RouteVerb::Stats)] = &handleClusterStatus;
    matrix[routeIndex(RouteDomain::Admin)][routeIndex(RouteVerb::Merge)] = &handleAdminMerge;
    return matrix;
}();

void handleClient(platform::SocketHandle client_fd, VaultManager& manager,
                  const VaultAcl& acl, ClusterService& cluster) {
    (void)platform::set_socket_timeouts(client_fd, CLIENT_TIMEOUT, CLIENT_TIMEOUT);

    // 1. Obtain the client process's real credentials through the platform layer
    const auto identity = platform::peer_identity(client_fd);
    if (!identity || !identity->valid()) {
        platform::close_socket(client_fd);
        return;
    }
    const std::string& client_subject = identity->subject;

    std::array<uint8_t, HEADER_SIZE> header_raw{};
    std::vector<uint8_t> payload_in;

    while (g_running.load(std::memory_order_acquire)) {
        if (!readExact(client_fd, header_raw.data(), HEADER_SIZE)) break;

        KIPCHeader header;
        if (!KIPCHeader::deserialize(header_raw, header)) {
            sendResponse(client_fd, PROTOCOL_VERSION_LEGACY, OpCode::ERR_INVALID, 0);
            break;
        }

        payload_in.resize(header.payload_len);
        if (header.payload_len > 0 && !readExact(client_fd, payload_in.data(), header.payload_len)) {
            break;
        }

        if (!header.route.isValid()) {
            sendResponse(client_fd, header.version, OpCode::ERR_INVALID, header.sequence_id);
            continue;
        }

        BufferReader reader(payload_in);
        BufferWriter writer;
        RequestContext ctx{client_fd, header.version, header.sequence_id, client_subject,
                           acl, manager, header.route, reader, writer, nullptr, &cluster};
        ctx.started = std::chrono::steady_clock::now();
        const auto fields = header.route.fields();
        kDispatchTable[routeIndex(fields.domain)][routeIndex(fields.verb)](ctx);
    }

    platform::close_socket(client_fd);
}

// Active client registry: limits concurrency and allows shutdown with
// shutdown()+join() before destroying VaultManager (avoids use-after-free).
class ClientPool {
private:
    struct Entry {
        platform::SocketHandle fd;
        std::thread thread;
    };
    std::mutex mtx_;
    std::vector<Entry> entries_;

public:
    [[nodiscard]] bool registerClient(platform::SocketHandle client_fd, VaultManager& manager,
                                      const VaultAcl& acl, ClusterService& cluster) {
        std::lock_guard lock(mtx_);
        if (entries_.size() >= MAX_ACTIVE_CLIENTS) return false;
        entries_.push_back({client_fd, std::thread([this, client_fd, &manager, &acl, &cluster] {
            handleClient(client_fd, manager, acl, cluster);
            std::lock_guard exit_lock(mtx_);
            auto it = std::find_if(entries_.begin(), entries_.end(),
                                   [client_fd](const Entry& e) { return e.fd == client_fd; });
            if (it != entries_.end()) {
                std::thread own = std::move(it->thread);
                entries_.erase(it);
                own.detach(); // the thread removes itself: it cannot join itself
            }
        })});
        return true;
    }

    void closeAll() {
        std::vector<std::thread> to_join;
        {
            std::lock_guard lock(mtx_);
            for (const auto& e : entries_) platform::shutdown_socket(e.fd);
            to_join.reserve(entries_.size());
            for (auto& e : entries_) to_join.push_back(std::move(e.thread));
            entries_.clear();
        }
        for (auto& t : to_join) {
            if (t.joinable()) t.join();
        }
    }
};

} // namespace

int main(int argc, char* argv[]) {
    const auto paths = platform::default_paths();
    std::string socket_path = paths.socket.string();
    std::string data_dir = paths.data_dir.string();
    std::string acl_path;
    std::string master_key_file;
    std::vector<std::string> overlay_specs;
    int save_interval_sec = 15;

    for (int i = 1; i < argc; ++i) {
        std::string_view arg(argv[i]);
        if (arg == "--socket" && i + 1 < argc) {
            socket_path = argv[++i];
        } else if (arg == "--data-dir" && i + 1 < argc) {
            data_dir = argv[++i];
        } else if (arg == "--acl-file" && i + 1 < argc) {
            acl_path = argv[++i];
        } else if (arg == "--master-key-file" && i + 1 < argc) {
            master_key_file = argv[++i];
        } else if (arg == "--overlay" && i + 1 < argc) {
            overlay_specs.emplace_back(argv[++i]);
        } else if (arg == "--save-interval" && i + 1 < argc) {
            int value = 0;
            const std::string_view sv(argv[++i]);
            const auto [end, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), value);
            if (ec != std::errc{} || end != sv.data() + sv.size() || value < 1) {
                std::cerr << "[vorkd] invalid --save-interval: " << sv << "\n";
                return 1;
            }
            save_interval_sec = value;
        }
    }

    cluster::ClusterConfig cluster_config;
    {
        std::string cluster_error;
        if (!cluster::ClusterConfig::fromEnvironment(cluster_config, &cluster_error)) {
            std::cerr << "[vorkd] invalid cluster configuration: " << cluster_error << "\n";
            return 1;
        }
    }

    std::optional<storage::MasterKey> master_key;
    {
        std::string key_text;
        if (master_key_file.empty()) {
            if (const char* env_file = platform::env_value("VORK_MASTER_KEY_FILE",
                                                           "KLIB_MASTER_KEY_FILE");
                env_file && *env_file) {
                master_key_file = env_file;
            }
        }
        if (!master_key_file.empty()) {
            std::string key_error;
            master_key = storage::loadMasterKeyFile(master_key_file, &key_error);
            if (!master_key) {
                std::cerr << "[vorkd] invalid master key file: " << key_error << "\n";
                return 1;
            }
        } else if (const char* env_key = platform::env_value("VORK_MASTER_KEY",
                                                             "KLIB_MASTER_KEY");
                   env_key && *env_key) {
            master_key = storage::parseMasterKey(env_key);
            if (!master_key) {
                std::cerr << "[vorkd] invalid VORK_MASTER_KEY\n";
                return 1;
            }
        }
    }

    VaultAcl acl;
    if (!acl_path.empty()) {
        auto loaded = VaultAcl::load(acl_path);
        if (!loaded) return 1;
        acl = std::move(*loaded);
        std::cout << "[vorkd] ACL active (" << acl_path << "): "
                  << acl.identityCount() << " identity(ies)\n";
    }

    platform::install_shutdown_handler(signalHandler);
    platform::suppress_sigpipe();

    fs_std::path sock_path(socket_path);
    const bool named_pipe = platform::is_named_pipe_path(sock_path);
    std::error_code fs_ec;
    if (!named_pipe && sock_path.has_parent_path()) {
        fs_std::create_directories(sock_path.parent_path(), fs_ec);
    }

    // Permissions 0660 for local access controlled by owner/group
    std::error_code sock_ec;
    auto server = platform::listen_unix(socket_path, 0660, 64, &sock_ec);
    if (!server) {
        std::cerr << "[vorkd] Could not open IPC endpoint at " << socket_path
                  << ": " << sock_ec.message() << "\n";
        return 1;
    }
    const platform::SocketHandle server_fd = *server;

    VaultManager manager(data_dir, master_key ? &*master_key : nullptr);
    if (master_key) {
        const std::string fp = storage::masterKeyFingerprint(*master_key);
        std::cout << "[vorkd] Master key active (fingerprint " << fp.substr(0, 16)
                  << "...)\n";
    }
    for (const auto& spec : overlay_specs) {
        std::vector<std::string> parts;
        std::size_t start = 0;
        while (start <= spec.size()) {
            std::size_t colon = spec.find(':', start);
            if (colon == std::string::npos) colon = spec.size();
            parts.push_back(spec.substr(start, colon - start));
            if (colon == spec.size()) break;
            start = colon + 1;
        }
        std::string view, upper, base;
        if (parts.size() == 2) {
            view = upper = parts[0];
            base = parts[1];
        } else if (parts.size() == 3) {
            view = parts[0];
            upper = parts[1];
            base = parts[2];
        } else {
            std::cerr << "[vorkd] invalid --overlay specification: " << spec << "\n";
            platform::close_socket(server_fd);
            if (!named_pipe) {
                std::error_code rm_ec;
                fs_std::remove(socket_path, rm_ec);
            }
            return 1;
        }
        if (!manager.mountOverlay(view, upper, base)) {
            std::cerr << "[vorkd] failed to mount overlay: " << spec << "\n";
            platform::close_socket(server_fd);
            if (!named_pipe) {
                std::error_code rm_ec;
                fs_std::remove(socket_path, rm_ec);
            }
            return 1;
        }
    }
    ClusterService cluster(cluster_config, manager);
    {
        std::string cluster_error;
        if (!cluster.start(&cluster_error)) {
            std::cerr << "[vorkd] failed to start cluster: " << cluster_error << "\n";
            platform::close_socket(server_fd);
            if (!named_pipe) {
                std::error_code rm_ec;
                fs_std::remove(socket_path, rm_ec);
            }
            return 1;
        }
    }
    if (cluster.enabled()) {
        std::cout << "[vorkd] Cluster enabled: node_id=" << cluster_config.node_id
                  << " bind=" << cluster_config.bind_host << ":" << cluster_config.bind_port
                  << " seeds=" << cluster_config.seeds.size() << "\n";
    }

    ClientPool pool;
    std::cout << "[vorkd] Daemon active at " << socket_path
              << " | Vaults in " << data_dir
              << " | Autosave every " << save_interval_sec << "s\n";

    // Periodic background autosave thread
    std::thread autosave_thread([&]() {
        int ticks = 0;
        while (g_running.load(std::memory_order_acquire)) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            if (!g_running.load(std::memory_order_acquire)) break;
            if (++ticks >= save_interval_sec) {
                ticks = 0;
                std::size_t n = manager.saveDirty(false);
                if (n > 0) {
                    std::cout << "[vorkd] Autosave completed (" << n << " vault(s)).\n";
                }
            }
        }
    });

    // Main connection acceptance loop with portable wait
    while (g_running.load(std::memory_order_acquire)) {
        if (!platform::wait_readable(server_fd, std::chrono::milliseconds(500))) continue;

        auto client_fd = platform::accept_socket(server_fd);
        if (!client_fd) continue;
        if (!pool.registerClient(*client_fd, manager, acl, cluster)) {
            sendResponse(*client_fd, PROTOCOL_VERSION, OpCode::ERR_INTERNAL, 0);
            platform::close_socket(*client_fd);
        }
    }

    std::cout << "\n[vorkd] Shutdown signal received. Closing clients and saving vaults...\n";
    pool.closeAll();
    cluster.stop();
    if (autosave_thread.joinable()) autosave_thread.join();
    manager.saveDirty(false);

    platform::close_socket(server_fd);
    if (!named_pipe) {
        std::error_code rm_ec;
        fs_std::remove(socket_path, rm_ec);
    }
    std::cout << "[vorkd] Clean shutdown complete.\n";
    return 0;
}
