#include "vork/net/secure_channel.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string_view>
#include <utility>

namespace vork::net {
namespace {

constexpr std::array<std::uint8_t, 8> kMsgClientHello = {'V', 'N', 'E', 'T', 'H', 'L', 'O', '1'};
constexpr std::array<std::uint8_t, 8> kMsgServerHello = {'V', 'N', 'E', 'T', 'S', 'H', 'O', '1'};
constexpr std::array<std::uint8_t, 8> kMsgClientFinish = {'V', 'N', 'E', 'T', 'C', 'F', 'I', '1'};
constexpr std::array<std::uint8_t, 8> kTranscriptMagic = {'V', 'O', 'R', 'K', 'N', 'E', 'T', '1'};
constexpr std::array<std::uint8_t, 4> kFrameMagic = {'V', 'N', 'F', '1'};

inline constexpr std::size_t kTranscriptSize = 8 + kX25519KeySize * 4;
inline constexpr std::size_t kClientHelloSize = 8 + kX25519KeySize + kSessionNonceSize;
inline constexpr std::size_t kServerHelloSize = 8 + kX25519KeySize + kSessionNonceSize + kSha256Size;
inline constexpr std::size_t kClientFinishSize = 8 + kSha256Size;

template <std::size_t N>
struct ZeroGuard {
    std::array<std::uint8_t, N>* data;
    ~ZeroGuard() {
        if (data) secure_zero(*data);
    }
};

inline void store64_be(std::uint8_t* out, std::uint64_t v) noexcept {
    for (int i = 0; i < 8; ++i) {
        out[i] = static_cast<std::uint8_t>((v >> (56 - 8 * i)) & 0xFFu);
    }
}

[[nodiscard]] inline std::uint32_t load32_be(const std::uint8_t* in) noexcept {
    return (static_cast<std::uint32_t>(in[0]) << 24) |
           (static_cast<std::uint32_t>(in[1]) << 16) |
           (static_cast<std::uint32_t>(in[2]) << 8) |
           static_cast<std::uint32_t>(in[3]);
}

inline void store32_be(std::uint8_t* out, std::uint32_t v) noexcept {
    out[0] = static_cast<std::uint8_t>((v >> 24) & 0xFFu);
    out[1] = static_cast<std::uint8_t>((v >> 16) & 0xFFu);
    out[2] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
    out[3] = static_cast<std::uint8_t>(v & 0xFFu);
}

[[nodiscard]] inline std::span<const std::uint8_t> labelBytes(std::string_view label) noexcept {
    return std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(label.data()), label.size());
}

[[nodiscard]] bool decryptFrameBody(
    const std::array<std::uint8_t, kChaCha20KeySize>& key,
    std::uint64_t sequence,
    std::span<const std::uint8_t> header,
    std::span<const std::uint8_t> body,
    std::size_t payload_len,
    std::span<std::uint8_t> payload) noexcept {
    if (body.size() != payload_len + kFrameTagSize || payload.size() != payload_len) {
        return false;
    }

    std::array<std::uint8_t, kChaCha20NonceSize> nonce{};
    store64_be(nonce.data() + 4, sequence);

    return chacha20_poly1305_decrypt(
        key, nonce, header,
        body.subspan(0, payload_len),
        body.subspan(payload_len, kFrameTagSize),
        payload);
}

} // namespace

const std::error_category& net_error_category() noexcept {
    class NetErrorCategory final : public std::error_category {
    public:
        [[nodiscard]] const char* name() const noexcept override { return "vork.net"; }
        [[nodiscard]] std::string message(int ev) const override {
            switch (static_cast<NetErrc>(ev)) {
                case NetErrc::protocol_error: return "protocol error";
                case NetErrc::authentication_failed: return "authentication failed";
                case NetErrc::replay_detected: return "replay or out-of-order frame detected";
                case NetErrc::frame_too_large: return "frame exceeds maximum size";
                case NetErrc::crypto_failure: return "cryptographic operation failed";
                case NetErrc::io_error: return "transport I/O error";
                case NetErrc::timeout: return "transport timeout";
                case NetErrc::invalid_state: return "invalid channel state";
            }
            return "unknown network error";
        }
    };
    static const NetErrorCategory category;
    return category;
}

SecureChannel::SecureChannel(std::unique_ptr<Stream> stream,
                             std::size_t max_frame_size) noexcept
    : stream_(std::move(stream)),
      max_frame_size_((max_frame_size == 0 || max_frame_size > 0xFFFFFFFFu)
                          ? kDefaultMaxFrameSize
                          : max_frame_size) {}

SecureChannel::~SecureChannel() {
    secure_zero(tx_key_);
    secure_zero(rx_key_);
    close();
}

void SecureChannel::close() noexcept {
    if (stream_) stream_->close();
}

bool SecureChannel::fail(std::error_code* ec, NetErrc code) noexcept {
    failed_.store(true);
    secure_zero(tx_key_);
    secure_zero(rx_key_);
    if (ec) *ec = make_error_code(code);
    return false;
}

bool SecureChannel::handshakeClient(std::span<const std::uint8_t> cluster_key,
                                    std::error_code* ec) noexcept {
    return performHandshake(true, cluster_key, ec);
}

bool SecureChannel::handshakeServer(std::span<const std::uint8_t> cluster_key,
                                    std::error_code* ec) noexcept {
    return performHandshake(false, cluster_key, ec);
}

bool SecureChannel::performHandshake(bool is_client,
                                     std::span<const std::uint8_t> cluster_key,
                                     std::error_code* ec) noexcept {
    std::lock_guard lock(handshake_mutex_);
    if (!stream_ || cluster_key.size() != kClusterKeySize) {
        return fail(ec, NetErrc::invalid_state);
    }
    if (established_.load() || failed_.load()) {
        return fail(ec, NetErrc::invalid_state);
    }

    auto abort = [&](NetErrc code) noexcept -> bool {
        if (stream_) stream_->close();
        return fail(ec, code);
    };

    X25519Key ephemeral_private{};
    X25519Key ephemeral_public{};
    X25519Key peer_public{};
    SessionNonce local_nonce{};
    SessionNonce client_nonce{};
    SessionNonce server_nonce{};
    std::array<std::uint8_t, kX25519KeySize> shared_secret{};
    std::array<std::uint8_t, 64> ikm{};
    std::array<std::uint8_t, 64> salt{};
    std::array<std::uint8_t, kSha256Size> prk{};
    std::array<std::uint8_t, kChaCha20KeySize> c2s_key{};
    std::array<std::uint8_t, kChaCha20KeySize> s2c_key{};
    std::array<std::uint8_t, kSha256Size> auth_key{};
    std::array<std::uint8_t, kTranscriptSize> transcript{};
    std::array<std::uint8_t, 1 + kTranscriptSize> proof_input{};
    std::array<std::uint8_t, kSha256Size> proof{};

    ZeroGuard<kX25519KeySize> guard_priv{&ephemeral_private};
    ZeroGuard<kX25519KeySize> guard_shared{&shared_secret};
    ZeroGuard<64> guard_ikm{&ikm};
    ZeroGuard<64> guard_salt{&salt};
    ZeroGuard<kSha256Size> guard_prk{&prk};
    ZeroGuard<kChaCha20KeySize> guard_c2s{&c2s_key};
    ZeroGuard<kChaCha20KeySize> guard_s2c{&s2c_key};
    ZeroGuard<kSha256Size> guard_auth{&auth_key};

    if (!x25519_keypair(ephemeral_private, ephemeral_public)) {
        return abort(NetErrc::crypto_failure);
    }
    if (!random_bytes(local_nonce)) {
        return abort(NetErrc::crypto_failure);
    }

    if (is_client) {
        client_nonce = local_nonce;

        std::array<std::uint8_t, kClientHelloSize> hello{};
        std::memcpy(hello.data(), kMsgClientHello.data(), kMsgClientHello.size());
        std::memcpy(hello.data() + 8, ephemeral_public.data(), ephemeral_public.size());
        std::memcpy(hello.data() + 8 + kX25519KeySize, client_nonce.data(), client_nonce.size());
        if (!stream_->writeAll(hello)) {
            return abort(NetErrc::io_error);
        }

        std::array<std::uint8_t, kServerHelloSize> response{};
        if (!stream_->readExact(response)) {
            return abort(NetErrc::io_error);
        }
        if (!std::equal(kMsgServerHello.begin(), kMsgServerHello.end(), response.begin())) {
            return abort(NetErrc::protocol_error);
        }
        std::memcpy(peer_public.data(), response.data() + 8, peer_public.size());
        std::memcpy(server_nonce.data(), response.data() + 8 + kX25519KeySize,
                    server_nonce.size());
        std::memcpy(proof.data(), response.data() + 8 + kX25519KeySize + kSessionNonceSize,
                    proof.size());

        if (!x25519(ephemeral_private, peer_public, shared_secret)) {
            return abort(NetErrc::authentication_failed);
        }
    } else {
        std::array<std::uint8_t, kClientHelloSize> hello{};
        if (!stream_->readExact(hello)) {
            return abort(NetErrc::io_error);
        }
        if (!std::equal(kMsgClientHello.begin(), kMsgClientHello.end(), hello.begin())) {
            return abort(NetErrc::protocol_error);
        }
        std::memcpy(peer_public.data(), hello.data() + 8, peer_public.size());
        std::memcpy(client_nonce.data(), hello.data() + 8 + kX25519KeySize,
                    client_nonce.size());
        server_nonce = local_nonce;

        if (!x25519(ephemeral_private, peer_public, shared_secret)) {
            return abort(NetErrc::authentication_failed);
        }
    }

    // IKM = X25519 shared secret || cluster_key
    // salt = client_nonce || server_nonce
    std::memcpy(ikm.data(), shared_secret.data(), shared_secret.size());
    std::memcpy(ikm.data() + shared_secret.size(), cluster_key.data(), cluster_key.size());
    std::memcpy(salt.data(), client_nonce.data(), client_nonce.size());
    std::memcpy(salt.data() + client_nonce.size(), server_nonce.data(), server_nonce.size());

    prk = hkdf_extract(salt, ikm);
    if (!hkdf_expand(prk, labelBytes("vork/net/v1/c2s"), c2s_key) ||
        !hkdf_expand(prk, labelBytes("vork/net/v1/s2c"), s2c_key) ||
        !hkdf_expand(prk, labelBytes("vork/net/v1/auth"), auth_key)) {
        return abort(NetErrc::crypto_failure);
    }

    // transcript = "VORKNET1" || client_pub || client_nonce || server_pub || server_nonce
    std::size_t pos = 0;
    std::memcpy(transcript.data() + pos, kTranscriptMagic.data(), kTranscriptMagic.size());
    pos += kTranscriptMagic.size();
    if (is_client) {
        std::memcpy(transcript.data() + pos, ephemeral_public.data(), ephemeral_public.size());
    } else {
        std::memcpy(transcript.data() + pos, peer_public.data(), peer_public.size());
    }
    pos += kX25519KeySize;
    std::memcpy(transcript.data() + pos, client_nonce.data(), client_nonce.size());
    pos += kSessionNonceSize;
    if (is_client) {
        std::memcpy(transcript.data() + pos, peer_public.data(), peer_public.size());
    } else {
        std::memcpy(transcript.data() + pos, ephemeral_public.data(), ephemeral_public.size());
    }
    pos += kX25519KeySize;
    std::memcpy(transcript.data() + pos, server_nonce.data(), server_nonce.size());

    auto computeProof = [&](std::uint8_t role) noexcept {
        proof_input[0] = role;
        std::memcpy(proof_input.data() + 1, transcript.data(), transcript.size());
        return hmac_sha256(auth_key, proof_input);
    };

    if (is_client) {
        // Verify the server's proof before sending our own.
        const auto expected_server_proof = computeProof(0x01);
        if (!constant_time_equal(proof, expected_server_proof)) {
            return abort(NetErrc::authentication_failed);
        }

        const auto client_proof = computeProof(0x00);
        std::array<std::uint8_t, kClientFinishSize> finish{};
        std::memcpy(finish.data(), kMsgClientFinish.data(), kMsgClientFinish.size());
        std::memcpy(finish.data() + 8, client_proof.data(), client_proof.size());
        if (!stream_->writeAll(finish)) {
            return abort(NetErrc::io_error);
        }

        tx_key_ = c2s_key;
        rx_key_ = s2c_key;
    } else {
        const auto server_proof = computeProof(0x01);
        std::array<std::uint8_t, kServerHelloSize> response{};
        std::memcpy(response.data(), kMsgServerHello.data(), kMsgServerHello.size());
        std::memcpy(response.data() + 8, ephemeral_public.data(), ephemeral_public.size());
        std::memcpy(response.data() + 8 + kX25519KeySize, server_nonce.data(),
                    server_nonce.size());
        std::memcpy(response.data() + 8 + kX25519KeySize + kSessionNonceSize,
                    server_proof.data(), server_proof.size());
        if (!stream_->writeAll(response)) {
            return abort(NetErrc::io_error);
        }

        std::array<std::uint8_t, kClientFinishSize> finish{};
        if (!stream_->readExact(finish)) {
            return abort(NetErrc::io_error);
        }
        if (!std::equal(kMsgClientFinish.begin(), kMsgClientFinish.end(), finish.begin())) {
            return abort(NetErrc::protocol_error);
        }
        const auto expected_client_proof = computeProof(0x00);
        if (!constant_time_equal(
                std::span<const std::uint8_t>(finish.data() + 8, kSha256Size),
                expected_client_proof)) {
            return abort(NetErrc::authentication_failed);
        }

        tx_key_ = s2c_key;
        rx_key_ = c2s_key;
    }

    tx_seq_ = 0;
    rx_seq_ = 0;
    established_.store(true);
    return true;
}

bool SecureChannel::sendFrame(std::span<const std::uint8_t> payload,
                              std::error_code* ec) {
    std::lock_guard lock(tx_mutex_);
    if (!established_.load() || failed_.load() || !stream_) {
        if (ec) *ec = make_error_code(NetErrc::invalid_state);
        return false;
    }
    if (payload.size() > max_frame_size_ || payload.size() > 0xFFFFFFFFu) {
        if (ec) *ec = make_error_code(NetErrc::frame_too_large);
        return false;
    }
    if (tx_seq_ == std::numeric_limits<std::uint64_t>::max()) {
        return fail(ec, NetErrc::invalid_state);
    }

    const std::uint64_t sequence = tx_seq_;
    const std::size_t frame_size =
        kFrameHeaderSize + payload.size() + kFrameTagSize;
    tx_frame_.resize(frame_size);
    std::uint8_t* const frame = tx_frame_.data();

    std::memcpy(frame, kFrameMagic.data(), kFrameMagic.size());
    store64_be(frame + 4, sequence);
    store32_be(frame + 12, static_cast<std::uint32_t>(payload.size()));

    std::array<std::uint8_t, kChaCha20NonceSize> nonce{};
    store64_be(nonce.data() + 4, sequence);

    const std::span<const std::uint8_t> header(frame, kFrameHeaderSize);
    const std::span<std::uint8_t> ciphertext(
        frame + kFrameHeaderSize, payload.size());
    const std::span<std::uint8_t> tag(
        frame + kFrameHeaderSize + payload.size(), kFrameTagSize);

    if (!chacha20_poly1305_encrypt(tx_key_, nonce, header, payload, ciphertext, tag)) {
        tx_frame_.clear();
        return fail(ec, NetErrc::crypto_failure);
    }
    if (!stream_->writeAll(std::span<const std::uint8_t>(tx_frame_.data(), frame_size))) {
        tx_frame_.clear();
        return fail(ec, NetErrc::io_error);
    }
    tx_seq_ = sequence + 1;
    return true;
}

bool SecureChannel::recvFrame(std::vector<std::uint8_t>& payload,
                              std::error_code* ec) {
    std::lock_guard lock(rx_mutex_);
    if (!established_.load() || failed_.load() || !stream_) {
        if (ec) *ec = make_error_code(NetErrc::invalid_state);
        return false;
    }
    if (rx_seq_ == std::numeric_limits<std::uint64_t>::max()) {
        return fail(ec, NetErrc::invalid_state);
    }

    std::array<std::uint8_t, kFrameHeaderSize> header{};
    if (!stream_->readExact(header)) {
        return fail(ec, NetErrc::io_error);
    }
    if (!std::equal(kFrameMagic.begin(), kFrameMagic.end(), header.begin())) {
        return fail(ec, NetErrc::protocol_error);
    }

    const std::uint64_t sequence =
        (static_cast<std::uint64_t>(load32_be(header.data() + 4)) << 32) |
        static_cast<std::uint64_t>(load32_be(header.data() + 8));
    const std::uint32_t length = load32_be(header.data() + 12);

    if (sequence != rx_seq_) {
        return fail(ec, sequence < rx_seq_ ? NetErrc::replay_detected
                                           : NetErrc::protocol_error);
    }
    if (length > max_frame_size_) {
        return fail(ec, NetErrc::frame_too_large);
    }

    rx_body_.resize(static_cast<std::size_t>(length) + kFrameTagSize);
    if (!stream_->readExact(
            std::span<std::uint8_t>(rx_body_.data(), rx_body_.size()))) {
        rx_body_.clear();
        return fail(ec, NetErrc::io_error);
    }

    payload.resize(length);
    const bool decrypted = decryptFrameBody(
        rx_key_, sequence, header,
        std::span<const std::uint8_t>(rx_body_.data(), rx_body_.size()),
        length,
        std::span<std::uint8_t>(payload.data(), payload.size()));
    rx_body_.clear();
    if (!decrypted) {
        payload.clear();
        return fail(ec, NetErrc::authentication_failed);
    }
    rx_seq_ = sequence + 1;
    return true;
}

} // namespace vork::net
