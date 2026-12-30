#include "runner.hpp"

#include "vork/net/crypto_primitives.hpp"
#include "vork/net/node_transport.hpp"
#include "vork/net/secure_channel.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

using namespace vork;
using namespace vork::net;

namespace {

std::vector<std::uint8_t> hexBytes(std::string_view text) {
    std::vector<std::uint8_t> out;
    int high = -1;
    for (char c : text) {
        int value = -1;
        if (c >= '0' && c <= '9') value = c - '0';
        else if (c >= 'a' && c <= 'f') value = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') value = c - 'A' + 10;
        else continue;
        if (high < 0) {
            high = value;
        } else {
            out.push_back(static_cast<std::uint8_t>((high << 4) | value));
            high = -1;
        }
    }
    return out;
}

template <std::size_t N>
std::array<std::uint8_t, N> hexArray(std::string_view text) {
    const auto bytes = hexBytes(text);
    std::array<std::uint8_t, N> out{};
    const std::size_t count = std::min(N, bytes.size());
    std::copy_n(bytes.begin(), count, out.begin());
    return out;
}

std::span<const std::uint8_t> asBytes(std::string_view text) {
    return {reinterpret_cast<const std::uint8_t*>(text.data()), text.size()};
}

std::span<const std::uint8_t> asBytes(const std::vector<std::uint8_t>& data) {
    return {data.data(), data.size()};
}

template <std::size_t N>
std::span<const std::uint8_t> asBytes(const std::array<std::uint8_t, N>& data) {
    return {data.data(), data.size()};
}

template <std::size_t N>
std::span<std::uint8_t> asMutBytes(std::array<std::uint8_t, N>& data) {
    return {data.data(), data.size()};
}

std::span<std::uint8_t> asMutBytes(std::vector<std::uint8_t>& data) {
    return {data.data(), data.size()};
}

std::vector<std::uint8_t> toVector(std::span<const std::uint8_t> data) {
    return {data.begin(), data.end()};
}

// ---------------------------------------------------------------------------
// In-memory duplex stream used for deterministic channel tests
// ---------------------------------------------------------------------------

struct MemoryPipeState {
    std::mutex mutex;
    std::condition_variable cv;
    std::vector<std::uint8_t> a2b;
    std::vector<std::uint8_t> b2a;
    bool closed{false};
};

class MemoryEndpoint final : public Stream {
public:
    MemoryEndpoint(std::shared_ptr<MemoryPipeState> state, bool is_side_a)
        : state_(std::move(state)), side_a_(is_side_a) {}

    bool readExact(std::span<std::uint8_t> out) override {
        if (out.empty()) return true;
        std::unique_lock lock(state_->mutex);
        auto& incoming = side_a_ ? state_->b2a : state_->a2b;
        state_->cv.wait(lock, [&] {
            return state_->closed || incoming.size() >= out.size();
        });
        if (incoming.size() < out.size()) return false;
        std::memcpy(out.data(), incoming.data(), out.size());
        incoming.erase(incoming.begin(),
                       incoming.begin() + static_cast<std::ptrdiff_t>(out.size()));
        return true;
    }

    bool writeAll(std::span<const std::uint8_t> data) override {
        std::lock_guard lock(state_->mutex);
        if (state_->closed) return false;
        auto& outgoing = side_a_ ? state_->a2b : state_->b2a;
        outgoing.insert(outgoing.end(), data.begin(), data.end());
        state_->cv.notify_all();
        return true;
    }

    void close() noexcept override {
        std::lock_guard lock(state_->mutex);
        state_->closed = true;
        state_->cv.notify_all();
    }

private:
    std::shared_ptr<MemoryPipeState> state_;
    bool side_a_;
};

class MutatingStream final : public Stream {
public:
    MutatingStream(std::unique_ptr<Stream> inner, int write_index, std::size_t offset)
        : inner_(std::move(inner)), target_write_(write_index), offset_(offset) {}

    bool readExact(std::span<std::uint8_t> out) override { return inner_->readExact(out); }

    bool writeAll(std::span<const std::uint8_t> data) override {
        std::vector<std::uint8_t> copy(data.begin(), data.end());
        if (writes_++ == target_write_ && !copy.empty()) {
            const std::size_t at = std::min(offset_, copy.size() - 1);
            copy[at] = static_cast<std::uint8_t>(copy[at] ^ 0x01u);
        }
        return inner_->writeAll(asBytes(copy));
    }

    void close() noexcept override { inner_->close(); }

private:
    std::unique_ptr<Stream> inner_;
    int target_write_;
    std::size_t offset_;
    int writes_{0};
};

std::vector<std::uint8_t> takePipeBytes(const std::shared_ptr<MemoryPipeState>& state,
                                        bool a_to_b) {
    std::lock_guard lock(state->mutex);
    auto& queue = a_to_b ? state->a2b : state->b2a;
    std::vector<std::uint8_t> out(queue.begin(), queue.end());
    queue.clear();
    return out;
}

void injectPipeBytes(const std::shared_ptr<MemoryPipeState>& state,
                     bool a_to_b,
                     std::span<const std::uint8_t> data) {
    std::lock_guard lock(state->mutex);
    auto& queue = a_to_b ? state->a2b : state->b2a;
    queue.insert(queue.end(), data.begin(), data.end());
    state->cv.notify_all();
}

void runMemoryHandshake(std::unique_ptr<SecureChannel>& client,
                        std::unique_ptr<SecureChannel>& server,
                        const ClusterKey& client_key,
                        const ClusterKey& server_key,
                        std::error_code& client_ec,
                        std::error_code& server_ec,
                        std::atomic<bool>& client_ok,
                        std::atomic<bool>& server_ok) {
    std::thread client_thread([&] {
        client_ok.store(client->handshakeClient(client_key, &client_ec));
    });
    std::thread server_thread([&] {
        server_ok.store(server->handshakeServer(server_key, &server_ec));
    });
    client_thread.join();
    server_thread.join();
}

struct EstablishedPair {
    std::shared_ptr<MemoryPipeState> state = std::make_shared<MemoryPipeState>();
    std::unique_ptr<SecureChannel> client;
    std::unique_ptr<SecureChannel> server;
    std::error_code client_ec;
    std::error_code server_ec;
    std::atomic<bool> client_ok{false};
    std::atomic<bool> server_ok{false};

    bool establish(const ClusterKey& key,
                   std::size_t max_frame = kDefaultMaxFrameSize,
                   int fault_side = 0,
                   int fault_write = -1,
                   std::size_t fault_offset = 0) {
        std::unique_ptr<Stream> client_stream =
            std::make_unique<MemoryEndpoint>(state, true);
        std::unique_ptr<Stream> server_stream =
            std::make_unique<MemoryEndpoint>(state, false);
        if (fault_side == 1 && fault_write >= 0) {
            client_stream = std::make_unique<MutatingStream>(
                std::move(client_stream), fault_write, fault_offset);
        } else if (fault_side == 2 && fault_write >= 0) {
            server_stream = std::make_unique<MutatingStream>(
                std::move(server_stream), fault_write, fault_offset);
        }
        client = std::make_unique<SecureChannel>(std::move(client_stream), max_frame);
        server = std::make_unique<SecureChannel>(std::move(server_stream), max_frame);
        runMemoryHandshake(client, server, key, key, client_ec, server_ec,
                           client_ok, server_ok);
        return client_ok.load() && server_ok.load();
    }
};

ClusterKey makeClusterKey(std::uint8_t seed) {
    ClusterKey key{};
    for (std::size_t i = 0; i < key.size(); ++i) {
        key[i] = static_cast<std::uint8_t>(seed + i * 7u);
    }
    return key;
}

} // namespace

// ---------------------------------------------------------------------------
// Crypto primitives (RFC test vectors)
// ---------------------------------------------------------------------------

VORK_TEST("net/crypto_sha256_hmac_rfc") {
    CHECK(toVector(asBytes(sha256(asBytes("")))) ==
          hexBytes("e3b0c44298fc1c149afbf4c8996fb924"
                   "27ae41e4649b934ca495991b7852b855"));
    CHECK(toVector(asBytes(sha256(asBytes("abc")))) ==
          hexBytes("ba7816bf8f01cfea414140de5dae2223"
                   "b00361a396177a9cb410ff61f20015ad"));
    CHECK(toVector(asBytes(sha256(asBytes(
              "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq")))) ==
          hexBytes("248d6a61d20638b8e5c026930c3e6039"
                   "a33ce45964ff2167f6ecedd419db06c1"));

    // RFC 4231 test case 1.
    const auto key1 = hexArray<20>("0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b");
    CHECK(toVector(asBytes(hmac_sha256(asBytes(key1), asBytes("Hi There")))) ==
          hexBytes("b0344c61d8db38535ca8afceaf0bf12b"
                   "881dc200c9833da726e9376c2e32cff7"));

    // RFC 4231 test case 2.
    CHECK(toVector(asBytes(hmac_sha256(asBytes("Jefe"),
                                      asBytes("what do ya want for nothing?")))) ==
          hexBytes("5bdcc146bf60754e6a042426089575c7"
                   "5a003f089d2739839dec58b964ec3843"));

    // RFC 4231 test case 6 (key larger than the SHA-256 block size).
    std::vector<std::uint8_t> long_key(131, 0xAA);
    CHECK(toVector(asBytes(hmac_sha256(
              asBytes(long_key),
              asBytes("Test Using Larger Than Block-Size Key - Hash Key First")))) ==
          hexBytes("60e431591ee0b67f0d8a26aacbf5b77f"
                   "8e0bc6213728c5140546040f0ee37f54"));
}

VORK_TEST("net/crypto_hkdf_rfc5869") {
    // RFC 5869 Appendix A.1.
    const auto ikm1 = hexArray<22>("0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b");
    const auto salt1 = hexBytes("000102030405060708090a0b0c");
    const auto info1 = hexBytes("f0f1f2f3f4f5f6f7f8f9");
    std::array<std::uint8_t, 42> okm1{};
    REQUIRE(hkdf_sha256(asBytes(ikm1), asBytes(salt1), asBytes(info1), asMutBytes(okm1)));
    CHECK(toVector(asBytes(okm1)) ==
          hexBytes("3cb25f25faacd57a90434f64d0362f2a"
                   "2d2d0a90cf1a5a4c5db02d56ecc4c5bf"
                   "34007208d5b887185865"));

    // RFC 5869 Appendix A.3 (empty salt and info).
    const auto ikm3 = hexArray<22>("0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b");
    std::array<std::uint8_t, 42> okm3{};
    REQUIRE(hkdf_sha256(asBytes(ikm3), {}, {}, asMutBytes(okm3)));
    CHECK(toVector(asBytes(okm3)) ==
          hexBytes("8da4e775a563c18f715f802a063c5a31"
                   "b8a11f5c5ee1879ec3454e5f3c738d2d"
                   "9d201395faa4b61a96c8"));

    // HKDF output length limit is 255 * 32 bytes.
    std::array<std::uint8_t, 32> prk = hkdf_extract(asBytes(salt1), asBytes(ikm1));
    std::vector<std::uint8_t> too_long(255u * 32u + 1);
    CHECK(!hkdf_expand(asBytes(prk), {}, asMutBytes(too_long)));
}

VORK_TEST("net/crypto_x25519_rfc7748") {
    // RFC 7748 section 5.2 test vector 1.
    {
        const auto scalar = hexArray<32>(
            "a546e36bf0527c9d3b16154b82465edd"
            "62144c0ac1fc5a18506a2244ba449ac4");
        const auto u = hexArray<32>(
            "e6db6867583030db3594c1a424b15f7c"
            "726624ec26b3353b10a903a6d0ab1c4c");
        X25519Key out{};
        REQUIRE(x25519(asBytes(scalar), asBytes(u), out));
        CHECK(toVector(asBytes(out)) ==
              hexBytes("c3da55379de9c6908e94ea4df28d084f"
                       "32eccf03491c71f754b4075577a28552"));
    }

    // RFC 7748 section 5.2 test vector 2.
    {
        const auto scalar = hexArray<32>(
            "4b66e9d4d1b4673c5ad22691957d6af5"
            "c11b6421e0ea01d42ca4169e7918ba0d");
        const auto u = hexArray<32>(
            "e5210f12786811d3f4b7959d0538ae2c"
            "31dbe7106fc03c3efc4cd549c715a493");
        X25519Key out{};
        REQUIRE(x25519(asBytes(scalar), asBytes(u), out));
        CHECK(toVector(asBytes(out)) ==
              hexBytes("95cbde9476e8907d7aade45cb4b873f8"
                       "8b595a68799fa152e6f8f7647aac7957"));
    }

    // RFC 7748 section 6.1 Diffie-Hellman key exchange.
    {
        const auto alice_priv = hexArray<32>(
            "77076d0a7318a57d3c16c17251b26645"
            "df4c2f87ebc0992ab177fba51db92c2a");
        const auto bob_priv = hexArray<32>(
            "5dab087e624a8a4b79e17f8b83800ee6"
            "6f3bb1292618b6fd1c2f8b27ff88e0eb");
        X25519Key alice_pub{};
        X25519Key bob_pub{};
        REQUIRE(x25519_public_key(asBytes(alice_priv), alice_pub));
        REQUIRE(x25519_public_key(asBytes(bob_priv), bob_pub));
        CHECK(toVector(asBytes(alice_pub)) ==
              hexBytes("8520f0098930a754748b7ddcb43ef75a"
                       "0dbf3a0d26381af4eba4a98eaa9b4e6a"));
        CHECK(toVector(asBytes(bob_pub)) ==
              hexBytes("de9edb7d7b7dc1b4d35b61c2ece43537"
                       "3f8343c85b78674dadfc7e146f882b4f"));

        X25519Key shared_ab{};
        X25519Key shared_ba{};
        REQUIRE(x25519(asBytes(alice_priv), asBytes(bob_pub), shared_ab));
        REQUIRE(x25519(asBytes(bob_priv), asBytes(alice_pub), shared_ba));
        CHECK(shared_ab == shared_ba);
        CHECK(toVector(asBytes(shared_ab)) ==
              hexBytes("4a5d9d5ba4ce2de1728e3bf480350f25"
                       "e07e21c947d19e3376f09b3c1e161742"));
    }

    // RFC 7748 section 6.1 iterated test vector (1,000 iterations).
    {
        const auto base = hexArray<32>(
            "09000000000000000000000000000000"
            "00000000000000000000000000000000");
        X25519Key k = base;
        X25519Key u = base;
        for (int i = 0; i < 1000; ++i) {
            X25519Key next{};
            REQUIRE(x25519(asBytes(k), asBytes(u), next));
            u = k;
            k = next;
        }
        CHECK(toVector(asBytes(k)) ==
              hexBytes("684cf59ba83309552800ef566f2f4d3c"
                       "1c3887c49360e3875f2eb94d99532c51"));
    }

    // Low-order point produces the all-zero shared secret and is rejected.
    {
        const auto scalar = hexArray<32>(
            "77076d0a7318a57d3c16c17251b26645"
            "df4c2f87ebc0992ab177fba51db92c2a");
        const std::array<std::uint8_t, 32> zero{};
        X25519Key out{};
        CHECK(!x25519(asBytes(scalar), asBytes(zero), out));
    }
}

VORK_TEST("net/crypto_chacha20_poly1305_rfc8439") {
    // RFC 8439 section 2.8.2 AEAD test vector.
    const auto key = hexArray<32>(
        "808182838485868788898a8b8c8d8e8f"
        "909192939495969798999a9b9c9d9e9f");
    const auto nonce = hexArray<12>("070000004041424344454647");
    const auto aad = hexBytes("50515253c0c1c2c3c4c5c6c7");
    const auto plaintext = hexBytes(
        "4c616469657320616e642047656e746c"
        "656d656e206f662074686520636c6173"
        "73206f66202739393a20496620492063"
        "6f756c64206f6666657220796f75206f"
        "6e6c79206f6e652074697020666f7220"
        "746865206675747572652c2073756e73"
        "637265656e20776f756c642062652069"
        "742e");
    const auto expected_ct = hexBytes(
        "d31a8d34648e60db7b86afbc53ef7ec2"
        "a4aded51296e08fea9e2b5a736ee62d6"
        "3dbea45e8ca9671282fafb69da92728b"
        "1a71de0a9e060b2905d6a5b67ecd3b36"
        "92ddbd7f2d778b8c9803aee328091b58"
        "fab324e4fad675945585808b4831d7bc"
        "3ff4def08e4b7a9de576d26586cec64b"
        "6116");
    const auto expected_tag = hexBytes("1ae10b594f09e26a7e902ecbd0600691");

    std::vector<std::uint8_t> ciphertext(plaintext.size());
    std::array<std::uint8_t, kPoly1305TagSize> tag{};
    REQUIRE(chacha20_poly1305_encrypt(
        asBytes(key), asBytes(nonce), asBytes(aad), asBytes(plaintext),
        asMutBytes(ciphertext), asMutBytes(tag)));
    CHECK(ciphertext == expected_ct);
    CHECK(toVector(asBytes(tag)) == expected_tag);

    std::vector<std::uint8_t> decrypted(plaintext.size());
    REQUIRE(chacha20_poly1305_decrypt(
        asBytes(key), asBytes(nonce), asBytes(aad), asBytes(ciphertext),
        asBytes(tag), asMutBytes(decrypted)));
    CHECK(decrypted == plaintext);

    // Any single-bit change in ciphertext, AAD or tag is rejected.
    auto bad_tag = tag;
    bad_tag[0] = static_cast<std::uint8_t>(bad_tag[0] ^ 0x80u);
    std::vector<std::uint8_t> untouched(plaintext.size(), 0xCC);
    CHECK(!chacha20_poly1305_decrypt(
        asBytes(key), asBytes(nonce), asBytes(aad), asBytes(ciphertext),
        asBytes(bad_tag), asMutBytes(untouched)));
    CHECK(std::all_of(untouched.begin(), untouched.end(),
                      [](std::uint8_t b) { return b == 0xCC; }));

    auto bad_ct = ciphertext;
    bad_ct[10] = static_cast<std::uint8_t>(bad_ct[10] ^ 0x01u);
    CHECK(!chacha20_poly1305_decrypt(
        asBytes(key), asBytes(nonce), asBytes(aad), asBytes(bad_ct),
        asBytes(tag), asMutBytes(untouched)));

    auto bad_aad = aad;
    bad_aad[0] = static_cast<std::uint8_t>(bad_aad[0] ^ 0x02u);
    CHECK(!chacha20_poly1305_decrypt(
        asBytes(key), asBytes(nonce), asBytes(bad_aad), asBytes(ciphertext),
        asBytes(tag), asMutBytes(untouched)));
}

VORK_TEST("net/crypto_constant_time_and_random") {
    const std::array<std::uint8_t, 4> a{1, 2, 3, 4};
    const std::array<std::uint8_t, 4> b{1, 2, 3, 4};
    const std::array<std::uint8_t, 4> c{1, 2, 3, 5};
    CHECK(constant_time_equal(asBytes(a), asBytes(b)));
    CHECK(!constant_time_equal(asBytes(a), asBytes(c)));
    CHECK(!constant_time_equal(asBytes(a),
                               std::span<const std::uint8_t>(
                                   reinterpret_cast<const std::uint8_t*>("abc"), 3)));

    std::array<std::uint8_t, 32> r1{};
    std::array<std::uint8_t, 32> r2{};
    CHECK(random_bytes(asMutBytes(r1)));
    CHECK(random_bytes(asMutBytes(r2)));
    CHECK(r1 != r2);

    X25519Key priv{};
    X25519Key pub{};
    CHECK(x25519_keypair(priv, pub));
    bool nonzero = false;
    for (auto byte : pub) nonzero = nonzero || byte != 0;
    CHECK(nonzero);

    std::array<std::uint8_t, 16> secret{};
    secret.fill(0xAB);
    secure_zero(asMutBytes(secret));
    CHECK(std::all_of(secret.begin(), secret.end(), [](std::uint8_t v) { return v == 0; }));
}

// ---------------------------------------------------------------------------
// SecureChannel
// ---------------------------------------------------------------------------

VORK_TEST("net/secure_channel_handshake_and_frames") {
    const ClusterKey key = makeClusterKey(0x21);
    EstablishedPair pair;
    REQUIRE(pair.establish(key, 1024));
    CHECK(pair.client->isEstablished());
    CHECK(pair.server->isEstablished());
    CHECK(pair.client->maxFrameSize() == 1024);

    const std::string hello = "hello from node A";
    REQUIRE(pair.client->sendFrame(asBytes(hello)));
    std::vector<std::uint8_t> received;
    REQUIRE(pair.server->recvFrame(received));
    CHECK(std::string(received.begin(), received.end()) == hello);

    const std::string reply = "reply from node B";
    REQUIRE(pair.server->sendFrame(asBytes(reply)));
    REQUIRE(pair.client->recvFrame(received));
    CHECK(std::string(received.begin(), received.end()) == reply);

    CHECK(pair.client->txSequence() == 1);
    CHECK(pair.server->rxSequence() == 1);
    CHECK(pair.server->txSequence() == 1);
    CHECK(pair.client->rxSequence() == 1);

    // Oversized frame is rejected without breaking the channel.
    std::vector<std::uint8_t> oversized(1025, 0x55);
    std::error_code ec;
    CHECK(!pair.client->sendFrame(asBytes(oversized), &ec));
    CHECK(ec == make_error_code(NetErrc::frame_too_large));
    REQUIRE(pair.client->sendFrame(asBytes("still alive")));
    REQUIRE(pair.server->recvFrame(received));
    CHECK(std::string(received.begin(), received.end()) == "still alive");
}

VORK_TEST("net/secure_channel_rejects_bad_psk_and_mitm") {
    // Mismatched pre-shared cluster keys: client rejects the server proof.
    {
        const ClusterKey client_key = makeClusterKey(0x10);
        const ClusterKey server_key = makeClusterKey(0x99);
        auto state = std::make_shared<MemoryPipeState>();
        auto client = std::make_unique<SecureChannel>(
            std::make_unique<MemoryEndpoint>(state, true));
        auto server = std::make_unique<SecureChannel>(
            std::make_unique<MemoryEndpoint>(state, false));
        std::error_code client_ec;
        std::error_code server_ec;
        std::atomic<bool> client_ok{false};
        std::atomic<bool> server_ok{false};
        runMemoryHandshake(client, server, client_key, server_key,
                           client_ec, server_ec, client_ok, server_ok);
        CHECK(!client_ok.load());
        CHECK(!server_ok.load());
        CHECK(client_ec == make_error_code(NetErrc::authentication_failed));
        CHECK(!client->isEstablished());
        CHECK(!server->isEstablished());
    }

    // A MitM flipping a single bit in the server ephemeral key is detected.
    {
        const ClusterKey key = makeClusterKey(0x42);
        EstablishedPair pair;
        CHECK(!pair.establish(key, kDefaultMaxFrameSize,
                              2, 0, 8 + kX25519KeySize + 3));
        CHECK(!pair.client_ok.load());
        CHECK(!pair.server_ok.load());
        CHECK(pair.client_ec == make_error_code(NetErrc::authentication_failed));
    }

    // A corrupted client finish proof is rejected by the server.
    {
        const ClusterKey key = makeClusterKey(0x7A);
        EstablishedPair pair;
        CHECK(!pair.establish(key, kDefaultMaxFrameSize,
                              1, 1, 8 + 5));
        CHECK(pair.server_ok.load() == false);
        CHECK(pair.server_ec == make_error_code(NetErrc::authentication_failed));
        CHECK(!pair.server->isEstablished());
    }
}

VORK_TEST("net/secure_channel_detects_corruption_and_replay") {
    const ClusterKey key = makeClusterKey(0x33);
    const std::string payload = "authenticated payload number one";
    const std::uint64_t expected_frame_size =
        kFrameHeaderSize + payload.size() + kFrameTagSize;

    struct CorruptionCase {
        const char* name;
        std::size_t offset;
        std::uint8_t mask;
    };
    const std::array<CorruptionCase, 3> cases{{
        {"header_magic", 0, 0x01},
        {"ciphertext", kFrameHeaderSize + 3, 0x01},
        {"tag", kFrameHeaderSize + payload.size() + kFrameTagSize - 1, 0x80},
    }};

    for (const auto& test_case : cases) {
        EstablishedPair pair;
        REQUIRE(pair.establish(key, 1024));
        REQUIRE(pair.client->sendFrame(asBytes(payload)));

        auto frame = takePipeBytes(pair.state, true);
        REQUIRE(frame.size() == expected_frame_size);
        frame[test_case.offset] =
            static_cast<std::uint8_t>(frame[test_case.offset] ^ test_case.mask);
        injectPipeBytes(pair.state, true, asBytes(frame));

        std::vector<std::uint8_t> received;
        std::error_code ec;
        CHECK(!pair.server->recvFrame(received, &ec));
        CHECK(static_cast<bool>(ec));
        CHECK(pair.server->isFailed());
        CHECK(!pair.server->isEstablished() || pair.server->isFailed());
    }

    // Replaying an already-consumed frame is rejected by the sequence counter.
    {
        EstablishedPair pair;
        REQUIRE(pair.establish(key, 1024));
        REQUIRE(pair.client->sendFrame(asBytes(payload)));
        auto frame = takePipeBytes(pair.state, true);
        REQUIRE(frame.size() == expected_frame_size);

        injectPipeBytes(pair.state, true, asBytes(frame));
        std::vector<std::uint8_t> received;
        REQUIRE(pair.server->recvFrame(received));
        CHECK(std::string(received.begin(), received.end()) == payload);

        injectPipeBytes(pair.state, true, asBytes(frame));
        std::error_code ec;
        CHECK(!pair.server->recvFrame(received, &ec));
        CHECK(ec == make_error_code(NetErrc::replay_detected));
    }

    // Out-of-order delivery (frame seq 1 before seq 0) is also rejected.
    {
        EstablishedPair pair;
        REQUIRE(pair.establish(key, 1024));
        REQUIRE(pair.client->sendFrame(asBytes(payload)));
        REQUIRE(pair.client->sendFrame(asBytes("second frame")));
        auto frames = takePipeBytes(pair.state, true);
        const std::size_t first_len = static_cast<std::size_t>(expected_frame_size);
        const std::size_t second_len = frames.size() - first_len;
        REQUIRE(first_len > 0);
        REQUIRE(second_len >= kFrameHeaderSize + kFrameTagSize);
        std::vector<std::uint8_t> reordered;
        reordered.insert(reordered.end(), frames.begin() + static_cast<std::ptrdiff_t>(first_len),
                         frames.end());
        reordered.insert(reordered.end(), frames.begin(),
                         frames.begin() + static_cast<std::ptrdiff_t>(first_len));
        injectPipeBytes(pair.state, true, asBytes(reordered));

        std::vector<std::uint8_t> received;
        std::error_code ec;
        CHECK(!pair.server->recvFrame(received, &ec));
        CHECK(ec == make_error_code(NetErrc::protocol_error));
    }
}

// ---------------------------------------------------------------------------
// NodeTransport over real loopback TCP
// ---------------------------------------------------------------------------

VORK_TEST("net/node_transport_handshake_and_concurrent_io") {
    const ClusterKey key = makeClusterKey(0x5A);
    NodeTransportConfig config;
    config.max_frame_size = 64u * 1024u;
    config.handshake_timeout = std::chrono::milliseconds(3000);
    config.io_timeout = std::chrono::milliseconds(3000);
    config.backlog = 8;

    std::error_code ec;
    auto listener = NodeListener::bind("127.0.0.1", 0, config, &ec);
    REQUIRE(listener.has_value());
    CHECK(!ec);
    const std::uint16_t port = listener->localPort();
    REQUIRE(port != 0);

    std::unique_ptr<SecureChannel> server_channel;
    std::error_code server_ec;
    std::thread accept_thread([&] {
        server_channel = listener->accept(key, &server_ec);
    });
    auto client_channel = NodeConnector::connect("127.0.0.1", port, key, config, &ec);
    accept_thread.join();
    REQUIRE(client_channel != nullptr);
    REQUIRE(server_channel != nullptr);
    CHECK(!ec);
    CHECK(!server_ec);
    CHECK(client_channel->isEstablished());
    CHECK(server_channel->isEstablished());

    constexpr int kMessages = 64;
    std::atomic<bool> io_ok{true};
    std::atomic<int> client_received{0};
    std::atomic<int> server_received{0};

    auto payload_for = [](const char* prefix, int index) {
        return std::string(prefix) + ":" + std::to_string(index) + ":" +
               std::string(static_cast<std::size_t>((index * 7) % 113), 'x');
    };

    std::thread client_sender([&] {
        for (int i = 0; i < kMessages; ++i) {
            const std::string msg = payload_for("client", i);
            if (!client_channel->sendFrame(asBytes(msg))) {
                io_ok.store(false);
                return;
            }
        }
    });
    std::thread server_sender([&] {
        for (int i = 0; i < kMessages; ++i) {
            const std::string msg = payload_for("server", i);
            if (!server_channel->sendFrame(asBytes(msg))) {
                io_ok.store(false);
                return;
            }
        }
    });
    std::thread client_receiver([&] {
        std::vector<std::uint8_t> buffer;
        for (int i = 0; i < kMessages; ++i) {
            if (!client_channel->recvFrame(buffer)) {
                io_ok.store(false);
                return;
            }
            const std::string got(buffer.begin(), buffer.end());
            if (got != payload_for("server", i)) {
                io_ok.store(false);
                return;
            }
            client_received.fetch_add(1);
        }
    });
    std::thread server_receiver([&] {
        std::vector<std::uint8_t> buffer;
        for (int i = 0; i < kMessages; ++i) {
            if (!server_channel->recvFrame(buffer)) {
                io_ok.store(false);
                return;
            }
            const std::string got(buffer.begin(), buffer.end());
            if (got != payload_for("client", i)) {
                io_ok.store(false);
                return;
            }
            server_received.fetch_add(1);
        }
    });

    client_sender.join();
    server_sender.join();
    client_receiver.join();
    server_receiver.join();

    CHECK(io_ok.load());
    CHECK(client_received.load() == kMessages);
    CHECK(server_received.load() == kMessages);
    CHECK(client_channel->txSequence() == kMessages);
    CHECK(server_channel->rxSequence() == kMessages);

    // Wrong cluster key over TCP: both sides must reject the handshake.
    const ClusterKey wrong_key = makeClusterKey(0x7B);
    std::unique_ptr<SecureChannel> rejected_server;
    std::error_code rejected_server_ec;
    std::thread reject_thread([&] {
        rejected_server = listener->accept(key, &rejected_server_ec);
    });
    std::error_code rejected_client_ec;
    auto rejected_client = NodeConnector::connect(
        "127.0.0.1", port, wrong_key, config, &rejected_client_ec);
    reject_thread.join();
    CHECK(rejected_client == nullptr);
    CHECK(rejected_server == nullptr);
    CHECK(rejected_client_ec == make_error_code(NetErrc::authentication_failed));
    CHECK(static_cast<bool>(rejected_server_ec));

    listener->close();
    CHECK(!listener->valid());
}
