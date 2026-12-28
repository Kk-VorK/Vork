#pragma once

#include "../core/platform.hpp"
#include "../db/vordb.hpp"
#include "../math/space.hpp"
#include "../sys/moment.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace klib::ipc {

inline constexpr std::array<char, 4> MAGIC_KIPC = {'K', 'I', 'P', 'C'};
inline constexpr uint8_t PROTOCOL_VERSION = 0x01;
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

    // Responses (Daemon -> Client)
    OK           = 0x80,
    NOT_FOUND    = 0x81,
    ERR_INVALID  = 0x82,
    ERR_ACCESS   = 0x83,
    ERR_INTERNAL = 0x84
};

struct KIPCHeader {
    OpCode opcode{OpCode::PING};
    uint16_t flags{0};
    uint32_t payload_len{0};
    uint32_t sequence_id{0};

    [[nodiscard]] std::array<uint8_t, HEADER_SIZE> serialize() const noexcept {
        std::array<uint8_t, HEADER_SIZE> buf{};
        std::memcpy(buf.data(), MAGIC_KIPC.data(), 4);
        buf[4] = PROTOCOL_VERSION;
        buf[5] = static_cast<uint8_t>(opcode);
        std::memcpy(buf.data() + 6, &flags, sizeof(uint16_t));
        std::memcpy(buf.data() + 8, &payload_len, sizeof(uint32_t));
        std::memcpy(buf.data() + 12, &sequence_id, sizeof(uint32_t));
        return buf;
    }

    [[nodiscard]] static bool deserialize(std::span<const uint8_t, HEADER_SIZE> buf,
                                          KIPCHeader& out) noexcept {
        if (std::memcmp(buf.data(), MAGIC_KIPC.data(), 4) != 0) return false;
        if (buf[4] != PROTOCOL_VERSION) return false;

        out.opcode = static_cast<OpCode>(buf[5]);
        std::memcpy(&out.flags, buf.data() + 6, sizeof(uint16_t));
        std::memcpy(&out.payload_len, buf.data() + 8, sizeof(uint32_t));
        std::memcpy(&out.sequence_id, buf.data() + 12, sizeof(uint32_t));

        return out.payload_len <= MAX_PAYLOAD_SIZE;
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

} // namespace klib::ipc
