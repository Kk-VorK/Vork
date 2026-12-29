#pragma once

#include "../core/platform.hpp"
#include "../core/vor.hpp"
#include "../ipc/protocol.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace vork::fs {

// ----------------------------------------------------------------------------
// VORCFG01: Sealed binary configuration format.
//
// Header (32 bytes):
//   [ 0.. 7] magic        "VORCFG01"
//   [ 8.. 9] version      uint16_t (1)
//   [10..11] flags        uint16_t (bit 0 = XOR stream sealed)
//   [12..15] payload_len  uint32_t
//   [16..23] seed         uint64_t
//   [24..31] checksum     uint64_t FNV-1a over the plaintext payload
//   [32..  ] payload      serialized ConfigDocument, XOR-stream sealed
//
// Like the .k vault envelope, this is obfuscation plus integrity protection,
// not authenticated encryption: anyone holding the file can decompile it.
// ----------------------------------------------------------------------------

inline constexpr std::array<char, 8> MAGIC_CFG = {
    'V', 'O', 'R', 'C', 'F', 'G', '0', '1'
};
inline constexpr uint16_t CFG_FORMAT_VERSION = 1;
inline constexpr uint16_t CFG_FLAG_STREAM_SEALED = 0x0001;
inline constexpr std::size_t CFG_HEADER_SIZE = 32;
inline constexpr uint32_t CFG_MAX_PAYLOAD_SIZE = 16u * 1024u * 1024u;

enum class ConfigKind : uint8_t {
    Generic = 0,
    Acl     = 1,
    Token   = 2
};

struct ConfigDocument {
    ConfigKind kind{ConfigKind::Generic};
    std::string text;
};

class ConfigFile {
private:
    static bool fail(std::string* error, std::string_view message) {
        if (error) *error = std::string(message);
        return false;
    }

    static bool readRaw(const std::filesystem::path& path,
                        std::vector<uint8_t>& raw,
                        std::string* error) {
        std::error_code ec;
        if (!platform::read_file(path, raw, &ec)) {
            const std::string detail = ec ? ec.message() : std::string("read failed");
            return fail(error, "cannot read config file '" + path.string() + "': " + detail);
        }
        return true;
    }

public:
    [[nodiscard]] static bool isSealed(std::span<const uint8_t> bytes) noexcept {
        return bytes.size() >= MAGIC_CFG.size() &&
               std::memcmp(bytes.data(), MAGIC_CFG.data(), MAGIC_CFG.size()) == 0;
    }

    [[nodiscard]] static bool seal(const ConfigDocument& doc,
                                   std::vector<uint8_t>& out,
                                   std::string* error = nullptr) {
        const uint8_t kind = static_cast<uint8_t>(doc.kind);
        if (kind > static_cast<uint8_t>(ConfigKind::Token)) {
            return fail(error, "invalid config document kind");
        }
        if (doc.text.size() > std::numeric_limits<uint32_t>::max()) {
            return fail(error, "config text is too large to serialize");
        }

        ipc::BufferWriter writer;
        writer.writeU8(kind);
        writer.writeString(doc.text);

        std::vector<uint8_t> plain = std::move(writer).extract();
        if (plain.empty() || plain.size() > CFG_MAX_PAYLOAD_SIZE) {
            return fail(error, "config payload exceeds VORCFG01 size limit");
        }

        // Route the plaintext through VorData/VorTraits for validation and
        // controlled memory handling before sealing it for disk.
        VorData<std::vector<uint8_t>> guarded;
        if (!guarded.ingestBinary(plain, InputPort::IngestBinary) || !guarded.isValid()) {
            security::secureZeroRAM(plain.data(), plain.size());
            return fail(error, "config payload failed VorData validation");
        }
        std::vector<uint8_t> verified;
        if (!guarded.getter(verified, OutputPort::AuditExport)) {
            security::secureZeroRAM(plain.data(), plain.size());
            return fail(error, "config payload failed VorData integrity check");
        }
        security::secureZeroRAM(plain.data(), plain.size());

        const uint16_t version = CFG_FORMAT_VERSION;
        const uint16_t flags = CFG_FLAG_STREAM_SEALED;
        const uint32_t payload_len = static_cast<uint32_t>(verified.size());
        const uint64_t seed = security::generateSessionKey();
        const uint64_t checksum = security::computeIntegrity(verified);

        security::applyXORStream(verified, seed);

        out.assign(CFG_HEADER_SIZE + verified.size(), 0);
        std::memcpy(out.data(), MAGIC_CFG.data(), MAGIC_CFG.size());
        std::memcpy(out.data() + 8, &version, sizeof(version));
        std::memcpy(out.data() + 10, &flags, sizeof(flags));
        std::memcpy(out.data() + 12, &payload_len, sizeof(payload_len));
        std::memcpy(out.data() + 16, &seed, sizeof(seed));
        std::memcpy(out.data() + 24, &checksum, sizeof(checksum));
        if (!verified.empty()) {
            std::memcpy(out.data() + CFG_HEADER_SIZE, verified.data(), verified.size());
        }

        security::secureZeroRAM(verified.data(), verified.size());
        return true;
    }

    [[nodiscard]] static bool unseal(std::span<const uint8_t> bytes,
                                     ConfigDocument& out,
                                     std::string* error = nullptr) {
        if (bytes.size() < CFG_HEADER_SIZE) {
            return fail(error, "truncated VORCFG01 header");
        }
        if (!isSealed(bytes)) {
            return fail(error, "invalid VORCFG01 magic");
        }

        uint16_t version = 0;
        uint16_t flags = 0;
        uint32_t payload_len = 0;
        uint64_t seed = 0;
        uint64_t expected_checksum = 0;
        std::memcpy(&version, bytes.data() + 8, sizeof(version));
        std::memcpy(&flags, bytes.data() + 10, sizeof(flags));
        std::memcpy(&payload_len, bytes.data() + 12, sizeof(payload_len));
        std::memcpy(&seed, bytes.data() + 16, sizeof(seed));
        std::memcpy(&expected_checksum, bytes.data() + 24, sizeof(expected_checksum));

        if (version != CFG_FORMAT_VERSION) {
            return fail(error, "unsupported VORCFG01 version");
        }
        if (flags != CFG_FLAG_STREAM_SEALED) {
            return fail(error, "unsupported VORCFG01 flags");
        }
        if (payload_len > CFG_MAX_PAYLOAD_SIZE) {
            return fail(error, "VORCFG01 payload exceeds size limit");
        }
        if (bytes.size() != CFG_HEADER_SIZE + static_cast<std::size_t>(payload_len)) {
            return fail(error, "VORCFG01 length mismatch or truncation");
        }

        std::vector<uint8_t> plain(bytes.begin() + static_cast<std::ptrdiff_t>(CFG_HEADER_SIZE),
                                   bytes.end());
        security::applyXORStream(plain, seed);
        if (security::computeIntegrity(plain) != expected_checksum) {
            security::secureZeroRAM(plain.data(), plain.size());
            return fail(error, "VORCFG01 checksum mismatch");
        }

        VorData<std::vector<uint8_t>> guarded;
        if (!guarded.ingestBinary(plain, InputPort::IngestBinary) || !guarded.isValid()) {
            security::secureZeroRAM(plain.data(), plain.size());
            return fail(error, "VORCFG01 payload failed VorData validation");
        }
        std::vector<uint8_t> verified;
        if (!guarded.getter(verified, OutputPort::AuditExport)) {
            security::secureZeroRAM(plain.data(), plain.size());
            return fail(error, "VORCFG01 payload failed VorData integrity check");
        }
        security::secureZeroRAM(plain.data(), plain.size());

        ipc::BufferReader reader(verified);
        uint8_t kind_raw = 0;
        std::string text;
        if (!reader.readU8(kind_raw) ||
            kind_raw > static_cast<uint8_t>(ConfigKind::Token) ||
            !reader.readString(text) ||
            reader.remaining() != 0) {
            security::secureZeroRAM(verified.data(), verified.size());
            return fail(error, "malformed VORCFG01 payload");
        }

        out.kind = static_cast<ConfigKind>(kind_raw);
        out.text = std::move(text);
        security::secureZeroRAM(verified.data(), verified.size());
        return true;
    }

    [[nodiscard]] static bool writeFile(const std::filesystem::path& path,
                                        const ConfigDocument& doc,
                                        std::string* error = nullptr) {
        std::vector<uint8_t> raw;
        if (!seal(doc, raw, error)) return false;

        std::error_code ec;
        if (!platform::atomic_write_file(path, raw, 0600, &ec)) {
            const std::string detail = ec ? ec.message() : std::string("write failed");
            return fail(error, "cannot write config file '" + path.string() + "': " + detail);
        }
        return true;
    }

    [[nodiscard]] static bool readDocument(const std::filesystem::path& path,
                                           ConfigDocument& out,
                                           std::string* error = nullptr) {
        std::vector<uint8_t> raw;
        if (!readRaw(path, raw, error)) return false;
        return unseal(raw, out, error);
    }

    // Reads either a VORCFG01 artifact or a legacy plain-text file, returning
    // the document (including its kind) plus whether the file was sealed.
    // Detection is strictly by the first 8 magic bytes; corrupted sealed files
    // fail closed instead of falling back to plain text.
    [[nodiscard]] static bool loadDocumentAuto(const std::filesystem::path& path,
                                               ConfigDocument& out,
                                               bool* was_sealed = nullptr,
                                               std::string* error = nullptr) {
        std::vector<uint8_t> raw;
        if (!readRaw(path, raw, error)) return false;

        if (isSealed(raw)) {
            if (!unseal(raw, out, error)) return false;
            if (was_sealed) *was_sealed = true;
            return true;
        }

        out.kind = ConfigKind::Generic;
        if (raw.empty()) {
            out.text.clear();
        } else {
            out.text.assign(reinterpret_cast<const char*>(raw.data()), raw.size());
        }
        if (was_sealed) *was_sealed = false;
        return true;
    }

    // Reads either a VORCFG01 artifact or a legacy plain-text file. Detection
    // is strictly by the first 8 magic bytes; plain text is returned unchanged.
    [[nodiscard]] static bool loadTextAuto(const std::filesystem::path& path,
                                           std::string& out,
                                           bool* was_sealed = nullptr,
                                           std::string* error = nullptr) {
        ConfigDocument doc;
        if (!loadDocumentAuto(path, doc, was_sealed, error)) return false;
        out = std::move(doc.text);
        return true;
    }
};

} // namespace vork::fs
