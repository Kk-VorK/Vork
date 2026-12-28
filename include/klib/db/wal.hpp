#pragma once

#include "../core/platform.hpp"
#include "../core/vor.hpp"
#include "../ipc/protocol.hpp"
#include "vordb.hpp"

#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace klib::db {

namespace fs_std = std::filesystem;

inline constexpr std::array<char, 8> MAGIC_WAL = {'V', 'O', 'R', 'W', 'A', 'L', '0', '1'};

enum class WalOp : uint8_t {
    PUT             = 0x01,
    ERASE           = 0x02,
    DROP_TABLE      = 0x03,
    CLEAR           = 0x04,
    TOMBSTONE_KEY   = 0x05,
    TOMBSTONE_TABLE = 0x06,
    CREATE_TABLE    = 0x07,
    CLEAR_OVERLAY   = 0x08
};

// Binary append-only Write-Ahead Log (WAL) for durability across power losses.
// Each record carries length + payload + 64-bit FNV-1a checksum; if a power outage
// leaves a truncated entry at the end of the file, replay stops cleanly
// at the last intact record without corrupting the VorDB.
class WriteAheadLog {
private:
    fs_std::path path_;
    mutable std::mutex mtx_;
    platform::FileHandle fd_{platform::kInvalidFileHandle};
    bool sync_immediate_{true};
    uint64_t pending_entries_{0};

    [[nodiscard]] bool isFdOpen() const noexcept {
        return fd_ != platform::kInvalidFileHandle;
    }

    bool openIfNeededLocked() {
        if (isFdOpen()) return true;
        if (path_.empty()) return false;

        std::error_code ec;
        if (path_.has_parent_path()) {
            fs_std::create_directories(path_.parent_path(), ec);
        }

        auto opened = platform::open_file(path_, platform::FileOpenMode::Append, 0640);
        if (!opened) return false;
        platform::FileHandle fd = *opened;

        // If the file is empty, write the VORWAL01 magic header
        std::uint64_t size = 0;
        if (!platform::file_size(fd, size)) {
            platform::close_file(fd);
            return false;
        }
        if (size == 0) {
            const std::span<const std::uint8_t> header(
                reinterpret_cast<const std::uint8_t*>(MAGIC_WAL.data()), MAGIC_WAL.size());
            if (!platform::write_all(fd, header)) {
                platform::close_file(fd);
                return false;
            }
            if (sync_immediate_) {
                (void)platform::sync_fd(fd);
            }
        }

        fd_ = fd;
        return true;
    }

    static bool writeAll(platform::FileHandle fd, const uint8_t* data, std::size_t len) noexcept {
        return platform::write_all(fd, std::span<const std::uint8_t>(data, len));
    }

    bool appendRecord(std::vector<uint8_t>&& payload) {
        std::lock_guard lock(mtx_);
        if (!openIfNeededLocked()) return false;

        const uint32_t len = static_cast<uint32_t>(payload.size());
        const uint64_t hash = security::computeIntegrity(payload);

        // On-disk format: [uint32_t len][payload...][uint64_t fnv1a_64]
        std::vector<uint8_t> frame;
        frame.resize(sizeof(uint32_t) + payload.size() + sizeof(uint64_t));
        std::memcpy(frame.data(), &len, sizeof(uint32_t));
        if (!payload.empty()) {
            std::memcpy(frame.data() + sizeof(uint32_t), payload.data(), payload.size());
        }
        std::memcpy(frame.data() + sizeof(uint32_t) + payload.size(), &hash, sizeof(uint64_t));

        if (!writeAll(fd_, frame.data(), frame.size())) {
            return false;
        }

        if (sync_immediate_) {
            (void)platform::sync_fd(fd_);
        }
        pending_entries_++;
        return true;
    }

public:
    explicit WriteAheadLog(fs_std::path path = {}, bool fsync_immediate = true)
        : path_(std::move(path)), sync_immediate_(fsync_immediate) {}

    ~WriteAheadLog() {
        close();
    }

    WriteAheadLog(const WriteAheadLog&) = delete;
    WriteAheadLog& operator=(const WriteAheadLog&) = delete;

    void configure(fs_std::path path, bool fsync_immediate = true) {
        std::lock_guard lock(mtx_);
        if (isFdOpen()) {
            platform::close_file(fd_);
            fd_ = platform::kInvalidFileHandle;
        }
        path_ = std::move(path);
        sync_immediate_ = fsync_immediate;
        pending_entries_ = 0;
    }

    void close() noexcept {
        std::lock_guard lock(mtx_);
        if (isFdOpen()) {
            (void)platform::sync_fd(fd_);
            platform::close_file(fd_);
            fd_ = platform::kInvalidFileHandle;
        }
    }

    [[nodiscard]] uint64_t pendingEntries() const noexcept {
        std::lock_guard lock(mtx_);
        return pending_entries_;
    }

    [[nodiscard]] const fs_std::path& path() const noexcept {
        return path_;
    }

    // ------------------------------------------------------------------------
    // Mutation recording (Append-Only)
    // ------------------------------------------------------------------------
    bool recordPut(std::string_view table, std::string_view key, const VorCell& value) {
        ipc::BufferWriter w;
        w.writeU8(static_cast<uint8_t>(WalOp::PUT));
        w.writeString(table);
        w.writeString(key);
        w.writeCell(value);
        return appendRecord(std::move(w).extract());
    }

    bool recordErase(std::string_view table, std::string_view key) {
        ipc::BufferWriter w;
        w.writeU8(static_cast<uint8_t>(WalOp::ERASE));
        w.writeString(table);
        w.writeString(key);
        return appendRecord(std::move(w).extract());
    }

    bool recordDropTable(std::string_view table) {
        ipc::BufferWriter w;
        w.writeU8(static_cast<uint8_t>(WalOp::DROP_TABLE));
        w.writeString(table);
        return appendRecord(std::move(w).extract());
    }

    bool recordClear() {
        ipc::BufferWriter w;
        w.writeU8(static_cast<uint8_t>(WalOp::CLEAR));
        return appendRecord(std::move(w).extract());
    }

    bool recordTombstoneKey(std::string_view table, std::string_view key) {
        ipc::BufferWriter w;
        w.writeU8(static_cast<uint8_t>(WalOp::TOMBSTONE_KEY));
        w.writeString(table);
        w.writeString(key);
        return appendRecord(std::move(w).extract());
    }

    bool recordTombstoneTable(std::string_view table) {
        ipc::BufferWriter w;
        w.writeU8(static_cast<uint8_t>(WalOp::TOMBSTONE_TABLE));
        w.writeString(table);
        return appendRecord(std::move(w).extract());
    }

    bool recordCreateTable(std::string_view table) {
        ipc::BufferWriter w;
        w.writeU8(static_cast<uint8_t>(WalOp::CREATE_TABLE));
        w.writeString(table);
        return appendRecord(std::move(w).extract());
    }

    bool recordClearOverlay(std::span<const std::string> tables) {
        ipc::BufferWriter w;
        w.writeU8(static_cast<uint8_t>(WalOp::CLEAR_OVERLAY));
        w.writeU32(static_cast<uint32_t>(tables.size()));
        for (const auto& table : tables) w.writeString(table);
        return appendRecord(std::move(w).extract());
    }

    // Truncates the WAL after a successful full dump by KFileVault::saveDB
    bool truncate() {
        std::lock_guard lock(mtx_);
        if (path_.empty()) return false;

        if (isFdOpen()) {
            platform::close_file(fd_);
            fd_ = platform::kInvalidFileHandle;
        }

        auto opened = platform::open_file(path_, platform::FileOpenMode::WriteTruncate, 0640);
        if (!opened) return false;
        platform::FileHandle fd = *opened;
        const std::span<const std::uint8_t> header(
            reinterpret_cast<const std::uint8_t*>(MAGIC_WAL.data()), MAGIC_WAL.size());
        if (!platform::write_all(fd, header)) {
            platform::close_file(fd);
            return false;
        }
        (void)platform::sync_fd(fd);
        fd_ = fd;
        pending_entries_ = 0;
        return true;
    }

    // Replays valid operations recorded on disk onto a VorDB.
    // Returns the number of successfully applied operations.
    static std::size_t replay(const fs_std::path& wal_path, VorDB& db) {
        std::error_code ec;
        if (!fs_std::exists(wal_path, ec)) return 0;

        std::ifstream in(wal_path, std::ios::binary);
        if (!in.is_open()) return 0;

        std::array<char, 8> magic{};
        in.read(magic.data(), magic.size());
        if (in.gcount() != static_cast<std::streamsize>(magic.size()) || magic != MAGIC_WAL) {
            return 0;
        }

        std::size_t applied = 0;
        std::vector<uint8_t> payload;

        while (in.peek() != std::ifstream::traits_type::eof()) {
            uint32_t len = 0;
            in.read(reinterpret_cast<char*>(&len), sizeof(uint32_t));
            if (in.gcount() != sizeof(uint32_t) || len == 0 || len > ipc::MAX_PAYLOAD_SIZE) {
                break; // Incomplete trailing record after power loss -> safe stop
            }

            payload.resize(len);
            in.read(reinterpret_cast<char*>(payload.data()), len);
            if (in.gcount() != static_cast<std::streamsize>(len)) {
                break;
            }

            uint64_t read_hash = 0;
            in.read(reinterpret_cast<char*>(&read_hash), sizeof(uint64_t));
            if (in.gcount() != sizeof(uint64_t)) {
                break;
            }

            // Integrity verification before touching the VorDB
            if (security::computeIntegrity(payload) != read_hash) {
                break;
            }

            ipc::BufferReader r(payload);
            uint8_t op_raw = 0;
            if (!r.readU8(op_raw)) break;

            switch (static_cast<WalOp>(op_raw)) {
                case WalOp::PUT: {
                    std::string table, key;
                    VorCell val;
                    if (r.readString(table) && r.readString(key) && r.readCell(val)) {
                        if (db.put(table, key, val, InputPort::IngestBinary)) {
                            applied++;
                        }
                    }
                    break;
                }
                case WalOp::ERASE: {
                    std::string table, key;
                    if (r.readString(table) && r.readString(key)) {
                        if (db.erase(table, key)) {
                            applied++;
                        }
                    }
                    break;
                }
                case WalOp::DROP_TABLE: {
                    std::string table;
                    if (r.readString(table)) {
                        if (db.dropTable(table)) {
                            applied++;
                        }
                    }
                    break;
                }
                case WalOp::CLEAR: {
                    db.clear();
                    applied++;
                    break;
                }
                case WalOp::TOMBSTONE_KEY: {
                    std::string table, key;
                    if (r.readString(table) && r.readString(key)) {
                        if (db.markKeyTombstone(table, key)) applied++;
                    }
                    break;
                }
                case WalOp::TOMBSTONE_TABLE: {
                    std::string table;
                    if (r.readString(table)) {
                        if (db.markTableDeleted(table)) applied++;
                    }
                    break;
                }
                case WalOp::CREATE_TABLE: {
                    std::string table;
                    if (r.readString(table)) {
                        if (db.createTable(table)) applied++;
                    }
                    break;
                }
                case WalOp::CLEAR_OVERLAY: {
                    uint32_t count = 0;
                    if (r.readU32(count) && count <= 1'000'000U) {
                        std::vector<std::string> tables;
                        tables.reserve(count);
                        bool ok = true;
                        for (uint32_t i = 0; i < count; ++i) {
                            std::string table;
                            if (!r.readString(table)) { ok = false; break; }
                            tables.push_back(std::move(table));
                        }
                        if (ok) {
                            db.clear();
                            for (const auto& table : tables) db.markTableDeleted(table);
                            applied++;
                        }
                    }
                    break;
                }
            }
        }

        return applied;
    }
};

} // namespace klib::db
