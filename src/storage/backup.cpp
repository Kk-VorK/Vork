#include "vork/storage/backup.hpp"

#include "vork/core/platform.hpp"
#include "vork/fs/inspector.hpp"
#include "vork/net/crypto_primitives.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>

namespace vork::storage {
namespace {

constexpr std::string_view kKeyDeriveInfo = "vork-vault-key-v1";

std::string_view trimView(std::string_view sv) noexcept {
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) sv.remove_prefix(1);
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) sv.remove_suffix(1);
    return sv;
}

int hexNibble(char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool decodeHex32(std::string_view text, std::array<std::uint8_t, 32>& out) noexcept {
    if (text.size() != 64) return false;
    for (std::size_t i = 0; i < 32; ++i) {
        const int hi = hexNibble(text[i * 2]);
        const int lo = hexNibble(text[i * 2 + 1]);
        if (hi < 0 || lo < 0) return false;
        out[i] = static_cast<std::uint8_t>((hi << 4) | lo);
    }
    return true;
}

std::string hexEncode(std::span<const std::uint8_t> data) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(data.size() * 2);
    for (std::uint8_t b : data) {
        out.push_back(kHex[b >> 4]);
        out.push_back(kHex[b & 0x0F]);
    }
    return out;
}

void storeU64Le(std::uint8_t* out, std::uint64_t value) noexcept {
    for (std::size_t i = 0; i < 8; ++i) {
        out[i] = static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFu);
    }
}

std::uint64_t loadU64Le(const std::uint8_t* in) noexcept {
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < 8; ++i) {
        value |= static_cast<std::uint64_t>(in[i]) << (8 * i);
    }
    return value;
}

std::string jsonEscape(std::string_view text) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(text.size() + 8);
    for (unsigned char c : text) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20 || c >= 0x7F) {
                    out += "\\u00";
                    out.push_back(kHex[(c >> 4) & 0x0F]);
                    out.push_back(kHex[c & 0x0F]);
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    return out;
}

void setError(std::string* error, std::string message) {
    if (error) *error = std::move(message);
}

std::string manifestToJson(const BackupManifest& manifest) {
    std::ostringstream oss;
    oss << "{"
        << "\"format\":\"" << jsonEscape(manifest.format) << "\","
        << "\"manifest_version\":" << manifest.manifest_version << ","
        << "\"vault\":\"" << jsonEscape(manifest.vault) << "\","
        << "\"created_at\":\"" << jsonEscape(manifest.created_at) << "\","
        << "\"created_at_ns\":" << manifest.created_at_ns << ","
        << "\"format_version\":\"" << jsonEscape(manifest.format_version) << "\","
        << "\"inner_format\":\"" << jsonEscape(manifest.inner_format) << "\","
        << "\"encrypted\":" << (manifest.encrypted ? "true" : "false") << ","
        << "\"size_bytes\":" << manifest.size_bytes << ","
        << "\"sha256\":\"" << jsonEscape(manifest.sha256) << "\","
        << "\"table_count\":" << manifest.table_count << ","
        << "\"key_count\":" << manifest.key_count << ","
        << "\"tombstone_count\":" << manifest.tombstone_count << ","
        << "\"master_key_fingerprint\":\"" << jsonEscape(manifest.master_key_fingerprint) << "\""
        << "}\n";
    return oss.str();
}

bool extractJsonString(std::string_view json, std::string_view key, std::string& out) {
    const std::string needle = "\"" + std::string(key) + "\"";
    std::size_t pos = 0;
    while ((pos = json.find(needle, pos)) != std::string_view::npos) {
        std::size_t p = pos + needle.size();
        while (p < json.size() && std::isspace(static_cast<unsigned char>(json[p]))) ++p;
        if (p >= json.size() || json[p] != ':') { pos += needle.size(); continue; }
        ++p;
        while (p < json.size() && std::isspace(static_cast<unsigned char>(json[p]))) ++p;
        if (p >= json.size() || json[p] != '"') return false;
        ++p;
        std::string value;
        while (p < json.size()) {
            const char c = json[p++];
            if (c == '"') {
                out = std::move(value);
                return true;
            }
            if (c == '\\') {
                if (p >= json.size()) return false;
                const char esc = json[p++];
                switch (esc) {
                    case '"': value.push_back('"'); break;
                    case '\\': value.push_back('\\'); break;
                    case '/': value.push_back('/'); break;
                    case 'b': value.push_back('\b'); break;
                    case 'f': value.push_back('\f'); break;
                    case 'n': value.push_back('\n'); break;
                    case 'r': value.push_back('\r'); break;
                    case 't': value.push_back('\t'); break;
                    case 'u': {
                        if (p + 4 > json.size()) return false;
                        unsigned code = 0;
                        for (int i = 0; i < 4; ++i) {
                            const int nib = hexNibble(json[p++]);
                            if (nib < 0) return false;
                            code = (code << 4) | static_cast<unsigned>(nib);
                        }
                        value.push_back(code < 0x80 ? static_cast<char>(code) : '?');
                        break;
                    }
                    default: return false;
                }
            } else {
                value.push_back(c);
            }
        }
        return false;
    }
    return false;
}

bool extractJsonU64(std::string_view json, std::string_view key, std::uint64_t& out) {
    const std::string needle = "\"" + std::string(key) + "\"";
    const std::size_t pos = json.find(needle);
    if (pos == std::string_view::npos) return false;
    std::size_t p = pos + needle.size();
    while (p < json.size() && std::isspace(static_cast<unsigned char>(json[p]))) ++p;
    if (p >= json.size() || json[p] != ':') return false;
    ++p;
    while (p < json.size() && std::isspace(static_cast<unsigned char>(json[p]))) ++p;
    std::uint64_t value = 0;
    const auto [fin, ec] = std::from_chars(json.data() + p, json.data() + json.size(), value);
    if (ec != std::errc{} || fin == json.data() + p) return false;
    out = value;
    return true;
}

bool extractJsonI64(std::string_view json, std::string_view key, std::int64_t& out) {
    const std::string needle = "\"" + std::string(key) + "\"";
    const std::size_t pos = json.find(needle);
    if (pos == std::string_view::npos) return false;
    std::size_t p = pos + needle.size();
    while (p < json.size() && std::isspace(static_cast<unsigned char>(json[p]))) ++p;
    if (p >= json.size() || json[p] != ':') return false;
    ++p;
    while (p < json.size() && std::isspace(static_cast<unsigned char>(json[p]))) ++p;
    std::int64_t value = 0;
    const auto [fin, ec] = std::from_chars(json.data() + p, json.data() + json.size(), value);
    if (ec != std::errc{} || fin == json.data() + p) return false;
    out = value;
    return true;
}

bool extractJsonBool(std::string_view json, std::string_view key, bool& out) {
    const std::string needle = "\"" + std::string(key) + "\"";
    const std::size_t pos = json.find(needle);
    if (pos == std::string_view::npos) return false;
    std::size_t p = pos + needle.size();
    while (p < json.size() && std::isspace(static_cast<unsigned char>(json[p]))) ++p;
    if (p >= json.size() || json[p] != ':') return false;
    ++p;
    while (p < json.size() && std::isspace(static_cast<unsigned char>(json[p]))) ++p;
    if (json.substr(p, 4) == "true") { out = true; return true; }
    if (json.substr(p, 5) == "false") { out = false; return true; }
    return false;
}

bool parseManifest(std::string_view text, BackupManifest& out) {
    const auto first = text.find('{');
    const auto last = text.rfind('}');
    if (first == std::string_view::npos || last == std::string_view::npos || last <= first) {
        return false;
    }
    if (!trimView(text.substr(0, first)).empty() ||
        !trimView(text.substr(last + 1)).empty()) {
        return false;
    }
    const std::string_view json = text.substr(first, last - first + 1);
    BackupManifest m;
    std::uint64_t manifest_version = 0;
    if (!extractJsonString(json, "format", m.format) ||
        !extractJsonU64(json, "manifest_version", manifest_version) ||
        !extractJsonString(json, "vault", m.vault) ||
        !extractJsonString(json, "created_at", m.created_at) ||
        !extractJsonI64(json, "created_at_ns", m.created_at_ns) ||
        !extractJsonString(json, "format_version", m.format_version) ||
        !extractJsonString(json, "inner_format", m.inner_format) ||
        !extractJsonBool(json, "encrypted", m.encrypted) ||
        !extractJsonU64(json, "size_bytes", m.size_bytes) ||
        !extractJsonString(json, "sha256", m.sha256) ||
        !extractJsonU64(json, "table_count", m.table_count) ||
        !extractJsonU64(json, "key_count", m.key_count) ||
        !extractJsonU64(json, "tombstone_count", m.tombstone_count) ||
        !extractJsonString(json, "master_key_fingerprint", m.master_key_fingerprint)) {
        return false;
    }
    if (manifest_version > 0xFFFFFFFFull) return false;
    m.manifest_version = static_cast<std::uint32_t>(manifest_version);
    out = std::move(m);
    return true;
}

std::uint64_t sumTombstones(const fs::InspectedVault& vault) {
    std::uint64_t total = 0;
    for (const auto& table : vault.tables) total += table.tombstone_count;
    return total;
}

} // namespace

std::optional<MasterKey> parseMasterKey(std::string_view text) {
    text = trimView(text);
    if (text.empty()) return std::nullopt;
    if (text.starts_with("hex:")) text.remove_prefix(4);
    else if (text.starts_with("0x") || text.starts_with("0X")) text.remove_prefix(2);
    text = trimView(text);

    MasterKey key;
    if (decodeHex32(text, key.bytes)) return key;

    const auto digest = net::sha256(std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(text.data()), text.size()));
    std::memcpy(key.bytes.data(), digest.data(), key.bytes.size());
    return key;
}

std::optional<MasterKey> loadMasterKeyFile(const std::filesystem::path& path,
                                           std::string* error) {
    std::vector<std::uint8_t> raw;
    std::error_code ec;
    if (!platform::read_file(path, raw, &ec) || raw.empty()) {
        setError(error, "cannot read master key file '" + path.string() + "'" +
                            (ec ? ": " + ec.message() : std::string()));
        return std::nullopt;
    }
    const std::string_view text(reinterpret_cast<const char*>(raw.data()), raw.size());
    std::string_view selected;
    std::size_t pos = 0;
    while (pos <= text.size()) {
        const std::size_t newline = text.find('\n', pos);
        std::string_view line = newline == std::string_view::npos
                                    ? text.substr(pos)
                                    : text.substr(pos, newline - pos);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        const auto trimmed = trimView(line);
        if (!trimmed.empty() && trimmed.front() != '#') {
            if (trimmed.starts_with("VORK_MASTER_KEY=") ||
                trimmed.starts_with("KLIB_MASTER_KEY=")) {
                selected = trimmed.substr(16);
            } else {
                selected = trimmed;
            }
            break;
        }
        if (newline == std::string_view::npos) break;
        pos = newline + 1;
    }
    const bool empty = trimView(selected).empty();
    auto key = empty ? std::nullopt : parseMasterKey(selected);
    security::secureZeroRAM(raw.data(), raw.size());
    if (!key) {
        setError(error, empty ? "master key file is empty" : "invalid master key file");
        return std::nullopt;
    }
    return key;
}

std::string masterKeyFingerprint(const MasterKey& key) {
    static constexpr std::string_view kPrefix = "vork-master-key-v1:";
    std::array<std::uint8_t, kPrefix.size() + 32> input{};
    std::memcpy(input.data(), kPrefix.data(), kPrefix.size());
    std::memcpy(input.data() + kPrefix.size(), key.bytes.data(), key.bytes.size());
    const auto digest = net::sha256(input);
    security::secureZeroRAM(input.data(), input.size());
    return hexEncode(digest);
}

bool isKeyedVault(std::span<const std::uint8_t> bytes) noexcept {
    return bytes.size() >= MAGIC_KEYED.size() &&
           std::memcmp(bytes.data(), MAGIC_KEYED.data(), MAGIC_KEYED.size()) == 0;
}

bool sealVaultPayload(std::span<const std::uint8_t> inner_payload,
                      const MasterKey& key,
                      std::vector<std::uint8_t>& out,
                      std::string* error) {
    if (!key.isSet()) {
        setError(error, "master key is empty");
        return false;
    }
    std::array<std::uint8_t, KEYED_SALT_SIZE> salt{};
    std::array<std::uint8_t, KEYED_NONCE_SIZE> nonce{};
    if (!platform::secure_random_bytes(salt) ||
        !platform::secure_random_bytes(nonce)) {
        setError(error, "failed to obtain random bytes");
        return false;
    }

    std::array<std::uint8_t, 32> enc_key{};
    const auto info = std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(kKeyDeriveInfo.data()), kKeyDeriveInfo.size());
    if (!net::hkdf_sha256(key.bytes, salt, info, enc_key)) {
        setError(error, "key derivation failed");
        return false;
    }

    out.assign(KEYED_HEADER_SIZE + inner_payload.size() + KEYED_TAG_SIZE, 0);
    std::memcpy(out.data(), MAGIC_KEYED.data(), MAGIC_KEYED.size());
    std::memcpy(out.data() + 8, salt.data(), salt.size());
    std::memcpy(out.data() + 8 + KEYED_SALT_SIZE, nonce.data(), nonce.size());
    storeU64Le(out.data() + 8 + KEYED_SALT_SIZE + KEYED_NONCE_SIZE, inner_payload.size());

    const auto aad = std::span<const std::uint8_t>(out.data(), KEYED_HEADER_SIZE);
    const auto cipher = std::span<std::uint8_t>(out.data() + KEYED_HEADER_SIZE, inner_payload.size());
    const auto tag = std::span<std::uint8_t>(out.data() + KEYED_HEADER_SIZE + inner_payload.size(),
                                             KEYED_TAG_SIZE);
    const bool ok = net::chacha20_poly1305_encrypt(enc_key, nonce, aad, inner_payload, cipher, tag);
    net::secure_zero(enc_key);
    if (!ok) {
        out.clear();
        setError(error, "vault encryption failed");
        return false;
    }
    return true;
}

bool openVaultPayload(std::span<const std::uint8_t> sealed,
                      const MasterKey& key,
                      std::vector<std::uint8_t>& inner_payload,
                      std::string* error) {
    if (!isKeyedVault(sealed)) {
        setError(error, "not a VORDB004 vault");
        return false;
    }
    if (!key.isSet()) {
        setError(error, "master key is empty");
        return false;
    }
    if (sealed.size() < KEYED_HEADER_SIZE + KEYED_TAG_SIZE) {
        setError(error, "truncated VORDB004 envelope");
        return false;
    }
    const std::uint64_t declared_len =
        loadU64Le(sealed.data() + 8 + KEYED_SALT_SIZE + KEYED_NONCE_SIZE);
    const std::uint64_t actual_len = sealed.size() - KEYED_HEADER_SIZE - KEYED_TAG_SIZE;
    if (declared_len != actual_len || declared_len > (512ull * 1024ull * 1024ull)) {
        setError(error, "invalid VORDB004 ciphertext length");
        return false;
    }

    const auto salt = sealed.subspan(8, KEYED_SALT_SIZE);
    const auto nonce = sealed.subspan(8 + KEYED_SALT_SIZE, KEYED_NONCE_SIZE);
    std::array<std::uint8_t, 32> enc_key{};
    const auto info = std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(kKeyDeriveInfo.data()), kKeyDeriveInfo.size());
    if (!net::hkdf_sha256(key.bytes, salt, info, enc_key)) {
        setError(error, "key derivation failed");
        return false;
    }

    inner_payload.resize(static_cast<std::size_t>(actual_len));
    const auto aad = sealed.subspan(0, KEYED_HEADER_SIZE);
    const auto cipher = sealed.subspan(KEYED_HEADER_SIZE, static_cast<std::size_t>(actual_len));
    const auto tag = sealed.subspan(KEYED_HEADER_SIZE + static_cast<std::size_t>(actual_len),
                                    KEYED_TAG_SIZE);
    const bool ok = net::chacha20_poly1305_decrypt(
        enc_key, nonce, aad, cipher, tag,
        std::span<std::uint8_t>(inner_payload.data(), inner_payload.size()));
    net::secure_zero(enc_key);
    if (!ok) {
        inner_payload.clear();
        setError(error, "vault decryption failed (wrong master key or corrupted ciphertext)");
        return false;
    }
    return true;
}

std::string sha256Hex(std::span<const std::uint8_t> data) {
    const auto digest = net::sha256(data);
    return hexEncode(digest);
}

std::string formatTimestampUtc(std::int64_t unix_ns) {
    const std::time_t seconds = static_cast<std::time_t>(unix_ns / 1'000'000'000LL);
    std::tm tm{};
#if defined(_WIN32)
    gmtime_s(&tm, &seconds);
#else
    gmtime_r(&seconds, &tm);
#endif
    char buf[48];
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02dZ",
                  tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                  tm.tm_hour, tm.tm_min, tm.tm_sec);
    return std::string(buf);
}

bool verifyVaultBytes(std::span<const std::uint8_t> bytes,
                      const MasterKey* key,
                      VerifyResult& out,
                      std::string* error) {
    out = VerifyResult{};
    out.size_bytes = bytes.size();
    out.sha256 = sha256Hex(bytes);
    out.manifest_ok = true;

    fs::InspectedVault vault;
    const bool inspected = fs::Inspector::inspectVault(bytes, vault, key);
    out.format = vault.format;
    out.inner_format = vault.inner_format;
    out.encrypted = vault.encrypted;
    out.header_valid = vault.header_valid;
    out.checksum_valid = vault.checksum_valid;
    out.decryption_ok = !vault.encrypted || vault.key_valid;
    out.schema_valid = vault.ok;
    out.table_count = vault.tables.size();
    out.key_count = vault.total_records;
    out.tombstone_count = sumTombstones(vault);
    out.error = vault.error;
    out.ok = inspected && vault.ok && out.header_valid && out.checksum_valid &&
             out.decryption_ok && out.schema_valid;
    if (!out.ok && out.error.empty()) out.error = "vault verification failed";
    if (!out.ok) setError(error, out.error);
    return out.ok;
}

bool writeBackupPayload(std::span<const std::uint8_t> payload,
                        std::string_view vault_name,
                        const std::filesystem::path& output_path,
                        const MasterKey* key,
                        BackupResult& out,
                        const BackupOptions& options,
                        std::string* error) {
    out = BackupResult{};
    out.vault = std::string(vault_name);
    if (output_path.empty()) {
        setError(error, "backup output path is empty");
        out.error = *error;
        return false;
    }
    std::filesystem::path final_path = output_path;
    if (final_path.extension() != ".k") final_path += ".k";

    VerifyResult verified;
    if (!verifyVaultBytes(payload, key, verified, error)) {
        out.error = verified.error.empty() ? "backup payload verification failed" : verified.error;
        return false;
    }

    const auto now = std::chrono::system_clock::now().time_since_epoch();
    const std::int64_t now_ns =
        std::chrono::duration_cast<std::chrono::nanoseconds>(now).count();

    BackupManifest manifest;
    manifest.vault = std::string(vault_name);
    manifest.created_at_ns = now_ns;
    manifest.created_at = formatTimestampUtc(now_ns);
    manifest.format_version = verified.format;
    manifest.inner_format = verified.inner_format;
    manifest.encrypted = verified.encrypted;
    manifest.size_bytes = payload.size();
    manifest.sha256 = verified.sha256;
    manifest.table_count = verified.table_count;
    manifest.key_count = verified.key_count;
    manifest.tombstone_count = verified.tombstone_count;
    if (key != nullptr && key->isSet()) {
        manifest.master_key_fingerprint = masterKeyFingerprint(*key);
    }

    std::error_code ec;
    if (final_path.has_parent_path()) {
        std::filesystem::create_directories(final_path.parent_path(), ec);
    }
    if (!platform::atomic_write_file(final_path, payload, 0600)) {
        out.error = "cannot write backup file '" + final_path.string() + "'";
        setError(error, out.error);
        return false;
    }

    const std::filesystem::path manifest_path =
        options.manifest_path.empty()
            ? std::filesystem::path(final_path.string() + ".manifest.json")
            : std::filesystem::path(options.manifest_path);
    if (options.write_manifest) {
        const std::string manifest_json = manifestToJson(manifest);
        const auto manifest_bytes = std::span<const std::uint8_t>(
            reinterpret_cast<const std::uint8_t*>(manifest_json.data()), manifest_json.size());
        if (!platform::atomic_write_file(manifest_path, manifest_bytes, 0600)) {
            std::filesystem::remove(final_path, ec);
            out.error = "cannot write backup manifest '" + manifest_path.string() + "'";
            setError(error, out.error);
            return false;
        }
    }

    out.ok = true;
    out.path = final_path.string();
    out.manifest_path = options.write_manifest ? manifest_path.string() : std::string();
    out.manifest = std::move(manifest);
    return true;
}

bool verifyBackupFile(const std::filesystem::path& backup_path,
                      const MasterKey* key,
                      VerifyResult& out,
                      std::string* error) {
    out = VerifyResult{};
    out.path = backup_path.string();
    out.manifest_ok = true;

    std::vector<std::uint8_t> raw;
    std::error_code ec;
    if (!platform::read_file(backup_path, raw, &ec) || raw.empty()) {
        out.error = "cannot read backup file '" + backup_path.string() + "'" +
                    (ec ? ": " + ec.message() : std::string(": empty file"));
        setError(error, out.error);
        return false;
    }

    if (!verifyVaultBytes(raw, key, out, nullptr)) {
        out.path = backup_path.string();
        setError(error, out.error);
        return false;
    }
    out.path = backup_path.string();

    const std::filesystem::path manifest_path(backup_path.string() + ".manifest.json");
    const bool have_manifest = std::filesystem::exists(manifest_path, ec) && !ec;
    if (!have_manifest) {
        // Raw .k files are verifiable offline without the optional sidecar.
        out.manifest_present = false;
        out.manifest_ok = true;
        return true;
    }

    out.manifest_present = true;
    if (!platform::read_file(manifest_path, raw, &ec)) {
        out.manifest_ok = false;
        out.error = "cannot read backup manifest '" + manifest_path.string() + "'";
        setError(error, out.error);
        return false;
    }
    BackupManifest manifest;
    if (!parseManifest(
            std::string_view(reinterpret_cast<const char*>(raw.data()), raw.size()),
            manifest)) {
        out.manifest_ok = false;
        out.error = "backup manifest is malformed";
        setError(error, out.error);
        return false;
    }

    bool mismatch = false;
    std::string reason;
    if (manifest.format != "VORKBKP1") { mismatch = true; reason = "unsupported manifest format"; }
    else if (manifest.manifest_version != BACKUP_MANIFEST_VERSION) {
        mismatch = true; reason = "unsupported manifest version";
    } else if (manifest.created_at.empty() || manifest.created_at_ns <= 0) {
        mismatch = true; reason = "manifest timestamp is invalid";
    } else if (manifest.format_version != out.format) {
        mismatch = true; reason = "manifest format version mismatch";
    } else if (manifest.inner_format != out.inner_format) {
        mismatch = true; reason = "manifest inner format mismatch";
    } else if (manifest.encrypted != out.encrypted) {
        mismatch = true; reason = "manifest encryption flag mismatch";
    } else if (manifest.size_bytes != out.size_bytes) {
        mismatch = true; reason = "manifest size mismatch";
    } else if (manifest.sha256 != out.sha256) {
        mismatch = true; reason = "manifest SHA-256 mismatch";
    } else if (manifest.table_count != out.table_count) {
        mismatch = true; reason = "manifest table count mismatch";
    } else if (manifest.key_count != out.key_count) {
        mismatch = true; reason = "manifest key count mismatch";
    } else if (manifest.tombstone_count != out.tombstone_count) {
        mismatch = true; reason = "manifest tombstone count mismatch";
    }
    if (out.encrypted && key != nullptr && key->isSet()) {
        const std::string actual_fp = masterKeyFingerprint(*key);
        if (manifest.master_key_fingerprint != actual_fp) {
            mismatch = true;
            reason = "manifest master key fingerprint mismatch";
        }
    }
    if (mismatch) {
        out.manifest_ok = false;
        out.ok = false;
        out.error = reason;
        setError(error, out.error);
        return false;
    }

    out.vault = manifest.vault;
    out.created_at_ns = manifest.created_at_ns;
    out.created_at = manifest.created_at;
    out.master_key_fingerprint = manifest.master_key_fingerprint;
    out.ok = true;
    return true;
}

bool replaceVaultFileVerified(const std::filesystem::path& target_path,
                              std::span<const std::uint8_t> payload,
                              const MasterKey& key,
                              VerifyResult& out,
                              std::string* error) {
    out = VerifyResult{};
    if (target_path.empty() || payload.empty()) {
        const std::string msg = "invalid vault target or empty payload";
        out.error = msg;
        setError(error, msg);
        return false;
    }

    const std::uint64_t pid = platform::detail::current_pid();
    const std::uint64_t seq = platform::detail::temp_counter().fetch_add(1, std::memory_order_relaxed);
    std::filesystem::path tmp = target_path;
    tmp += ".rekey.tmp." + std::to_string(pid) + "." + std::to_string(seq);

    std::error_code ec;
    if (target_path.has_parent_path()) {
        std::filesystem::create_directories(target_path.parent_path(), ec);
    }
    auto fh = platform::open_file(tmp, platform::FileOpenMode::WriteExclusive, 0600, &ec);
    if (!fh) {
        const std::string msg = "cannot create rekey temporary file '" + tmp.string() + "': " +
                                ec.message();
        out.error = msg;
        setError(error, msg);
        return false;
    }
    bool write_ok = platform::write_all(*fh, payload);
    if (write_ok) write_ok = platform::sync_fd(*fh);
    platform::close_file(*fh);
    if (!write_ok) {
        std::filesystem::remove(tmp, ec);
        const std::string msg = "cannot write rekey temporary file '" + tmp.string() + "'";
        out.error = msg;
        setError(error, msg);
        return false;
    }

    std::vector<std::uint8_t> staged;
    if (!platform::read_file(tmp, staged, &ec) ||
        !verifyVaultBytes(std::span<const std::uint8_t>(staged.data(), staged.size()),
                          &key, out, nullptr)) {
        std::filesystem::remove(tmp, ec);
        const std::string msg = out.error.empty()
                                    ? "rekey verification failed for staged vault"
                                    : out.error;
        out.ok = false;
        out.error = msg;
        setError(error, msg);
        return false;
    }

#if defined(_WIN32)
    if (!::MoveFileExW(tmp.wstring().c_str(), target_path.wstring().c_str(),
                       MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        std::filesystem::remove(tmp, ec);
        const std::string msg = "cannot atomically replace vault file '" + target_path.string() + "'";
        out.ok = false;
        out.error = msg;
        setError(error, msg);
        return false;
    }
#else
    if (::rename(tmp.c_str(), target_path.c_str()) != 0) {
        const int saved = errno;
        std::filesystem::remove(tmp, ec);
        const std::string msg = "cannot atomically replace vault file '" + target_path.string() +
                                "': " + std::strerror(saved);
        out.ok = false;
        out.error = msg;
        setError(error, msg);
        return false;
    }
#endif
    out.path = target_path.string();
    out.ok = true;
    return true;
}

std::string renderBackupJson(const BackupResult& result) {
    std::ostringstream oss;
    oss << "{\"ok\":" << (result.ok ? "true" : "false")
        << ",\"vault\":\"" << jsonEscape(result.vault) << "\""
        << ",\"path\":\"" << jsonEscape(result.path) << "\""
        << ",\"manifest_path\":\"" << jsonEscape(result.manifest_path) << "\""
        << ",\"format\":\"" << jsonEscape(result.manifest.format_version) << "\""
        << ",\"inner_format\":\"" << jsonEscape(result.manifest.inner_format) << "\""
        << ",\"encrypted\":" << (result.manifest.encrypted ? "true" : "false")
        << ",\"size_bytes\":" << result.manifest.size_bytes
        << ",\"sha256\":\"" << jsonEscape(result.manifest.sha256) << "\""
        << ",\"table_count\":" << result.manifest.table_count
        << ",\"key_count\":" << result.manifest.key_count
        << ",\"tombstone_count\":" << result.manifest.tombstone_count
        << ",\"created_at\":\"" << jsonEscape(result.manifest.created_at) << "\""
        << ",\"created_at_ns\":" << result.manifest.created_at_ns
        << ",\"master_key_fingerprint\":\""
        << jsonEscape(result.manifest.master_key_fingerprint) << "\"";
    if (!result.error.empty()) {
        oss << ",\"error\":\"" << jsonEscape(result.error) << "\"";
    }
    oss << "}";
    return oss.str();
}

std::string renderVerifyJson(const VerifyResult& result) {
    std::ostringstream oss;
    oss << "{\"ok\":" << (result.ok ? "true" : "false")
        << ",\"path\":\"" << jsonEscape(result.path) << "\""
        << ",\"vault\":\"" << jsonEscape(result.vault) << "\""
        << ",\"format\":\"" << jsonEscape(result.format) << "\""
        << ",\"inner_format\":\"" << jsonEscape(result.inner_format) << "\""
        << ",\"encrypted\":" << (result.encrypted ? "true" : "false")
        << ",\"header_valid\":" << (result.header_valid ? "true" : "false")
        << ",\"checksum_valid\":" << (result.checksum_valid ? "true" : "false")
        << ",\"decryption_ok\":" << (result.decryption_ok ? "true" : "false")
        << ",\"schema_valid\":" << (result.schema_valid ? "true" : "false")
        << ",\"manifest_present\":" << (result.manifest_present ? "true" : "false")
        << ",\"manifest_ok\":" << (result.manifest_ok ? "true" : "false")
        << ",\"size_bytes\":" << result.size_bytes
        << ",\"sha256\":\"" << jsonEscape(result.sha256) << "\""
        << ",\"table_count\":" << result.table_count
        << ",\"key_count\":" << result.key_count
        << ",\"tombstone_count\":" << result.tombstone_count
        << ",\"created_at\":\"" << jsonEscape(result.created_at) << "\""
        << ",\"created_at_ns\":" << result.created_at_ns
        << ",\"master_key_fingerprint\":\""
        << jsonEscape(result.master_key_fingerprint) << "\"";
    if (!result.error.empty()) {
        oss << ",\"error\":\"" << jsonEscape(result.error) << "\"";
    }
    oss << "}";
    return oss.str();
}

std::string renderVerifyText(const VerifyResult& result) {
    std::ostringstream oss;
    oss << "Backup: " << result.path << "\n";
    oss << "Status: " << (result.ok ? "OK" : "FAILED") << "\n";
    if (!result.vault.empty()) oss << "Vault: " << result.vault << "\n";
    if (!result.format.empty()) {
        oss << "Format: " << result.format;
        if (!result.inner_format.empty()) oss << " (inner " << result.inner_format << ")";
        oss << "\n";
    }
    oss << "Header: " << (result.header_valid ? "ok" : "FAILED") << "\n";
    oss << "Checksum: " << (result.checksum_valid ? "ok" : "FAILED") << "\n";
    if (result.encrypted) {
        oss << "Decryption: " << (result.decryption_ok ? "ok" : "FAILED") << "\n";
    }
    oss << "Schema: " << (result.schema_valid ? "ok" : "FAILED") << "\n";
    if (result.manifest_present) {
        oss << "Manifest: " << (result.manifest_ok ? "ok" : "FAILED") << "\n";
    } else {
        oss << "Manifest: not present\n";
    }
    oss << "Tables: " << result.table_count
        << " | Keys: " << result.key_count
        << " | Tombstones: " << result.tombstone_count << "\n";
    if (result.size_bytes > 0) oss << "Size: " << result.size_bytes << " bytes\n";
    if (!result.sha256.empty()) oss << "SHA-256: " << result.sha256 << "\n";
    if (!result.created_at.empty()) oss << "Created: " << result.created_at << "\n";
    if (!result.error.empty()) oss << "Error: " << result.error << "\n";
    return oss.str();
}

std::string renderRekeyJson(const RekeyResult& result) {
    std::ostringstream oss;
    oss << "{\"ok\":" << (result.ok ? "true" : "false")
        << ",\"vault\":\"" << jsonEscape(result.vault) << "\""
        << ",\"path\":\"" << jsonEscape(result.path) << "\""
        << ",\"new_fingerprint\":\"" << jsonEscape(result.new_fingerprint) << "\""
        << ",\"safety_backup\":\"" << jsonEscape(result.safety_backup_path) << "\""
        << ",\"safety_backup_created\":" << (result.safety_backup_created ? "true" : "false")
        << ",\"size_bytes\":" << result.size_bytes
        << ",\"table_count\":" << result.table_count
        << ",\"key_count\":" << result.key_count
        << ",\"tombstone_count\":" << result.tombstone_count
        << ",\"created_at\":\"" << jsonEscape(result.created_at) << "\""
        << ",\"created_at_ns\":" << result.created_at_ns;
    if (!result.error.empty()) oss << ",\"error\":\"" << jsonEscape(result.error) << "\"";
    oss << "}";
    return oss.str();
}

std::string renderRekeyText(const RekeyResult& result) {
    std::ostringstream oss;
    oss << "Rekey: " << result.path << "\n";
    oss << "Status: " << (result.ok ? "OK" : "FAILED") << "\n";
    if (!result.vault.empty()) oss << "Vault: " << result.vault << "\n";
    if (!result.new_fingerprint.empty()) oss << "New key fingerprint: " << result.new_fingerprint << "\n";
    if (result.safety_backup_created) {
        oss << "Safety backup: " << result.safety_backup_path << "\n";
    }
    if (result.ok) {
        oss << "Tables: " << result.table_count << " | Keys: " << result.key_count
            << " | Tombstones: " << result.tombstone_count
            << " | Bytes: " << result.size_bytes << "\n";
    }
    if (!result.error.empty()) oss << "Error: " << result.error << "\n";
    return oss.str();
}

} // namespace vork::storage
