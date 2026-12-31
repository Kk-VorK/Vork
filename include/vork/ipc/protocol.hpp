#pragma once

#include "../core/platform.hpp"
#include "../db/vordb.hpp"
#include <vork/math/space.hpp>
#include "../sys/moment.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace vork::ipc {

inline constexpr std::array<char, 4> MAGIC_KIPC = {'K', 'I', 'P', 'C'};
inline constexpr uint8_t PROTOCOL_VERSION_LEGACY = 0x01;
inline constexpr uint8_t PROTOCOL_VERSION = 0x02;
inline constexpr std::size_t HEADER_SIZE = 16;
inline constexpr std::size_t MAX_PAYLOAD_SIZE = 32 * 1024 * 1024; // 32 MiB safe limit
inline constexpr std::size_t MAX_VAULT_NAME_LEN = 64;
inline constexpr std::size_t MAX_TABLE_NAME_LEN = 64;
inline constexpr std::size_t MAX_KEY_NAME_LEN = 256;

enum class OpCode : uint8_t {
    // Requests (Client -> Daemon)
    PING         = 0x01,
    PUT          = 0x10,
    GET          = 0x11,
    ERASE        = 0x12,
    CONTAINS     = 0x13,
    KEYS         = 0x14,
    SIZE         = 0x15,
    SCAN_PREFIX  = 0x16,
    SCAN_RANGE   = 0x17,
    LAST_N       = 0x18,
    PURGE_TTL    = 0x19,

    CREATE_TABLE = 0x20,
    DROP_TABLE   = 0x21,
    HAS_TABLE    = 0x22,
    TABLES       = 0x23,
    CLEAR_VAULT  = 0x24,

    SAVE_NOW     = 0x30,
    TELEMETRY    = 0x31,

    // Overlay vault administration (Client -> Daemon)
    MOUNT_OVERLAY   = 0x32,
    UNMOUNT_OVERLAY = 0x33,
    MERGE_OVERLAY   = 0x34,
    OVERLAY_STATUS  = 0x35,
    CLUSTER_STATUS  = 0x36,
    CLUSTER_SYNC    = 0x37,
    VAULT_BACKUP        = 0x38,
    VAULT_BACKUP_VERIFY = 0x39,
    VAULT_REKEY         = 0x3A,
    METRICS             = 0x3B,

    // Responses (Daemon -> Client)
    OK           = 0x80,
    NOT_FOUND    = 0x81,
    ERR_INVALID  = 0x82,
    ERR_ACCESS   = 0x83,
    ERR_INTERNAL = 0x84
};

// ---------------------------------------------------------------------------
// KIPC0002 3x3-bit orthogonal route encoding: [Domain | Verb | Mode]
//
//   bits 15..9: reserved protocol flags (7 bits)
//   bits  8..6: RouteDomain (3 bits)
//   bits  5..3: RouteVerb   (3 bits)
//   bits  2..0: RouteMode   (3 bits)
// ---------------------------------------------------------------------------
inline constexpr uint16_t ROUTE_MASK = 0x01FF;
inline constexpr uint16_t ROUTE_FLAGS_MASK = 0xFE00;
inline constexpr uint16_t INVALID_ROUTE = 0xFFFF;

enum class RouteDomain : uint8_t {
    System  = 0,
    KV      = 1,
    Table   = 2,
    TTL     = 3,
    Batch   = 4,
    Overlay = 5,
    Config  = 6,
    Admin   = 7
};

enum class RouteVerb : uint8_t {
    Read    = 0,
    Write   = 1,
    Delete  = 2,
    List    = 3,
    Scan    = 4,
    Merge   = 5,
    Stats   = 6,
    Control = 7
};

enum class RouteMode : uint8_t {
    Auto   = 0,
    Int64  = 1,
    Double = 2,
    Bool   = 3,
    String = 4,
    R3     = 5,
    Moment = 6,
    Bytes  = 7
};

[[nodiscard]] constexpr uint16_t encodeRoute(RouteDomain domain,
                                             RouteVerb verb,
                                             RouteMode mode) noexcept {
    return static_cast<uint16_t>(
        (static_cast<uint16_t>(domain) & 0x7u) << 6 |
        (static_cast<uint16_t>(verb) & 0x7u) << 3 |
        (static_cast<uint16_t>(mode) & 0x7u));
}

struct RouteFields {
    RouteDomain domain{RouteDomain::System};
    RouteVerb verb{RouteVerb::Read};
    RouteMode mode{RouteMode::Auto};
};

[[nodiscard]] constexpr RouteFields decodeRoute(uint16_t code) noexcept {
    return RouteFields{
        static_cast<RouteDomain>((code >> 6) & 0x7u),
        static_cast<RouteVerb>((code >> 3) & 0x7u),
        static_cast<RouteMode>(code & 0x7u)};
}

[[nodiscard]] constexpr uint8_t routeFlags(uint16_t code) noexcept {
    return static_cast<uint8_t>((code >> 9) & 0x7Fu);
}

[[nodiscard]] constexpr bool isMutatingVerb(RouteVerb verb) noexcept {
    return verb == RouteVerb::Write || verb == RouteVerb::Delete || verb == RouteVerb::Merge;
}

struct RouteCode {
    uint16_t raw{0};

    constexpr RouteCode() noexcept = default;
    constexpr RouteCode(uint16_t bits) noexcept : raw(bits) {}

    [[nodiscard]] constexpr operator uint16_t() const noexcept { return raw; }
    [[nodiscard]] constexpr bool operator==(const RouteCode& other) const noexcept = default;

    [[nodiscard]] constexpr RouteFields fields() const noexcept { return decodeRoute(raw); }
    [[nodiscard]] constexpr RouteDomain domain() const noexcept { return fields().domain; }
    [[nodiscard]] constexpr RouteVerb verb() const noexcept { return fields().verb; }
    [[nodiscard]] constexpr RouteMode mode() const noexcept { return fields().mode; }
    [[nodiscard]] constexpr uint8_t flags() const noexcept { return routeFlags(raw); }
    [[nodiscard]] constexpr bool isWrite() const noexcept { return isMutatingVerb(verb()); }
    [[nodiscard]] constexpr bool isValid() const noexcept { return raw != INVALID_ROUTE; }

    [[nodiscard]] static constexpr RouteCode invalid() noexcept { return RouteCode{INVALID_ROUTE}; }

    [[nodiscard]] static constexpr RouteCode fromOpCode(OpCode op) noexcept {
        switch (op) {
            case OpCode::PING:             return RouteCode{encodeRoute(RouteDomain::System, RouteVerb::Read, RouteMode::Auto)};
            case OpCode::PUT:              return RouteCode{encodeRoute(RouteDomain::KV, RouteVerb::Write, RouteMode::Auto)};
            case OpCode::GET:              return RouteCode{encodeRoute(RouteDomain::KV, RouteVerb::Read, RouteMode::Auto)};
            case OpCode::ERASE:            return RouteCode{encodeRoute(RouteDomain::KV, RouteVerb::Delete, RouteMode::Auto)};
            case OpCode::CONTAINS:         return RouteCode{encodeRoute(RouteDomain::KV, RouteVerb::Read, RouteMode::Bool)};
            case OpCode::KEYS:             return RouteCode{encodeRoute(RouteDomain::KV, RouteVerb::List, RouteMode::String)};
            case OpCode::SIZE:             return RouteCode{encodeRoute(RouteDomain::KV, RouteVerb::Stats, RouteMode::Int64)};
            case OpCode::SCAN_PREFIX:      return RouteCode{encodeRoute(RouteDomain::KV, RouteVerb::Scan, RouteMode::String)};
            case OpCode::SCAN_RANGE:       return RouteCode{encodeRoute(RouteDomain::KV, RouteVerb::Scan, RouteMode::Auto)};
            case OpCode::LAST_N:           return RouteCode{encodeRoute(RouteDomain::KV, RouteVerb::Scan, RouteMode::Moment)};
            case OpCode::PURGE_TTL:        return RouteCode{encodeRoute(RouteDomain::TTL, RouteVerb::Delete, RouteMode::Int64)};
            case OpCode::CREATE_TABLE:     return RouteCode{encodeRoute(RouteDomain::Table, RouteVerb::Write, RouteMode::Auto)};
            case OpCode::DROP_TABLE:       return RouteCode{encodeRoute(RouteDomain::Table, RouteVerb::Delete, RouteMode::Auto)};
            case OpCode::HAS_TABLE:        return RouteCode{encodeRoute(RouteDomain::Table, RouteVerb::Read, RouteMode::Bool)};
            case OpCode::TABLES:           return RouteCode{encodeRoute(RouteDomain::Table, RouteVerb::List, RouteMode::String)};
            case OpCode::CLEAR_VAULT:      return RouteCode{encodeRoute(RouteDomain::Admin, RouteVerb::Delete, RouteMode::Auto)};
            case OpCode::SAVE_NOW:         return RouteCode{encodeRoute(RouteDomain::Admin, RouteVerb::Write, RouteMode::Auto)};
            case OpCode::TELEMETRY:        return RouteCode{encodeRoute(RouteDomain::System, RouteVerb::Stats, RouteMode::Auto)};
            case OpCode::MOUNT_OVERLAY:    return RouteCode{encodeRoute(RouteDomain::Overlay, RouteVerb::Write, RouteMode::Auto)};
            case OpCode::UNMOUNT_OVERLAY:  return RouteCode{encodeRoute(RouteDomain::Overlay, RouteVerb::Delete, RouteMode::Auto)};
            case OpCode::MERGE_OVERLAY:    return RouteCode{encodeRoute(RouteDomain::Overlay, RouteVerb::Merge, RouteMode::Auto)};
            case OpCode::OVERLAY_STATUS:   return RouteCode{encodeRoute(RouteDomain::Overlay, RouteVerb::Stats, RouteMode::Auto)};
            case OpCode::CLUSTER_STATUS:   return RouteCode{encodeRoute(RouteDomain::Admin, RouteVerb::Stats, RouteMode::Auto)};
            case OpCode::CLUSTER_SYNC:     return RouteCode{encodeRoute(RouteDomain::Admin, RouteVerb::Merge, RouteMode::Auto)};
            case OpCode::VAULT_BACKUP:        return RouteCode{encodeRoute(RouteDomain::Admin, RouteVerb::Write, RouteMode::String)};
            case OpCode::VAULT_BACKUP_VERIFY: return RouteCode{encodeRoute(RouteDomain::Admin, RouteVerb::Read, RouteMode::String)};
            case OpCode::VAULT_REKEY:         return RouteCode{encodeRoute(RouteDomain::Admin, RouteVerb::Merge, RouteMode::String)};
            case OpCode::METRICS:             return RouteCode{encodeRoute(RouteDomain::System, RouteVerb::Stats, RouteMode::String)};
            case OpCode::OK:               return RouteCode{encodeRoute(RouteDomain::Admin, RouteVerb::Control, RouteMode::Auto)};
            case OpCode::NOT_FOUND:        return RouteCode{encodeRoute(RouteDomain::Admin, RouteVerb::Control, RouteMode::Int64)};
            case OpCode::ERR_INVALID:      return RouteCode{encodeRoute(RouteDomain::Admin, RouteVerb::Control, RouteMode::Double)};
            case OpCode::ERR_ACCESS:       return RouteCode{encodeRoute(RouteDomain::Admin, RouteVerb::Control, RouteMode::Bool)};
            case OpCode::ERR_INTERNAL:     return RouteCode{encodeRoute(RouteDomain::Admin, RouteVerb::Control, RouteMode::String)};
        }
        return RouteCode::invalid();
    }

    [[nodiscard]] constexpr std::optional<OpCode> toOpCode() const noexcept {
        switch (raw & ROUTE_MASK) {
            case encodeRoute(RouteDomain::System, RouteVerb::Read, RouteMode::Auto):         return OpCode::PING;
            case encodeRoute(RouteDomain::KV, RouteVerb::Write, RouteMode::Auto):            return OpCode::PUT;
            case encodeRoute(RouteDomain::KV, RouteVerb::Read, RouteMode::Auto):             return OpCode::GET;
            case encodeRoute(RouteDomain::KV, RouteVerb::Delete, RouteMode::Auto):           return OpCode::ERASE;
            case encodeRoute(RouteDomain::KV, RouteVerb::Read, RouteMode::Bool):             return OpCode::CONTAINS;
            case encodeRoute(RouteDomain::KV, RouteVerb::List, RouteMode::String):           return OpCode::KEYS;
            case encodeRoute(RouteDomain::KV, RouteVerb::Stats, RouteMode::Int64):           return OpCode::SIZE;
            case encodeRoute(RouteDomain::KV, RouteVerb::Scan, RouteMode::String):           return OpCode::SCAN_PREFIX;
            case encodeRoute(RouteDomain::KV, RouteVerb::Scan, RouteMode::Auto):             return OpCode::SCAN_RANGE;
            case encodeRoute(RouteDomain::KV, RouteVerb::Scan, RouteMode::Moment):           return OpCode::LAST_N;
            case encodeRoute(RouteDomain::TTL, RouteVerb::Delete, RouteMode::Int64):         return OpCode::PURGE_TTL;
            case encodeRoute(RouteDomain::Table, RouteVerb::Write, RouteMode::Auto):         return OpCode::CREATE_TABLE;
            case encodeRoute(RouteDomain::Table, RouteVerb::Delete, RouteMode::Auto):        return OpCode::DROP_TABLE;
            case encodeRoute(RouteDomain::Table, RouteVerb::Read, RouteMode::Bool):          return OpCode::HAS_TABLE;
            case encodeRoute(RouteDomain::Table, RouteVerb::List, RouteMode::String):        return OpCode::TABLES;
            case encodeRoute(RouteDomain::Admin, RouteVerb::Delete, RouteMode::Auto):        return OpCode::CLEAR_VAULT;
            case encodeRoute(RouteDomain::Admin, RouteVerb::Write, RouteMode::Auto):         return OpCode::SAVE_NOW;
            case encodeRoute(RouteDomain::System, RouteVerb::Stats, RouteMode::Auto):        return OpCode::TELEMETRY;
            case encodeRoute(RouteDomain::Overlay, RouteVerb::Write, RouteMode::Auto):       return OpCode::MOUNT_OVERLAY;
            case encodeRoute(RouteDomain::Overlay, RouteVerb::Delete, RouteMode::Auto):      return OpCode::UNMOUNT_OVERLAY;
            case encodeRoute(RouteDomain::Overlay, RouteVerb::Merge, RouteMode::Auto):       return OpCode::MERGE_OVERLAY;
            case encodeRoute(RouteDomain::Overlay, RouteVerb::Stats, RouteMode::Auto):       return OpCode::OVERLAY_STATUS;
            case encodeRoute(RouteDomain::Admin, RouteVerb::Stats, RouteMode::Auto):         return OpCode::CLUSTER_STATUS;
            case encodeRoute(RouteDomain::Admin, RouteVerb::Merge, RouteMode::Auto):         return OpCode::CLUSTER_SYNC;
            case encodeRoute(RouteDomain::Admin, RouteVerb::Write, RouteMode::String):       return OpCode::VAULT_BACKUP;
            case encodeRoute(RouteDomain::Admin, RouteVerb::Read, RouteMode::String):        return OpCode::VAULT_BACKUP_VERIFY;
            case encodeRoute(RouteDomain::Admin, RouteVerb::Merge, RouteMode::String):       return OpCode::VAULT_REKEY;
            case encodeRoute(RouteDomain::System, RouteVerb::Stats, RouteMode::String):      return OpCode::METRICS;
            case encodeRoute(RouteDomain::Admin, RouteVerb::Control, RouteMode::Auto):       return OpCode::OK;
            case encodeRoute(RouteDomain::Admin, RouteVerb::Control, RouteMode::Int64):      return OpCode::NOT_FOUND;
            case encodeRoute(RouteDomain::Admin, RouteVerb::Control, RouteMode::Double):     return OpCode::ERR_INVALID;
            case encodeRoute(RouteDomain::Admin, RouteVerb::Control, RouteMode::Bool):       return OpCode::ERR_ACCESS;
            case encodeRoute(RouteDomain::Admin, RouteVerb::Control, RouteMode::String):     return OpCode::ERR_INTERNAL;
            default: return std::nullopt;
        }
    }
};

namespace routes {
inline constexpr RouteCode Ping            = RouteCode::fromOpCode(OpCode::PING);
inline constexpr RouteCode Put             = RouteCode::fromOpCode(OpCode::PUT);
inline constexpr RouteCode Get             = RouteCode::fromOpCode(OpCode::GET);
inline constexpr RouteCode Erase           = RouteCode::fromOpCode(OpCode::ERASE);
inline constexpr RouteCode Contains        = RouteCode::fromOpCode(OpCode::CONTAINS);
inline constexpr RouteCode Keys            = RouteCode::fromOpCode(OpCode::KEYS);
inline constexpr RouteCode Size            = RouteCode::fromOpCode(OpCode::SIZE);
inline constexpr RouteCode ScanPrefix      = RouteCode::fromOpCode(OpCode::SCAN_PREFIX);
inline constexpr RouteCode ScanRange       = RouteCode::fromOpCode(OpCode::SCAN_RANGE);
inline constexpr RouteCode LastN           = RouteCode::fromOpCode(OpCode::LAST_N);
inline constexpr RouteCode PurgeTtl        = RouteCode::fromOpCode(OpCode::PURGE_TTL);
inline constexpr RouteCode CreateTable     = RouteCode::fromOpCode(OpCode::CREATE_TABLE);
inline constexpr RouteCode DropTable       = RouteCode::fromOpCode(OpCode::DROP_TABLE);
inline constexpr RouteCode HasTable        = RouteCode::fromOpCode(OpCode::HAS_TABLE);
inline constexpr RouteCode Tables          = RouteCode::fromOpCode(OpCode::TABLES);
inline constexpr RouteCode ClearVault      = RouteCode::fromOpCode(OpCode::CLEAR_VAULT);
inline constexpr RouteCode SaveNow         = RouteCode::fromOpCode(OpCode::SAVE_NOW);
inline constexpr RouteCode Telemetry       = RouteCode::fromOpCode(OpCode::TELEMETRY);
inline constexpr RouteCode MountOverlay    = RouteCode::fromOpCode(OpCode::MOUNT_OVERLAY);
inline constexpr RouteCode UnmountOverlay  = RouteCode::fromOpCode(OpCode::UNMOUNT_OVERLAY);
inline constexpr RouteCode MergeOverlay    = RouteCode::fromOpCode(OpCode::MERGE_OVERLAY);
inline constexpr RouteCode OverlayStatus   = RouteCode::fromOpCode(OpCode::OVERLAY_STATUS);
inline constexpr RouteCode ClusterStatus   = RouteCode::fromOpCode(OpCode::CLUSTER_STATUS);
inline constexpr RouteCode ClusterSync     = RouteCode::fromOpCode(OpCode::CLUSTER_SYNC);
inline constexpr RouteCode VaultBackup        = RouteCode::fromOpCode(OpCode::VAULT_BACKUP);
inline constexpr RouteCode VaultBackupVerify  = RouteCode::fromOpCode(OpCode::VAULT_BACKUP_VERIFY);
inline constexpr RouteCode VaultRekey         = RouteCode::fromOpCode(OpCode::VAULT_REKEY);
inline constexpr RouteCode Metrics            = RouteCode::fromOpCode(OpCode::METRICS);
inline constexpr RouteCode Ok              = RouteCode::fromOpCode(OpCode::OK);
inline constexpr RouteCode NotFound        = RouteCode::fromOpCode(OpCode::NOT_FOUND);
inline constexpr RouteCode ErrInvalid      = RouteCode::fromOpCode(OpCode::ERR_INVALID);
inline constexpr RouteCode ErrAccess       = RouteCode::fromOpCode(OpCode::ERR_ACCESS);
inline constexpr RouteCode ErrInternal     = RouteCode::fromOpCode(OpCode::ERR_INTERNAL);
} // namespace routes

inline constexpr std::array<uint16_t, 256> makeLegacyRouteTable() noexcept {
    std::array<uint16_t, 256> table{};
    table.fill(INVALID_ROUTE);
    const std::array<OpCode, 33> opcodes = {
        OpCode::PING, OpCode::PUT, OpCode::GET, OpCode::ERASE, OpCode::CONTAINS,
        OpCode::KEYS, OpCode::SIZE, OpCode::SCAN_PREFIX, OpCode::SCAN_RANGE,
        OpCode::LAST_N, OpCode::PURGE_TTL, OpCode::CREATE_TABLE, OpCode::DROP_TABLE,
        OpCode::HAS_TABLE, OpCode::TABLES, OpCode::CLEAR_VAULT, OpCode::SAVE_NOW,
        OpCode::TELEMETRY, OpCode::MOUNT_OVERLAY, OpCode::UNMOUNT_OVERLAY,
        OpCode::MERGE_OVERLAY, OpCode::OVERLAY_STATUS, OpCode::CLUSTER_STATUS,
        OpCode::CLUSTER_SYNC, OpCode::VAULT_BACKUP, OpCode::VAULT_BACKUP_VERIFY,
        OpCode::VAULT_REKEY, OpCode::METRICS, OpCode::OK, OpCode::NOT_FOUND,
        OpCode::ERR_INVALID, OpCode::ERR_ACCESS, OpCode::ERR_INTERNAL};
    for (OpCode op : opcodes) {
        table[static_cast<uint8_t>(op)] = RouteCode::fromOpCode(op).raw;
    }
    return table;
}

inline constexpr std::array<uint16_t, 256> LEGACY_OPCODE_ROUTES = makeLegacyRouteTable();
static_assert(LEGACY_OPCODE_ROUTES.size() == 256);
static_assert(sizeof(LEGACY_OPCODE_ROUTES) == 512);

struct KIPCHeader {
    uint8_t version{PROTOCOL_VERSION};
    RouteCode route{};
    uint16_t legacy_flags{0};
    uint32_t payload_len{0};
    uint32_t sequence_id{0};

    [[nodiscard]] static constexpr KIPCHeader forRoute(RouteCode code,
                                                       uint32_t len = 0,
                                                       uint32_t seq = 0,
                                                       uint8_t ver = PROTOCOL_VERSION) noexcept {
        KIPCHeader header;
        header.version = ver;
        header.route = code;
        header.payload_len = len;
        header.sequence_id = seq;
        return header;
    }

    [[nodiscard]] static constexpr KIPCHeader forLegacy(OpCode op,
                                                        uint32_t len = 0,
                                                        uint32_t seq = 0) noexcept {
        KIPCHeader header;
        header.version = PROTOCOL_VERSION_LEGACY;
        header.route = RouteCode::fromOpCode(op);
        header.payload_len = len;
        header.sequence_id = seq;
        return header;
    }

    [[nodiscard]] static constexpr KIPCHeader forStatus(uint8_t ver,
                                                        OpCode status,
                                                        uint32_t seq,
                                                        uint32_t len = 0) noexcept {
        KIPCHeader header;
        header.version = ver;
        header.route = RouteCode::fromOpCode(status);
        header.payload_len = len;
        header.sequence_id = seq;
        return header;
    }

    [[nodiscard]] std::array<uint8_t, HEADER_SIZE> serialize() const noexcept {
        std::array<uint8_t, HEADER_SIZE> buf{};
        std::memcpy(buf.data(), MAGIC_KIPC.data(), 4);
        buf[4] = version;
        if (version == PROTOCOL_VERSION_LEGACY) {
            const auto op = route.toOpCode();
            buf[5] = op ? static_cast<uint8_t>(*op) : 0;
            std::memcpy(buf.data() + 6, &legacy_flags, sizeof(uint16_t));
        } else {
            uint16_t route_bits = route.raw;
            std::memcpy(buf.data() + 5, &route_bits, sizeof(uint16_t));
            buf[7] = 0;
        }
        std::memcpy(buf.data() + 8, &payload_len, sizeof(uint32_t));
        std::memcpy(buf.data() + 12, &sequence_id, sizeof(uint32_t));
        return buf;
    }

    [[nodiscard]] static bool deserialize(std::span<const uint8_t, HEADER_SIZE> buf,
                                          KIPCHeader& out) noexcept {
        if (std::memcmp(buf.data(), MAGIC_KIPC.data(), 4) != 0) return false;

        KIPCHeader parsed;
        parsed.version = buf[4];
        if (parsed.version == PROTOCOL_VERSION_LEGACY) {
            parsed.route = RouteCode{LEGACY_OPCODE_ROUTES[buf[5]]};
            std::memcpy(&parsed.legacy_flags, buf.data() + 6, sizeof(uint16_t));
        } else if (parsed.version == PROTOCOL_VERSION) {
            uint16_t route_bits = 0;
            std::memcpy(&route_bits, buf.data() + 5, sizeof(uint16_t));
            if (buf[7] != 0 || (route_bits & ROUTE_FLAGS_MASK) != 0) return false;
            parsed.route = RouteCode{static_cast<uint16_t>(route_bits & ROUTE_MASK)};
            parsed.legacy_flags = 0;
        } else {
            return false;
        }

        std::memcpy(&parsed.payload_len, buf.data() + 8, sizeof(uint32_t));
        std::memcpy(&parsed.sequence_id, buf.data() + 12, sizeof(uint32_t));
        if (parsed.payload_len > MAX_PAYLOAD_SIZE) return false;
        out = parsed;
        return true;
    }
};

// Strict vault name sanitization: blocks path traversal (../, /, \0, spaces)
[[nodiscard]] inline bool isValidVaultName(std::string_view name) noexcept {
    if (name.empty() || name.size() > MAX_VAULT_NAME_LEN) return false;
    return std::ranges::all_of(name, [](unsigned char c) {
        return std::isalnum(c) || c == '_' || c == '-';
    });
}

// Table name and key validation at the network/IPC edge (no NUL or control chars)
[[nodiscard]] inline bool isValidTableName(std::string_view name) noexcept {
    if (name.empty() || name.size() > MAX_TABLE_NAME_LEN) return false;
    return std::ranges::all_of(name, [](unsigned char c) {
        return std::isalnum(c) || c == '_' || c == '-';
    });
}

[[nodiscard]] inline bool isValidKeyText(std::string_view text, bool allow_empty) noexcept {
    if (text.size() > MAX_KEY_NAME_LEN) return false;
    if (text.empty()) return allow_empty;
    return std::ranges::none_of(text, [](unsigned char c) {
        return c < 0x20 || c == 0x7F;
    });
}

[[nodiscard]] inline bool isValidKey(std::string_view key) noexcept {
    return isValidKeyText(key, false);
}

// Sequential packer to build binary payloads unambiguously
class BufferWriter {
private:
    std::vector<uint8_t> buf_;

public:
    BufferWriter() = default;
    explicit BufferWriter(std::size_t reserve) { buf_.reserve(reserve); }

    void writeU8(uint8_t v) { buf_.push_back(v); }

    void writeU32(uint32_t v) {
        std::size_t pos = buf_.size();
        buf_.resize(pos + sizeof(uint32_t));
        std::memcpy(buf_.data() + pos, &v, sizeof(uint32_t));
    }

    void writeI64(int64_t v) {
        std::size_t pos = buf_.size();
        buf_.resize(pos + sizeof(int64_t));
        std::memcpy(buf_.data() + pos, &v, sizeof(int64_t));
    }

    void writeU64(uint64_t v) {
        std::size_t pos = buf_.size();
        buf_.resize(pos + sizeof(uint64_t));
        std::memcpy(buf_.data() + pos, &v, sizeof(uint64_t));
    }

    void writeString(std::string_view str) {
        writeU32(static_cast<uint32_t>(str.size()));
        if (!str.empty()) {
            std::size_t pos = buf_.size();
            buf_.resize(pos + str.size());
            std::memcpy(buf_.data() + pos, str.data(), str.size());
        }
    }

    void writeBytes(std::span<const uint8_t> data) {
        writeU32(static_cast<uint32_t>(data.size()));
        if (!data.empty()) {
            std::size_t pos = buf_.size();
            buf_.resize(pos + data.size());
            std::memcpy(buf_.data() + pos, data.data(), data.size());
        }
    }

    bool writeCell(const VorCell& cell) {
        uint8_t type_id = static_cast<uint8_t>(cell.index());
        writeU8(type_id);
        std::vector<uint8_t> raw = std::visit([](const auto& v) -> std::vector<uint8_t> {
            using T = std::decay_t<decltype(v)>;
            return VorTraits<T>::toBytes(v);
        }, cell);
        writeBytes(raw);
        return true;
    }

    [[nodiscard]] std::vector<uint8_t> extract() && noexcept {
        return std::move(buf_);
    }
};

// Sequential reader with strict bounds checking
class BufferReader {
private:
    std::span<const uint8_t> data_;
    std::size_t pos_{0};

public:
    explicit BufferReader(std::span<const uint8_t> data) noexcept : data_(data) {}

    [[nodiscard]] std::size_t remaining() const noexcept {
        return data_.size() - pos_;
    }

    bool readU8(uint8_t& out) noexcept {
        if (remaining() < 1) return false;
        out = data_[pos_++];
        return true;
    }

    bool readU32(uint32_t& out) noexcept {
        if (remaining() < sizeof(uint32_t)) return false;
        std::memcpy(&out, data_.data() + pos_, sizeof(uint32_t));
        pos_ += sizeof(uint32_t);
        return true;
    }

    bool readI64(int64_t& out) noexcept {
        if (remaining() < sizeof(int64_t)) return false;
        std::memcpy(&out, data_.data() + pos_, sizeof(int64_t));
        pos_ += sizeof(int64_t);
        return true;
    }

    bool readU64(uint64_t& out) noexcept {
        if (remaining() < sizeof(uint64_t)) return false;
        std::memcpy(&out, data_.data() + pos_, sizeof(uint64_t));
        pos_ += sizeof(uint64_t);
        return true;
    }

    bool readString(std::string& out) {
        uint32_t len = 0;
        if (!readU32(len) || remaining() < len) return false;
        out.assign(reinterpret_cast<const char*>(data_.data() + pos_), len);
        pos_ += len;
        return true;
    }

    bool readBytes(std::vector<uint8_t>& out) {
        uint32_t len = 0;
        if (!readU32(len) || remaining() < len) return false;
        out.assign(data_.begin() + static_cast<std::ptrdiff_t>(pos_),
                   data_.begin() + static_cast<std::ptrdiff_t>(pos_ + len));
        pos_ += len;
        return true;
    }

    bool readCell(VorCell& out) {
        uint8_t type_id = 0;
        if (!readU8(type_id)) return false;
        std::vector<uint8_t> raw;
        if (!readBytes(raw)) return false;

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
    }
};

} // namespace vork::ipc
