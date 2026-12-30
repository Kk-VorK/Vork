#pragma once

// Self-contained cryptographic primitives for the Vork inter-node transport.
//
// Everything in this header is implemented in C++23 without external
// dependencies (no OpenSSL, no libsodium):
//   * SHA-256 (FIPS 180-4)
//   * HMAC-SHA256 (RFC 2104 / RFC 4231)
//   * HKDF-SHA256 (RFC 5869)
//   * X25519 Diffie-Hellman over Curve25519 (RFC 7748)
//   * ChaCha20-Poly1305 AEAD (RFC 8439)
//   * CSPRNG backed by vork::platform::secure_random_bytes
//
// The optional VORK_CRYPTO_BACKEND build setting selects the implementation;
// this file is the BUILTIN backend.

#include "../core/platform.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace vork::net {

inline constexpr std::size_t kSha256Size = 32;
inline constexpr std::size_t kSha256BlockSize = 64;
inline constexpr std::size_t kHmacSha256Size = 32;

inline constexpr std::size_t kX25519KeySize = 32;
inline constexpr std::size_t kX25519ScalarSize = 32;

inline constexpr std::size_t kChaCha20KeySize = 32;
inline constexpr std::size_t kChaCha20NonceSize = 12;
inline constexpr std::size_t kPoly1305KeySize = 32;
inline constexpr std::size_t kPoly1305TagSize = 16;

using Sha256Digest = std::array<std::uint8_t, kSha256Size>;
using X25519Key = std::array<std::uint8_t, kX25519KeySize>;
using X25519Scalar = std::array<std::uint8_t, kX25519ScalarSize>;
using Poly1305Key = std::array<std::uint8_t, kPoly1305KeySize>;
using Poly1305Tag = std::array<std::uint8_t, kPoly1305TagSize>;
using ChaCha20Nonce = std::array<std::uint8_t, kChaCha20NonceSize>;

// ---------------------------------------------------------------------------
// Constant-time utilities and CSPRNG
// ---------------------------------------------------------------------------

// Compares two byte ranges without short-circuiting on the first mismatch.
// Ranges of different lengths compare unequal (length is not secret).
[[nodiscard]] bool constant_time_equal(std::span<const std::uint8_t> a,
                                       std::span<const std::uint8_t> b) noexcept;

// Overwrites a buffer in a way the optimizer cannot elide.
void secure_zero(std::span<std::uint8_t> data) noexcept;

// Fills `out` from the operating-system CSPRNG. Returns false on failure.
[[nodiscard]] bool random_bytes(std::span<std::uint8_t> out) noexcept;

// ---------------------------------------------------------------------------
// SHA-256, HMAC-SHA256 and HKDF-SHA256
// ---------------------------------------------------------------------------

[[nodiscard]] Sha256Digest sha256(std::span<const std::uint8_t> data) noexcept;

[[nodiscard]] Sha256Digest hmac_sha256(std::span<const std::uint8_t> key,
                                       std::span<const std::uint8_t> message) noexcept;

// RFC 5869 HKDF-Extract(salt, IKM). An empty salt is treated as HashLen zeros.
[[nodiscard]] Sha256Digest hkdf_extract(std::span<const std::uint8_t> salt,
                                        std::span<const std::uint8_t> ikm) noexcept;

// RFC 5869 HKDF-Expand(PRK, info, L). Returns false if the output length is
// invalid (> 255 * HashLen) or the PRK is empty.
[[nodiscard]] bool hkdf_expand(std::span<const std::uint8_t> prk,
                               std::span<const std::uint8_t> info,
                               std::span<std::uint8_t> out) noexcept;

// Combined HKDF-Extract + HKDF-Expand.
[[nodiscard]] bool hkdf_sha256(std::span<const std::uint8_t> ikm,
                               std::span<const std::uint8_t> salt,
                               std::span<const std::uint8_t> info,
                               std::span<std::uint8_t> out) noexcept;

// ---------------------------------------------------------------------------
// X25519 (RFC 7748)
// ---------------------------------------------------------------------------

// Computes X25519(scalar, u_coordinate). The scalar is clamped internally per
// RFC 7748. Returns false on invalid input sizes or if the result is the
// all-zero value (low-order point / contributory-behavior failure).
[[nodiscard]] bool x25519(std::span<const std::uint8_t> scalar,
                          std::span<const std::uint8_t> u_coordinate,
                          X25519Key& out) noexcept;

// Derives the public key X25519(private_key, 9).
[[nodiscard]] bool x25519_public_key(std::span<const std::uint8_t> private_key,
                                     X25519Key& out) noexcept;

// Generates a fresh X25519 key pair using the platform CSPRNG.
[[nodiscard]] bool x25519_keypair(X25519Key& private_key,
                                  X25519Key& public_key) noexcept;

// ---------------------------------------------------------------------------
// ChaCha20-Poly1305 AEAD (RFC 8439)
// ---------------------------------------------------------------------------

// Encrypts `plaintext` into `ciphertext` (same length) and writes the 16-byte
// authentication tag into `tag`. Returns false on invalid sizes.
[[nodiscard]] bool chacha20_poly1305_encrypt(std::span<const std::uint8_t> key,
                                             std::span<const std::uint8_t> nonce,
                                             std::span<const std::uint8_t> aad,
                                             std::span<const std::uint8_t> plaintext,
                                             std::span<std::uint8_t> ciphertext,
                                             std::span<std::uint8_t> tag) noexcept;

// Verifies `tag` and decrypts `ciphertext` into `plaintext`. On authentication
// failure returns false without exposing unauthenticated plaintext.
[[nodiscard]] bool chacha20_poly1305_decrypt(std::span<const std::uint8_t> key,
                                             std::span<const std::uint8_t> nonce,
                                             std::span<const std::uint8_t> aad,
                                             std::span<const std::uint8_t> ciphertext,
                                             std::span<const std::uint8_t> tag,
                                             std::span<std::uint8_t> plaintext) noexcept;

} // namespace vork::net
