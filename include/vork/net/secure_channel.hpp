#pragma once

// Mutually authenticated, forward-secret encrypted channel between Vork nodes.
//
// Handshake (X25519 + pre-shared cluster_key):
//   1. Client -> Server : magic || client_ephemeral_pub || client_nonce
//   2. Server -> Client : magic || server_ephemeral_pub || server_nonce ||
//                         HMAC(server_auth_key, 0x01 || transcript)
//   3. Client -> Server : magic || HMAC(server_auth_key, 0x00 || transcript)
//
// Session keys are derived with HKDF-SHA256:
//   IKM  = X25519_shared_secret || cluster_key
//   salt = client_nonce || server_nonce
//   PRK  = HKDF-Extract(salt, IKM)
//   c2s  = HKDF-Expand(PRK, "vork/net/v1/c2s", 32)
//   s2c  = HKDF-Expand(PRK, "vork/net/v1/s2c", 32)
//   auth = HKDF-Expand(PRK, "vork/net/v1/auth", 32)
//
// After the handshake every frame is encrypted with ChaCha20-Poly1305 using a
// monotonically increasing 64-bit sequence number as nonce and the complete
// 16-byte frame header as AAD. Any framing error, tag failure, gap or replay
// permanently fails the channel.

#include "crypto_primitives.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <system_error>
#include <vector>

namespace vork::net {

inline constexpr std::size_t kClusterKeySize = 32;
inline constexpr std::size_t kSessionNonceSize = 32;
inline constexpr std::size_t kFrameHeaderSize = 16;
inline constexpr std::size_t kFrameTagSize = kPoly1305TagSize;
inline constexpr std::size_t kDefaultMaxFrameSize = 16u * 1024u * 1024u;

using ClusterKey = std::array<std::uint8_t, kClusterKeySize>;
using SessionNonce = std::array<std::uint8_t, kSessionNonceSize>;

enum class NetErrc {
    protocol_error = 1,
    authentication_failed,
    replay_detected,
    frame_too_large,
    crypto_failure,
    io_error,
    timeout,
    invalid_state
};

[[nodiscard]] const std::error_category& net_error_category() noexcept;
[[nodiscard]] inline std::error_code make_error_code(NetErrc e) noexcept {
    return std::error_code(static_cast<int>(e), net_error_category());
}

// Minimal byte-stream interface consumed by SecureChannel. Implementations are
// provided for sockets (SocketStream) and can be replaced in tests/futures.
class Stream {
public:
    virtual ~Stream() = default;
    Stream(const Stream&) = delete;
    Stream& operator=(const Stream&) = delete;

    // Reads exactly out.size() bytes. Returns false on EOF/error/timeout.
    virtual bool readExact(std::span<std::uint8_t> out) = 0;
    // Writes all bytes. Returns false on error/timeout.
    virtual bool writeAll(std::span<const std::uint8_t> data) = 0;
    // Releases the underlying resource (idempotent).
    virtual void close() noexcept {}

protected:
    Stream() = default;
};

class SecureChannel {
public:
    explicit SecureChannel(std::unique_ptr<Stream> stream,
                           std::size_t max_frame_size = kDefaultMaxFrameSize) noexcept;
    ~SecureChannel();

    SecureChannel(const SecureChannel&) = delete;
    SecureChannel& operator=(const SecureChannel&) = delete;

    [[nodiscard]] bool handshakeClient(std::span<const std::uint8_t> cluster_key,
                                       std::error_code* ec = nullptr) noexcept;
    [[nodiscard]] bool handshakeServer(std::span<const std::uint8_t> cluster_key,
                                       std::error_code* ec = nullptr) noexcept;

    [[nodiscard]] bool sendFrame(std::span<const std::uint8_t> payload,
                                 std::error_code* ec = nullptr);
    [[nodiscard]] bool recvFrame(std::vector<std::uint8_t>& payload,
                                 std::error_code* ec = nullptr);

    [[nodiscard]] bool isEstablished() const noexcept { return established_.load(); }
    [[nodiscard]] bool isFailed() const noexcept { return failed_.load(); }
    [[nodiscard]] std::size_t maxFrameSize() const noexcept { return max_frame_size_; }
    [[nodiscard]] std::uint64_t txSequence() const noexcept { return tx_seq_; }
    [[nodiscard]] std::uint64_t rxSequence() const noexcept { return rx_seq_; }

    void close() noexcept;

private:
    [[nodiscard]] bool performHandshake(bool is_client,
                                        std::span<const std::uint8_t> cluster_key,
                                        std::error_code* ec) noexcept;
    [[nodiscard]] bool fail(std::error_code* ec, NetErrc code) noexcept;

    std::unique_ptr<Stream> stream_;
    std::size_t max_frame_size_{kDefaultMaxFrameSize};
    std::array<std::uint8_t, kChaCha20KeySize> tx_key_{};
    std::array<std::uint8_t, kChaCha20KeySize> rx_key_{};
    // Reused framing buffers: avoid per-frame heap allocations on hot paths.
    std::vector<std::uint8_t> tx_frame_;
    std::vector<std::uint8_t> rx_body_;
    std::uint64_t tx_seq_{0};
    std::uint64_t rx_seq_{0};
    std::atomic<bool> established_{false};
    std::atomic<bool> failed_{false};
    std::mutex handshake_mutex_;
    std::mutex tx_mutex_;
    std::mutex rx_mutex_;
};

} // namespace vork::net

namespace std {
template <>
struct is_error_code_enum<vork::net::NetErrc> : true_type {};
} // namespace std
