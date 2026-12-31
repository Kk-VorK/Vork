#pragma once

#include "../core/platform.hpp"
#include "../fs/inspector.hpp"
#include "master_key.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace vork::storage {

inline constexpr std::array<char, 8> MAGIC_BACKUP = {
    'V', 'O', 'R', 'K', 'B', 'K', 'P', '1'
};
inline constexpr std::string_view BACKUP_FORMAT = "VORKBKP1";
inline constexpr std::uint32_t BACKUP_MANIFEST_VERSION = 1;

struct BackupManifest {
    std::string format{BACKUP_FORMAT.data(), BACKUP_FORMAT.size()};
    std::uint32_t manifest_version{BACKUP_MANIFEST_VERSION};
    std::string vault;
    std::string created_at;
    std::int64_t created_at_ns{0};
    std::string format_version;
    std::string inner_format;
    bool encrypted{false};
    std::uint64_t size_bytes{0};
    std::string sha256;
    std::uint64_t table_count{0};
    std::uint64_t key_count{0};
    std::uint64_t tombstone_count{0};
    std::string master_key_fingerprint;
};

struct BackupResult {
    bool ok{false};
    std::string error;
    std::string vault;
    std::string path;
    std::string manifest_path;
    BackupManifest manifest;
};

struct VerifyResult {
    bool ok{false};
    std::string error;
    std::string path;
    std::string vault;
    std::string format;
    std::string inner_format;
    bool encrypted{false};
    bool header_valid{false};
    bool checksum_valid{false};
    bool decryption_ok{false};
    bool schema_valid{false};
    bool manifest_present{false};
    bool manifest_ok{false};
    std::uint64_t size_bytes{0};
    std::uint64_t table_count{0};
    std::uint64_t key_count{0};
    std::uint64_t tombstone_count{0};
    std::string sha256;
    std::int64_t created_at_ns{0};
    std::string created_at;
    std::string master_key_fingerprint;
};

struct BackupOptions {
    std::string output_path;
    std::string manifest_path;
    bool write_manifest{true};
};

struct RekeyResult {
    bool ok{false};
    std::string error;
    std::string vault;
    std::string path;
    std::string new_fingerprint;
    std::string safety_backup_path;
    std::string safety_backup_manifest_path;
    bool safety_backup_created{false};
    std::uint64_t size_bytes{0};
    std::uint64_t table_count{0};
    std::uint64_t key_count{0};
    std::uint64_t tombstone_count{0};
    std::string created_at;
    std::int64_t created_at_ns{0};
};

[[nodiscard]] std::string formatTimestampUtc(std::int64_t unix_ns);
[[nodiscard]] std::string sha256Hex(std::span<const std::uint8_t> data);

// Validate a raw vault payload (VORDB001-004) with optional key.
[[nodiscard]] bool verifyVaultBytes(std::span<const std::uint8_t> bytes,
                                    const MasterKey* key,
                                    VerifyResult& out,
                                    std::string* error = nullptr);

// Atomically write a backup .k copy plus adjacent <file>.manifest.json.
// The payload must already be a standalone .k byte stream (keyed or legacy).
[[nodiscard]] bool writeBackupPayload(std::span<const std::uint8_t> payload,
                                      std::string_view vault_name,
                                      const std::filesystem::path& output_path,
                                      const MasterKey* key,
                                      BackupResult& out,
                                      const BackupOptions& options = {},
                                      std::string* error = nullptr);

// Offline verification of a backup .k file and its manifest when present.
[[nodiscard]] bool verifyBackupFile(const std::filesystem::path& backup_path,
                                    const MasterKey* key,
                                    VerifyResult& out,
                                    std::string* error = nullptr);

// Write a candidate .k payload to a temporary sibling file, verify the
// temporary file decrypts and validates with the new key, then atomically
// rename it over `target_path`.
[[nodiscard]] bool replaceVaultFileVerified(const std::filesystem::path& target_path,
                                            std::span<const std::uint8_t> payload,
                                            const MasterKey& key,
                                            VerifyResult& out,
                                            std::string* error = nullptr);

[[nodiscard]] std::string renderBackupJson(const BackupResult& result);
[[nodiscard]] std::string renderVerifyJson(const VerifyResult& result);
[[nodiscard]] std::string renderVerifyText(const VerifyResult& result);
[[nodiscard]] std::string renderRekeyJson(const RekeyResult& result);
[[nodiscard]] std::string renderRekeyText(const RekeyResult& result);

} // namespace vork::storage
