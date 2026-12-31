#pragma once

#include "../core/platform.hpp"
#include "../core/vor.hpp"
#include "../db/vordb.hpp"
#include "../db/wal.hpp"
#include "../ipc/protocol.hpp"
#include "../storage/master_key.hpp"

#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

namespace vork::fs {

struct InspectedRecord {
    std::string key;
    uint8_t type_id{0};
    int64_t timestamp_ns{0};
    uint64_t blob_size{0};
    bool value_valid{false};
    VorCell value{int64_t{0}};
};

struct InspectedTable {
    std::string name;
    uint8_t mode{0};
    uint64_t declared_records{0};
    uint64_t parsed_records{0};
    uint64_t tombstone_count{0};
    bool counts_match{true};
    std::vector<InspectedRecord> records;
    std::vector<std::string> tombstones;
};

struct InspectedVault {
    bool ok{false};
    bool header_valid{false};
    bool checksum_valid{false};
    bool encrypted{false};
    bool key_valid{true};
    std::string format;
    std::string inner_format;
    uint64_t size_bytes{0};
    uint64_t seed{0};
    uint64_t expected_checksum{0};
    uint64_t computed_checksum{0};
    uint64_t total_records{0};
    uint64_t declared_total_records{0};
    uint64_t trailing_bytes{0};
    std::vector<InspectedTable> tables;
    std::string error;
};

struct InspectedWalFrame {
    uint64_t index{0};
    uint64_t offset{0};
    uint32_t payload_bytes{0};
    uint64_t checksum{0};
    std::string op;
    std::string table;
    std::string key;
    bool has_value{false};
    VorCell value{int64_t{0}};
};

struct InspectedWal {
    bool ok{false};
    bool header_valid{false};
    bool checksum_valid{false};
    bool truncated{false};
    bool corrupt{false};
    std::string format;
    uint64_t size_bytes{0};
    uint64_t valid_frames{0};
    uint64_t trailing_bytes{0};
    std::string trailing_status{"clean"};
    std::map<std::string, uint64_t> op_counts;
    std::vector<std::string> tables;
    std::vector<InspectedWalFrame> frames;
    std::string error;
};

enum class InspectionKind {
    Unknown,
    Vault,
    Wal
};

struct InspectionResult {
    InspectionKind kind{InspectionKind::Unknown};
    std::string file;
    uint64_t size_bytes{0};
    InspectedVault vault;
    InspectedWal wal;
    std::string error;

    [[nodiscard]] bool ok() const noexcept {
        if (kind == InspectionKind::Vault) return vault.ok;
        if (kind == InspectionKind::Wal) return wal.ok;
        return false;
    }
};

struct InspectOptions {
    std::optional<std::string> table;
    std::optional<std::string> key;
};

class Inspector {
private:
    static bool decodeCell(uint8_t type_id, const std::vector<uint8_t>& raw, VorCell& out) {
        try {
            switch (type_id) {
                case 0: out = VorTraits<int64_t>::fromBytes(raw); return true;
                case 1: out = VorTraits<double>::fromBytes(raw); return true;
                case 2: out = VorTraits<bool>::fromBytes(raw); return true;
                case 3: out = VorTraits<std::string>::fromBytes(raw); return true;
                case 4: out = VorTraits<R3>::fromBytes(raw); return true;
                case 5: out = VorTraits<Moment>::fromBytes(raw); return true;
                case 6: out = VorTraits<std::vector<uint8_t>>::fromBytes(raw); return true;
                default: return false;
            }
        } catch (...) {
            return false;
        }
    }

    static void addTableUnique(std::vector<std::string>& tables, const std::string& name) {
        if (name.empty()) return;
        for (const auto& t : tables) {
            if (t == name) return;
        }
        tables.push_back(name);
    }

    struct LookupMatch {
        std::string table;
        const InspectedRecord* record{nullptr};
    };

    static std::optional<LookupMatch> findVaultKey(const InspectedVault& vault,
                                                   const InspectOptions& options) {
        if (!options.key) return std::nullopt;
        for (const auto& table : vault.tables) {
            if (options.table && table.name != *options.table) continue;
            for (const auto& rec : table.records) {
                if (rec.key == *options.key) {
                    return LookupMatch{table.name, &rec};
                }
            }
        }
        return std::nullopt;
    }

    static std::vector<const InspectedWalFrame*> findWalKey(const InspectedWal& wal,
                                                            const InspectOptions& options) {
        std::vector<const InspectedWalFrame*> matches;
        if (!options.key) return matches;
        for (const auto& frame : wal.frames) {
            if (options.table && frame.table != *options.table) continue;
            if (frame.key == *options.key) matches.push_back(&frame);
        }
        return matches;
    }

    static void appendJsonEscaped(std::string& out, std::string_view text) {
        static constexpr char hex[] = "0123456789abcdef";
        out.push_back('"');
        for (unsigned char c : text) {
            switch (c) {
                case '"':  out += "\\\""; break;
                case '\\': out += "\\\\"; break;
                case '\b': out += "\\b";  break;
                case '\f': out += "\\f";  break;
                case '\n': out += "\\n";  break;
                case '\r': out += "\\r";  break;
                case '\t': out += "\\t";  break;
                default:
                    if (c < 0x20 || c >= 0x7F) {
                        out += "\\u00";
                        out.push_back(hex[(c >> 4) & 0x0F]);
                        out.push_back(hex[c & 0x0F]);
                    } else {
                        out.push_back(static_cast<char>(c));
                    }
                    break;
            }
        }
        out.push_back('"');
    }

    static std::string formatDouble(double value) {
        if (!std::isfinite(value)) return "null";
        char buf[64];
        const auto [ptr, ec] = std::to_chars(buf, buf + sizeof(buf), value);
        if (ec != std::errc{}) return "null";
        return std::string(buf, ptr);
    }

    static std::string hex64(uint64_t value) {
        return std::format("0x{:016x}", value);
    }

    static std::string_view cellTypeName(const VorCell& cell) {
        return std::visit([](const auto& v) -> std::string_view {
            using T = std::decay_t<decltype(v)>;
            if constexpr (std::is_same_v<T, int64_t>) return "int64";
            else if constexpr (std::is_same_v<T, double>) return "double";
            else if constexpr (std::is_same_v<T, bool>) return "bool";
            else if constexpr (std::is_same_v<T, std::string>) return "string";
            else if constexpr (std::is_same_v<T, R3>) return "R3";
            else if constexpr (std::is_same_v<T, Moment>) return "Moment";
            else return "bytes";
        }, cell);
    }

    static void appendJsonValue(std::string& out, const VorCell& cell) {
        std::visit([&](const auto& v) {
            using T = std::decay_t<decltype(v)>;
            if constexpr (std::is_same_v<T, bool>) {
                out += v ? "true" : "false";
            } else if constexpr (std::is_same_v<T, int64_t>) {
                out += std::to_string(v);
            } else if constexpr (std::is_same_v<T, double>) {
                out += formatDouble(v);
            } else if constexpr (std::is_same_v<T, std::string>) {
                appendJsonEscaped(out, v);
            } else if constexpr (std::is_same_v<T, R3>) {
                out += "[";
                out += formatDouble(v.x().value());
                out += ",";
                out += formatDouble(v.y().value());
                out += ",";
                out += formatDouble(v.z().value());
                out += "]";
            } else if constexpr (std::is_same_v<T, Moment>) {
                appendJsonEscaped(out, v.summary());
            } else if constexpr (std::is_same_v<T, std::vector<uint8_t>>) {
                static constexpr char hex[] = "0123456789abcdef";
                out += "\"0x";
                for (uint8_t b : v) {
                    out.push_back(hex[(b >> 4) & 0x0F]);
                    out.push_back(hex[b & 0x0F]);
                }
                out.push_back('"');
            }
        }, cell);
    }

    static void appendHumanValue(std::string& out, const VorCell& cell) {
        std::visit([&](const auto& v) {
            using T = std::decay_t<decltype(v)>;
            if constexpr (std::is_same_v<T, bool>) {
                out += v ? "true" : "false";
            } else if constexpr (std::is_same_v<T, int64_t>) {
                out += std::to_string(v);
            } else if constexpr (std::is_same_v<T, double>) {
                out += formatDouble(v);
            } else if constexpr (std::is_same_v<T, std::string>) {
                out += v;
            } else if constexpr (std::is_same_v<T, R3>) {
                out += "R3(" + formatDouble(v.x().value()) + ", " +
                       formatDouble(v.y().value()) + ", " +
                       formatDouble(v.z().value()) + ")";
            } else if constexpr (std::is_same_v<T, Moment>) {
                out += v.summary();
            } else if constexpr (std::is_same_v<T, std::vector<uint8_t>>) {
                out += "<bytes:" + std::to_string(v.size()) + ">";
            }
        }, cell);
    }

public:
    [[nodiscard]] static bool inspectVault(std::span<const uint8_t> bytes,
                                           InspectedVault& out,
                                           const storage::MasterKey* key = nullptr) {
        out = InspectedVault{};
        out.size_bytes = bytes.size();

        if (bytes.size() >= storage::MAGIC_KEYED.size() &&
            std::memcmp(bytes.data(), storage::MAGIC_KEYED.data(), 8) == 0) {
            out.format = "VORDB004";
            out.encrypted = true;
            out.header_valid = true;
            if (key == nullptr || !key->isSet()) {
                out.key_valid = false;
                out.error = "master key required for VORDB004 vault";
                return false;
            }
            if (bytes.size() < storage::KEYED_HEADER_SIZE + storage::KEYED_TAG_SIZE) {
                out.error = "truncated VORDB004 envelope";
                return false;
            }
            std::vector<uint8_t> inner;
            if (!storage::openVaultPayload(bytes, *key, inner, &out.error)) {
                out.key_valid = false;
                out.checksum_valid = false;
                return false;
            }
            InspectedVault decoded;
            if (!inspectVault(inner, decoded, nullptr)) {
                out.error = decoded.error.empty() ? "invalid VORDB004 inner vault"
                                                  : decoded.error;
                out.checksum_valid = decoded.checksum_valid;
                return false;
            }
            const auto outer_size = out.size_bytes;
            const std::string inner_format = decoded.format;
            out = std::move(decoded);
            out.size_bytes = outer_size;
            out.format = "VORDB004";
            out.inner_format = inner_format;
            out.encrypted = true;
            out.key_valid = true;
            out.header_valid = true;
            out.checksum_valid = true;
            return out.ok;
        }

        if (bytes.size() < vault_format::HEADER_SIZE) {
            out.error = "truncated vault header";
            return false;
        }
        const bool is_v1 = std::memcmp(bytes.data(), vault_format::MAGIC_V1.data(), 8) == 0;
        const bool is_v2 = std::memcmp(bytes.data(), vault_format::MAGIC_V2.data(), 8) == 0;
        const bool is_v3 = std::memcmp(bytes.data(), vault_format::MAGIC_V3.data(), 8) == 0;
        if (!is_v1 && !is_v2 && !is_v3) {
            out.error = "unrecognized vault magic (expected VORDB001, VORDB002, VORDB003 or VORDB004)";
            return false;
        }

        out.header_valid = true;
        out.format = is_v1 ? "VORDB001" : (is_v2 ? "VORDB002" : "VORDB003");
        std::memcpy(&out.seed, bytes.data() + 8, sizeof(out.seed));
        std::memcpy(&out.expected_checksum, bytes.data() + 16, sizeof(out.expected_checksum));

        std::vector<uint8_t> body(
            bytes.begin() + static_cast<std::ptrdiff_t>(vault_format::HEADER_SIZE), bytes.end());
        vault_format::applyCipher(body, out.seed);
        out.computed_checksum = vault_format::checksum(body);
        out.checksum_valid = (out.computed_checksum == out.expected_checksum);
        if (!out.checksum_valid) {
            out.error = "vault checksum mismatch";
            return false;
        }

        ipc::BufferReader reader(body);
        bool schema_ok = true;
        auto setError = [&](std::string message) {
            if (schema_ok) {
                out.error = std::move(message);
                schema_ok = false;
            }
        };

        auto parseTable = [&](InspectedTable& table, bool include_timestamp) {
            for (uint32_t i = 0; i < table.declared_records; ++i) {
                InspectedRecord rec;
                uint8_t type = 0;
                std::vector<uint8_t> blob;
                bool read_ok = reader.readString(rec.key) && reader.readU8(type);
                if (read_ok && include_timestamp) read_ok = reader.readI64(rec.timestamp_ns);
                if (read_ok) read_ok = reader.readBytes(blob);
                if (!read_ok) {
                    setError(table.name == VorDB::DEFAULT_TABLE && is_v1
                                 ? "truncated VORDB001 record"
                                 : (is_v3 ? "truncated VORDB003 record"
                                          : "truncated VORDB002 record"));
                    return false;
                }
                rec.type_id = type;
                rec.blob_size = blob.size();
                if (!decodeCell(type, blob, rec.value)) {
                    rec.value_valid = false;
                    setError("unsupported cell type id " + std::to_string(type));
                } else {
                    rec.value_valid = true;
                }
                table.parsed_records++;
                out.total_records++;
                table.records.push_back(std::move(rec));
            }
            return true;
        };

        if (is_v1) {
            uint32_t count = 0;
            if (!reader.readU32(count)) {
                setError("truncated VORDB001 record count");
            } else {
                InspectedTable table;
                table.name = std::string(VorDB::DEFAULT_TABLE);
                table.declared_records = count;
                out.declared_total_records += count;
                parseTable(table, false);
                table.counts_match = table.declared_records == table.parsed_records;
                if (!table.counts_match) setError("VORDB001 record count mismatch");
                out.tables.push_back(std::move(table));
            }
        } else {
            uint32_t num_tables = 0;
            if (!reader.readU32(num_tables)) {
                setError("truncated VORDB002 table count");
            } else {
                for (uint32_t t = 0; t < num_tables; ++t) {
                    InspectedTable table;
                    uint32_t declared = 0;
                    bool header_ok = reader.readString(table.name);
                    if (header_ok && is_v3) {
                        header_ok = reader.readU8(table.mode) &&
                                    table.mode <= static_cast<uint8_t>(VorDB::TableMode::Deleted);
                    }
                    if (header_ok) header_ok = reader.readU32(declared);
                    if (!header_ok) {
                        setError(is_v3 ? "truncated VORDB003 table header"
                                       : "truncated VORDB002 table header");
                        break;
                    }
                    table.declared_records = declared;
                    out.declared_total_records += table.declared_records;
                    if (!parseTable(table, true)) {
                        table.counts_match = table.declared_records == table.parsed_records;
                        out.tables.push_back(std::move(table));
                        break;
                    }
                    if (is_v3) {
                        uint32_t tombstones = 0;
                        if (!reader.readU32(tombstones)) {
                            setError("truncated VORDB003 tombstone count");
                            table.counts_match = false;
                            out.tables.push_back(std::move(table));
                            break;
                        }
                        table.tombstone_count = tombstones;
                        bool tomb_ok = true;
                        for (uint32_t i = 0; i < tombstones; ++i) {
                            std::string key;
                            if (!reader.readString(key)) {
                                tomb_ok = false;
                                setError("truncated VORDB003 tombstone key");
                                break;
                            }
                            table.tombstones.push_back(std::move(key));
                        }
                        if (!tomb_ok) {
                            table.counts_match = table.declared_records == table.parsed_records;
                            out.tables.push_back(std::move(table));
                            break;
                        }
                    }
                    table.counts_match = table.declared_records == table.parsed_records;
                    if (!table.counts_match) {
                        setError(is_v3 ? "VORDB003 record count mismatch"
                                       : "VORDB002 record count mismatch");
                    }
                    out.tables.push_back(std::move(table));
                }
            }
        }

        if (schema_ok) {
            out.trailing_bytes = reader.remaining();
            if (out.trailing_bytes != 0) {
                setError("trailing bytes after vault schema");
            }
        }

        out.ok = out.header_valid && out.checksum_valid && schema_ok && out.trailing_bytes == 0;
        return out.ok;
    }

    [[nodiscard]] static bool inspectWal(std::span<const uint8_t> bytes, InspectedWal& out) {
        out = InspectedWal{};
        out.size_bytes = bytes.size();

        if (bytes.size() < db::MAGIC_WAL.size() ||
            std::memcmp(bytes.data(), db::MAGIC_WAL.data(), db::MAGIC_WAL.size()) != 0) {
            out.trailing_status = "invalid_header";
            out.error = "unrecognized WAL magic (expected VORWAL01)";
            return false;
        }

        out.header_valid = true;
        out.checksum_valid = true;
        out.format = "VORWAL01";

        std::size_t pos = db::MAGIC_WAL.size();
        uint64_t frame_index = 0;

        while (pos < bytes.size()) {
            const std::size_t frame_start = pos;
            if (bytes.size() - pos < sizeof(uint32_t)) {
                out.truncated = true;
                out.trailing_status = "truncated_length";
                out.trailing_bytes = bytes.size() - frame_start;
                out.error = "truncated WAL frame length";
                break;
            }

            uint32_t len = 0;
            std::memcpy(&len, bytes.data() + pos, sizeof(len));
            pos += sizeof(uint32_t);
            if (len == 0 || len > ipc::MAX_PAYLOAD_SIZE) {
                out.corrupt = true;
                out.checksum_valid = false;
                out.trailing_status = "invalid_length";
                out.trailing_bytes = bytes.size() - frame_start;
                out.error = "invalid WAL frame length";
                break;
            }

            const std::size_t needed = static_cast<std::size_t>(len) + sizeof(uint64_t);
            if (bytes.size() - pos < needed) {
                out.truncated = true;
                out.trailing_status = "truncated_frame";
                out.trailing_bytes = bytes.size() - frame_start;
                out.error = "truncated WAL frame";
                break;
            }

            std::vector<uint8_t> payload(
                bytes.begin() + static_cast<std::ptrdiff_t>(pos),
                bytes.begin() + static_cast<std::ptrdiff_t>(pos + len));
            pos += len;
            uint64_t stored_hash = 0;
            std::memcpy(&stored_hash, bytes.data() + pos, sizeof(stored_hash));
            pos += sizeof(uint64_t);

            if (security::computeIntegrity(payload) != stored_hash) {
                out.corrupt = true;
                out.checksum_valid = false;
                out.trailing_status = "checksum_mismatch";
                out.trailing_bytes = bytes.size() - frame_start;
                out.error = "WAL frame checksum mismatch";
                break;
            }

            ipc::BufferReader reader(payload);
            uint8_t op_raw = 0;
            InspectedWalFrame frame;
            frame.index = frame_index;
            frame.offset = frame_start;
            frame.payload_bytes = len;
            frame.checksum = stored_hash;
            bool payload_ok = reader.readU8(op_raw);

            if (payload_ok) {
                switch (static_cast<db::WalOp>(op_raw)) {
                    case db::WalOp::PUT:
                        frame.op = "PUT";
                        if (!reader.readString(frame.table) ||
                            !reader.readString(frame.key) ||
                            !reader.readCell(frame.value)) {
                            payload_ok = false;
                        } else {
                            frame.has_value = true;
                        }
                        break;
                    case db::WalOp::ERASE:
                        frame.op = "ERASE";
                        if (!reader.readString(frame.table) || !reader.readString(frame.key)) {
                            payload_ok = false;
                        }
                        break;
                    case db::WalOp::DROP_TABLE:
                        frame.op = "DROP_TABLE";
                        if (!reader.readString(frame.table)) payload_ok = false;
                        break;
                    case db::WalOp::CLEAR:
                        frame.op = "CLEAR";
                        break;
                    case db::WalOp::TOMBSTONE_KEY:
                        frame.op = "TOMBSTONE_KEY";
                        if (!reader.readString(frame.table) || !reader.readString(frame.key)) {
                            payload_ok = false;
                        }
                        break;
                    case db::WalOp::TOMBSTONE_TABLE:
                        frame.op = "TOMBSTONE_TABLE";
                        if (!reader.readString(frame.table)) payload_ok = false;
                        break;
                    case db::WalOp::CREATE_TABLE:
                        frame.op = "CREATE_TABLE";
                        if (!reader.readString(frame.table)) payload_ok = false;
                        break;
                    case db::WalOp::CLEAR_OVERLAY: {
                        frame.op = "CLEAR_OVERLAY";
                        uint32_t count = 0;
                        if (!reader.readU32(count) || count > 1'000'000U) {
                            payload_ok = false;
                            break;
                        }
                        for (uint32_t i = 0; i < count; ++i) {
                            std::string table;
                            if (!reader.readString(table)) {
                                payload_ok = false;
                                break;
                            }
                            addTableUnique(out.tables, table);
                        }
                        break;
                    }
                    default:
                        payload_ok = false;
                        break;
                }
            }

            if (!payload_ok || reader.remaining() != 0) {
                out.corrupt = true;
                out.checksum_valid = false;
                out.trailing_status = "invalid_payload";
                out.trailing_bytes = bytes.size() - frame_start;
                out.error = "invalid WAL frame payload";
                break;
            }

            out.op_counts[frame.op]++;
            addTableUnique(out.tables, frame.table);
            out.frames.push_back(std::move(frame));
            out.valid_frames++;
            ++frame_index;
        }

        if (out.trailing_status.empty()) out.trailing_status = "clean";
        out.ok = out.header_valid && out.checksum_valid &&
                 !out.truncated && !out.corrupt && out.error.empty();
        return out.ok;
    }

    [[nodiscard]] static bool inspectFile(const std::filesystem::path& path,
                                          InspectionResult& out,
                                          std::string* error = nullptr,
                                          const storage::MasterKey* key = nullptr) {
        out = InspectionResult{};
        out.file = path.string();

        std::vector<uint8_t> raw;
        std::error_code ec;
        if (!platform::read_file(path, raw, &ec)) {
            const std::string detail = ec ? ec.message() : std::string("read failed");
            out.error = "cannot read '" + path.string() + "': " + detail;
            if (error) *error = out.error;
            return false;
        }
        out.size_bytes = raw.size();

        auto hasMagic = [&](const auto& magic) {
            return raw.size() >= magic.size() &&
                   std::memcmp(raw.data(), magic.data(), magic.size()) == 0;
        };

        if (hasMagic(db::MAGIC_WAL)) {
            out.kind = InspectionKind::Wal;
            (void)inspectWal(raw, out.wal);
            out.error = out.wal.error;
            return true;
        }
        if (hasMagic(vault_format::MAGIC_V1) || hasMagic(vault_format::MAGIC_V2) ||
            hasMagic(vault_format::MAGIC_V3) || hasMagic(storage::MAGIC_KEYED)) {
            out.kind = InspectionKind::Vault;
            (void)inspectVault(raw, out.vault, key);
            out.error = out.vault.error;
            return true;
        }

        out.error = "unrecognized file format (expected VORDB001-004 or VORWAL01)";
        if (error) *error = out.error;
        return false;
    }

    [[nodiscard]] static bool isHealthy(const InspectionResult& result) noexcept {
        return result.ok();
    }

    [[nodiscard]] static std::string renderText(const InspectionResult& result,
                                                const InspectOptions& options = {}) {
        std::string out;
        out += "File: " + result.file + "\n";

        if (result.kind == InspectionKind::Vault) {
            const auto& v = result.vault;
            out += "Format: " + (v.format.empty() ? std::string("unknown") : v.format) + "\n";
            out += std::format("Size: {} bytes\n", v.size_bytes);
            out += std::string("Header: ") + (v.header_valid ? "ok" : "FAILED") + "\n";
            if (v.header_valid) {
                out += std::string("Checksum: ") + (v.checksum_valid ? "ok" : "FAILED");
                out += std::format(" (expected {}, computed {})\n",
                                   hex64(v.expected_checksum), hex64(v.computed_checksum));
            }
            if (!v.error.empty()) out += "Error: " + v.error + "\n";
            out += std::format("Tables: {} ({} records)\n", v.tables.size(), v.total_records);
            for (const auto& table : v.tables) {
                if (options.table && table.name != *options.table) continue;
                out += std::format("  {}: {} records", table.name, table.parsed_records);
                if (table.tombstone_count > 0) {
                    out += std::format(" + {} tombstone(s)", table.tombstone_count);
                }
                if (!table.counts_match) {
                    out += std::format(" (declared {}, count mismatch)",
                                       table.declared_records);
                }
                out += "\n";
            }
            if (options.table) {
                bool any = false;
                for (const auto& table : v.tables) {
                    if (table.name == *options.table) any = true;
                }
                if (!any) out += "  " + *options.table + ": not found\n";
            }
            if (options.key) {
                const auto found = findVaultKey(v, options);
                if (!found) {
                    out += "Key lookup: " + *options.key + " -> not found\n";
                } else {
                    const auto& rec = *found->record;
                    out += std::format("Key lookup: {}/{} (type {}, timestamp {} ns): ",
                                       found->table, rec.key, rec.type_id, rec.timestamp_ns);
                    if (rec.value_valid) {
                        appendHumanValue(out, rec.value);
                    } else {
                        out += "<invalid>";
                    }
                    out += "\n";
                }
            }
            return out;
        }

        if (result.kind == InspectionKind::Wal) {
            const auto& w = result.wal;
            out += "Format: " + (w.format.empty() ? std::string("unknown") : w.format) + "\n";
            out += std::format("Size: {} bytes\n", w.size_bytes);
            out += std::string("Header: ") + (w.header_valid ? "ok" : "FAILED") + "\n";
            if (w.header_valid) {
                out += std::string("Checksum: ") + (w.checksum_valid ? "ok" : "FAILED") + "\n";
            }
            out += std::format("Pending frames: {}\n", w.valid_frames);
            out += "Truncation: " + w.trailing_status;
            if (w.trailing_bytes > 0) {
                out += std::format(" ({} trailing byte(s))", w.trailing_bytes);
            }
            out += "\n";
            if (!w.op_counts.empty()) {
                out += "Ops:";
                for (const auto& [op, count] : w.op_counts) {
                    out += " " + op + "=" + std::to_string(count);
                }
                out += "\n";
            }
            if (!w.tables.empty()) {
                out += "Tables:";
                for (const auto& table : w.tables) out += " " + table;
                out += "\n";
            }
            if (!w.error.empty()) out += "Error: " + w.error + "\n";
            if (options.key) {
                const auto matches = findWalKey(w, options);
                if (matches.empty()) {
                    out += "Key lookup: " + *options.key + " -> not found\n";
                } else {
                    for (const auto* frame : matches) {
                        out += std::format("Key lookup: frame #{} {} {}/{}",
                                           frame->index, frame->op, frame->table, frame->key);
                        if (frame->has_value) {
                            out += " = ";
                            appendHumanValue(out, frame->value);
                        }
                        out += "\n";
                    }
                }
            }
            return out;
        }

        if (!result.error.empty()) out += "Error: " + result.error + "\n";
        return out;
    }

    [[nodiscard]] static std::string renderJson(const InspectionResult& result,
                                                const InspectOptions& options = {}) {
        std::string out;
        out += "{\n";
        out += "  \"file\": ";
        appendJsonEscaped(out, result.file);
        out += ",\n";
        out += std::string("  \"kind\": \"") +
               (result.kind == InspectionKind::Vault ? "vault" :
                result.kind == InspectionKind::Wal ? "wal" : "unknown") + "\",\n";

        if (result.kind == InspectionKind::Vault) {
            const auto& v = result.vault;
            out += "  \"format\": ";
            appendJsonEscaped(out, v.format);
            out += ",\n";
            out += std::string("  \"ok\": ") + (v.ok ? "true" : "false") + ",\n";
            out += std::format("  \"size_bytes\": {},\n", v.size_bytes);
            out += std::string("  \"header_valid\": ") + (v.header_valid ? "true" : "false") + ",\n";
            out += std::string("  \"checksum_valid\": ") + (v.checksum_valid ? "true" : "false") + ",\n";
            out += "  \"expected_checksum\": \"" + hex64(v.expected_checksum) + "\",\n";
            out += "  \"computed_checksum\": \"" + hex64(v.computed_checksum) + "\",\n";
            out += std::format("  \"record_count\": {},\n", v.total_records);
            out += std::format("  \"declared_record_count\": {},\n", v.declared_total_records);
            out += "  \"tables\": [";
            bool first = true;
            for (const auto& table : v.tables) {
                if (options.table && table.name != *options.table) continue;
                if (!first) out += ",";
                first = false;
                out += "\n    {\"name\": ";
                appendJsonEscaped(out, table.name);
                out += std::format(", \"mode\": {}, \"declared_records\": {}, \"parsed_records\": {}, "
                                   "\"tombstones\": {}, \"counts_match\": {}}}",
                                   table.mode, table.declared_records, table.parsed_records,
                                   table.tombstone_count,
                                   table.counts_match ? "true" : "false");
            }
            if (!first) out += "\n  ";
            out += "],\n";

            if (options.key) {
                const auto found = findVaultKey(v, options);
                out += "  \"lookup\": {\n";
                out += "    \"key\": ";
                appendJsonEscaped(out, *options.key);
                out += ",\n";
                out += std::string("    \"found\": ") + (found ? "true" : "false");
                if (found) {
                    const auto& rec = *found->record;
                    out += ",\n    \"table\": ";
                    appendJsonEscaped(out, found->table);
                    out += std::format(",\n    \"type\": \"{}\",\n    \"type_id\": {}",
                                       cellTypeName(rec.value), rec.type_id);
                    out += std::format(",\n    \"timestamp_ns\": {}", rec.timestamp_ns);
                    out += ",\n    \"value\": ";
                    if (rec.value_valid) {
                        appendJsonValue(out, rec.value);
                    } else {
                        out += "null";
                    }
                    out += "\n";
                } else {
                    out += "\n";
                }
                out += "  },\n";
            }

            out += "  \"error\": ";
            appendJsonEscaped(out, v.error);
            out += "\n}\n";
            return out;
        }

        if (result.kind == InspectionKind::Wal) {
            const auto& w = result.wal;
            out += "  \"format\": ";
            appendJsonEscaped(out, w.format);
            out += ",\n";
            out += std::string("  \"ok\": ") + (w.ok ? "true" : "false") + ",\n";
            out += std::format("  \"size_bytes\": {},\n", w.size_bytes);
            out += std::string("  \"header_valid\": ") + (w.header_valid ? "true" : "false") + ",\n";
            out += std::string("  \"checksum_valid\": ") + (w.checksum_valid ? "true" : "false") + ",\n";
            out += std::format("  \"valid_frames\": {},\n", w.valid_frames);
            out += std::format("  \"pending_frames\": {},\n", w.valid_frames);
            out += std::string("  \"truncated\": ") + (w.truncated ? "true" : "false") + ",\n";
            out += std::string("  \"corrupt\": ") + (w.corrupt ? "true" : "false") + ",\n";
            out += std::format("  \"trailing_bytes\": {},\n", w.trailing_bytes);
            out += "  \"trailing_status\": ";
            appendJsonEscaped(out, w.trailing_status);
            out += ",\n";
            out += "  \"op_counts\": {";
            bool first_op = true;
            for (const auto& [op, count] : w.op_counts) {
                if (!first_op) out += ", ";
                first_op = false;
                appendJsonEscaped(out, op);
                out += ": " + std::to_string(count);
            }
            out += "},\n";
            out += "  \"tables\": [";
            for (std::size_t i = 0; i < w.tables.size(); ++i) {
                if (i > 0) out += ", ";
                appendJsonEscaped(out, w.tables[i]);
            }
            out += "],\n";

            if (options.key) {
                const auto matches = findWalKey(w, options);
                out += "  \"lookup\": {\n    \"key\": ";
                appendJsonEscaped(out, *options.key);
                out += std::format(",\n    \"found\": {},\n    \"matches\": [",
                                   matches.empty() ? "false" : "true");
                bool first_match = true;
                for (const auto* frame : matches) {
                    if (!first_match) out += ",";
                    first_match = false;
                    out += "\n      {\"frame\": " + std::to_string(frame->index) + ", \"op\": ";
                    appendJsonEscaped(out, frame->op);
                    out += ", \"table\": ";
                    appendJsonEscaped(out, frame->table);
                    out += ", \"key\": ";
                    appendJsonEscaped(out, frame->key);
                    if (frame->has_value) {
                        out += ", \"type\": \"" + std::string(cellTypeName(frame->value)) + "\"";
                        out += ", \"value\": ";
                        appendJsonValue(out, frame->value);
                    }
                    out += "}";
                }
                if (!first_match) out += "\n    ";
                out += "]\n  },\n";
            }

            out += "  \"error\": ";
            appendJsonEscaped(out, w.error);
            out += "\n}\n";
            return out;
        }

        out += "  \"ok\": false,\n";
        out += "  \"error\": ";
        appendJsonEscaped(out, result.error);
        out += "\n}\n";
        return out;
    }
};

} // namespace vork::fs
