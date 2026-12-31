#pragma once

#include "../core/platform.hpp"
#include "../core/vor.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace vork::storage {

// A 32-byte master key protects keyed vaults (VORDB004). Legacy VORDB001-003
// vaults remain readable; when a master key is configured new saves use the
// authenticated VORDB004 envelope.
struct MasterKey {
    std::array<std::uint8_t, 32> bytes{};

    [[nodiscard]] bool isSet() const noexcept {
        for (std::uint8_t b : bytes) {
            if (b != 0) return true;
        }
        return false;
    }

    void clear() noexcept {
        security::secureZeroRAM(bytes.data(), bytes.size());
        bytes.fill(0);
    }
};

inline constexpr std::array<char, 8> MAGIC_KEYED = {
    'V', 'O', 'R', 'D', 'B', '0', '0', '4'
};
inline constexpr std::size_t KEYED_SALT_SIZE = 16;
inline constexpr std::size_t KEYED_NONCE_SIZE = 12;
inline constexpr std::size_t KEYED_HEADER_SIZE =
    8 + KEYED_SALT_SIZE + KEYED_NONCE_SIZE + 8; // magic + salt + nonce + plaintext len
inline constexpr std::size_t KEYED_TAG_SIZE = 16;

inline bool constantTimeEqual(const MasterKey& a, const MasterKey& b) noexcept {
    std::uint8_t diff = 0;
    for (std::size_t i = 0; i < a.bytes.size(); ++i) {
        diff |= static_cast<std::uint8_t>(a.bytes[i] ^ b.bytes[i]);
    }
    return diff == 0;
}

// Accepts arbitrary non-empty secret text. Exactly 64 hex characters (with an
// optional "hex:" / "0x" prefix) are decoded directly; other text is hashed
// with SHA-256 so CLI users are not forced to generate hex keys.
[[nodiscard]] std::optional<MasterKey> parseMasterKey(std::string_view text);
[[nodiscard]] std::optional<MasterKey> loadMasterKeyFile(const std::filesystem::path& path,
                                                         std::string* error = nullptr);
[[nodiscard]] std::string masterKeyFingerprint(const MasterKey& key);

// VORDB004 envelope:
//   [ 0.. 7] magic "VORDB004"
//   [ 8..23] 16-byte random salt
//   [24..35] 12-byte random ChaCha20-Poly1305 nonce
//   [36..43] plaintext length (uint64_t little-endian)
//   [44..  ] ciphertext (same length as inner standalone .k payload)
//   [last16] Poly1305 authentication tag
[[nodiscard]] bool isKeyedVault(std::span<const std::uint8_t> bytes) noexcept;
[[nodiscard]] bool sealVaultPayload(std::span<const std::uint8_t> inner_payload,
                                    const MasterKey& key,
                                    std::vector<std::uint8_t>& out,
                                    std::string* error = nullptr);
[[nodiscard]] bool openVaultPayload(std::span<const std::uint8_t> sealed,
                                    const MasterKey& key,
                                    std::vector<std::uint8_t>& inner_payload,
                                    std::string* error = nullptr);

} // namespace vork::storage
