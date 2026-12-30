#include "vork/net/crypto_primitives.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>

namespace vork::net {
namespace {

// ---------------------------------------------------------------------------
// Little-endian load/store helpers
// ---------------------------------------------------------------------------

[[nodiscard]] constexpr std::uint32_t load32_le(const std::uint8_t* p) noexcept {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}

[[nodiscard]] constexpr std::uint32_t load32_be(const std::uint8_t* p) noexcept {
    return (static_cast<std::uint32_t>(p[0]) << 24) |
           (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) |
           static_cast<std::uint32_t>(p[3]);
}

inline void store32_le(std::uint8_t* p, std::uint32_t v) noexcept {
    p[0] = static_cast<std::uint8_t>(v & 0xFFu);
    p[1] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
    p[2] = static_cast<std::uint8_t>((v >> 16) & 0xFFu);
    p[3] = static_cast<std::uint8_t>((v >> 24) & 0xFFu);
}

inline void store32_be(std::uint8_t* p, std::uint32_t v) noexcept {
    p[0] = static_cast<std::uint8_t>((v >> 24) & 0xFFu);
    p[1] = static_cast<std::uint8_t>((v >> 16) & 0xFFu);
    p[2] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
    p[3] = static_cast<std::uint8_t>(v & 0xFFu);
}

inline void store64_be(std::uint8_t* p, std::uint64_t v) noexcept {
    for (int i = 0; i < 8; ++i) {
        p[i] = static_cast<std::uint8_t>((v >> (56 - 8 * i)) & 0xFFu);
    }
}

inline void store64_le(std::uint8_t* p, std::uint64_t v) noexcept {
    for (int i = 0; i < 8; ++i) {
        p[i] = static_cast<std::uint8_t>((v >> (8 * i)) & 0xFFu);
    }
}

// ---------------------------------------------------------------------------
// SHA-256
// ---------------------------------------------------------------------------

inline constexpr std::array<std::uint32_t, 64> kSha256K = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u,
    0x923f82a4u, 0xab1c5ed5u, 0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
    0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u, 0xe49b69c1u, 0xefbe4786u,
    0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u,
    0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
    0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u, 0xa2bfe8a1u, 0xa81a664bu,
    0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au,
    0x5b9cca4fu, 0x682e6ff3u, 0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u};

[[nodiscard]] constexpr std::uint32_t rotr32(std::uint32_t v, int n) noexcept {
    return (v >> n) | (v << (32 - n));
}

[[nodiscard]] constexpr std::uint32_t rotl32(std::uint32_t v, int n) noexcept {
    return (v << n) | (v >> (32 - n));
}

class Sha256Context {
public:
    Sha256Context() noexcept { reset(); }

    void reset() noexcept {
        state_ = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                  0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
        total_len_ = 0;
        buffer_len_ = 0;
    }

    void update(std::span<const std::uint8_t> data) noexcept {
        total_len_ += static_cast<std::uint64_t>(data.size());
        std::size_t offset = 0;
        if (buffer_len_ > 0) {
            const std::size_t need = 64 - buffer_len_;
            const std::size_t take = std::min(need, data.size());
            std::memcpy(buffer_.data() + buffer_len_, data.data(), take);
            buffer_len_ += take;
            offset += take;
            if (buffer_len_ == 64) {
                transform(buffer_.data());
                buffer_len_ = 0;
            }
        }
        while (offset + 64 <= data.size()) {
            transform(data.data() + offset);
            offset += 64;
        }
        if (offset < data.size()) {
            const std::size_t remaining = data.size() - offset;
            std::memcpy(buffer_.data(), data.data() + offset, remaining);
            buffer_len_ = remaining;
        }
    }

    void updateByte(std::uint8_t byte) noexcept {
        std::array<std::uint8_t, 1> one{byte};
        update(one);
    }

    [[nodiscard]] Sha256Digest finalize() noexcept {
        const std::uint64_t bit_len = total_len_ * 8u;
        std::array<std::uint8_t, 1> pad{0x80};
        update(pad);
        std::array<std::uint8_t, 64> zeros{};
        if (buffer_len_ > 56) {
            update(std::span<const std::uint8_t>(zeros.data(), 64 - buffer_len_));
        }
        if (buffer_len_ < 56) {
            update(std::span<const std::uint8_t>(zeros.data(), 56 - buffer_len_));
        }
        std::array<std::uint8_t, 8> length_bytes{};
        for (int i = 0; i < 8; ++i) {
            length_bytes[7 - i] = static_cast<std::uint8_t>((bit_len >> (8 * i)) & 0xFFu);
        }
        update(length_bytes);

        Sha256Digest digest{};
        for (std::size_t i = 0; i < state_.size(); ++i) {
            store32_be(digest.data() + i * 4, state_[i]);
        }
        return digest;
    }

private:
    void transform(const std::uint8_t* block) noexcept {
        std::array<std::uint32_t, 64> w{};
        for (std::size_t i = 0; i < 16; ++i) {
            w[i] = load32_be(block + i * 4);
        }
        for (std::size_t i = 16; i < 64; ++i) {
            const std::uint32_t s0 =
                rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const std::uint32_t s1 =
                rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }

        std::uint32_t a = state_[0];
        std::uint32_t b = state_[1];
        std::uint32_t c = state_[2];
        std::uint32_t d = state_[3];
        std::uint32_t e = state_[4];
        std::uint32_t f = state_[5];
        std::uint32_t g = state_[6];
        std::uint32_t h = state_[7];

        for (std::size_t i = 0; i < 64; ++i) {
            const std::uint32_t s1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
            const std::uint32_t ch = (e & f) ^ (~e & g);
            const std::uint32_t temp1 = h + s1 + ch + kSha256K[i] + w[i];
            const std::uint32_t s0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
            const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const std::uint32_t temp2 = s0 + maj;

            h = g;
            g = f;
            f = e;
            e = d + temp1;
            d = c;
            c = b;
            b = a;
            a = temp1 + temp2;
        }

        state_[0] += a;
        state_[1] += b;
        state_[2] += c;
        state_[3] += d;
        state_[4] += e;
        state_[5] += f;
        state_[6] += g;
        state_[7] += h;
    }

    std::array<std::uint32_t, 8> state_{};
    std::uint64_t total_len_{0};
    std::array<std::uint8_t, 64> buffer_{};
    std::size_t buffer_len_{0};
};

class HmacSha256Context {
public:
    explicit HmacSha256Context(std::span<const std::uint8_t> key) noexcept {
        std::array<std::uint8_t, 64> key_block{};
        if (key.size() > 64) {
            const Sha256Digest hashed = sha256(key);
            std::memcpy(key_block.data(), hashed.data(), hashed.size());
        } else if (!key.empty()) {
            std::memcpy(key_block.data(), key.data(), key.size());
        }
        std::array<std::uint8_t, 64> ipad{};
        for (std::size_t i = 0; i < 64; ++i) {
            ipad[i] = static_cast<std::uint8_t>(key_block[i] ^ 0x36u);
            opad_[i] = static_cast<std::uint8_t>(key_block[i] ^ 0x5Cu);
        }
        inner_.update(ipad);
        secure_zero(key_block);
        secure_zero(ipad);
    }

    void update(std::span<const std::uint8_t> data) noexcept { inner_.update(data); }

    void updateByte(std::uint8_t byte) noexcept { inner_.updateByte(byte); }

    [[nodiscard]] Sha256Digest finalize() noexcept {
        const Sha256Digest inner_digest = inner_.finalize();
        Sha256Context outer;
        outer.update(opad_);
        outer.update(inner_digest);
        secure_zero(opad_);
        return outer.finalize();
    }

private:
    Sha256Context inner_;
    std::array<std::uint8_t, 64> opad_{};
};

// ---------------------------------------------------------------------------
// X25519 field arithmetic (GF(2^255 - 19))
//
// Portable 16-limb signed representation in radix 2^16 (TweetNaCl-style).
// Every field operation runs the exact same sequence of operations regardless
// of operand values; the Montgomery ladder uses constant-time conditional
// swaps, keeping X25519 scalar operations constant-time.
// ---------------------------------------------------------------------------

using Fe = std::array<std::int64_t, 16>;

void feCarry(Fe& o) noexcept {
    for (int i = 0; i < 16; ++i) {
        o[i] += (1LL << 16);
        const std::int64_t c = o[i] >> 16;
        o[(i + 1) * (i < 15)] += c - 1 + 37 * (c - 1) * (i == 15);
        o[i] -= c << 16;
    }
}

void feCswap(Fe& p, Fe& q, int b) noexcept {
    const std::int64_t c = ~(static_cast<std::int64_t>(b) - 1);
    for (int i = 0; i < 16; ++i) {
        const std::int64_t t = c & (p[i] ^ q[i]);
        p[i] ^= t;
        q[i] ^= t;
    }
}

void fePack(std::uint8_t* out, const Fe& n) noexcept {
    Fe m{};
    Fe t = n;
    feCarry(t);
    feCarry(t);
    feCarry(t);
    for (int j = 0; j < 2; ++j) {
        m[0] = t[0] - 0xffed;
        for (int i = 1; i < 15; ++i) {
            m[i] = t[i] - 0xffff - ((m[i - 1] >> 16) & 1);
            m[i - 1] &= 0xffff;
        }
        m[15] = t[15] - 0x7fff - ((m[14] >> 16) & 1);
        const int b = static_cast<int>((m[15] >> 16) & 1);
        m[14] &= 0xffff;
        feCswap(t, m, 1 - b);
    }
    for (int i = 0; i < 16; ++i) {
        out[2 * i] = static_cast<std::uint8_t>(t[i] & 0xff);
        out[2 * i + 1] = static_cast<std::uint8_t>((t[i] >> 8) & 0xff);
    }
}

void feUnpack(Fe& o, const std::uint8_t* n) noexcept {
    for (int i = 0; i < 16; ++i) {
        o[i] = static_cast<std::int64_t>(n[2 * i]) +
               (static_cast<std::int64_t>(n[2 * i + 1]) << 8);
    }
    o[15] &= 0x7fff;
}

void feAdd(Fe& o, const Fe& a, const Fe& b) noexcept {
    for (int i = 0; i < 16; ++i) o[i] = a[i] + b[i];
}

void feSub(Fe& o, const Fe& a, const Fe& b) noexcept {
    for (int i = 0; i < 16; ++i) o[i] = a[i] - b[i];
}

void feMul(Fe& o, const Fe& a, const Fe& b) noexcept {
    std::array<std::int64_t, 31> t{};
    for (int i = 0; i < 16; ++i) {
        for (int j = 0; j < 16; ++j) {
            t[i + j] += a[i] * b[j];
        }
    }
    for (int i = 0; i < 15; ++i) {
        t[i] += 38 * t[i + 16];
    }
    for (int i = 0; i < 16; ++i) o[i] = t[i];
    feCarry(o);
    feCarry(o);
}

void feSquare(Fe& o, const Fe& a) noexcept { feMul(o, a, a); }

void feInvert(Fe& o, const Fe& input) noexcept {
    Fe c = input;
    for (int a = 253; a >= 0; --a) {
        feSquare(c, c);
        if (a != 2 && a != 4) feMul(c, c, input);
    }
    o = c;
}

// ---------------------------------------------------------------------------
// ChaCha20 & Poly1305
// ---------------------------------------------------------------------------

inline void quarterRound(std::uint32_t& a, std::uint32_t& b,
                         std::uint32_t& c, std::uint32_t& d) noexcept {
    a += b;
    d = rotl32(d ^ a, 16);
    c += d;
    b = rotl32(b ^ c, 12);
    a += b;
    d = rotl32(d ^ a, 8);
    c += d;
    b = rotl32(b ^ c, 7);
}

void chacha20Block(const std::uint8_t* key,
                   std::uint32_t counter,
                   const std::uint8_t* nonce,
                   std::uint8_t* out) noexcept {
    std::array<std::uint32_t, 16> state{};
    state[0] = 0x61707865u;
    state[1] = 0x3320646eu;
    state[2] = 0x79622d32u;
    state[3] = 0x6b206574u;
    for (int i = 0; i < 8; ++i) {
        state[4 + i] = load32_le(key + i * 4);
    }
    state[12] = counter;
    state[13] = load32_le(nonce);
    state[14] = load32_le(nonce + 4);
    state[15] = load32_le(nonce + 8);

    std::array<std::uint32_t, 16> working = state;
    for (int round = 0; round < 10; ++round) {
        quarterRound(working[0], working[4], working[8], working[12]);
        quarterRound(working[1], working[5], working[9], working[13]);
        quarterRound(working[2], working[6], working[10], working[14]);
        quarterRound(working[3], working[7], working[11], working[15]);
        quarterRound(working[0], working[5], working[10], working[15]);
        quarterRound(working[1], working[6], working[11], working[12]);
        quarterRound(working[2], working[7], working[8], working[13]);
        quarterRound(working[3], working[4], working[9], working[14]);
    }
    for (std::size_t i = 0; i < 16; ++i) {
        working[i] += state[i];
        store32_le(out + i * 4, working[i]);
    }
}

void chacha20Xor(const std::uint8_t* key,
                 const std::uint8_t* nonce,
                 std::uint32_t initial_counter,
                 std::span<const std::uint8_t> input,
                 std::span<std::uint8_t> output) noexcept {
    std::array<std::uint8_t, 64> keystream{};
    std::uint32_t counter = initial_counter;
    std::size_t offset = 0;
    while (offset < input.size()) {
        chacha20Block(key, counter, nonce, keystream.data());
        ++counter;
        const std::size_t chunk = std::min<std::size_t>(64, input.size() - offset);
        for (std::size_t i = 0; i < chunk; ++i) {
            output[offset + i] = static_cast<std::uint8_t>(input[offset + i] ^ keystream[i]);
        }
        offset += chunk;
    }
    secure_zero(keystream);
}

// Poly1305 with 5 x 26-bit limbs (no 128-bit integer arithmetic required).
class Poly1305Context {
public:
    explicit Poly1305Context(const std::uint8_t* key) noexcept {
        r0_ = (load32_le(key + 0)) & 0x3ffffffu;
        r1_ = (load32_le(key + 3) >> 2) & 0x3ffff03u;
        r2_ = (load32_le(key + 6) >> 4) & 0x3ffc0ffu;
        r3_ = (load32_le(key + 9) >> 6) & 0x3f03fffu;
        r4_ = (load32_le(key + 12) >> 8) & 0x00fffffu;
        s1_ = r1_ * 5u;
        s2_ = r2_ * 5u;
        s3_ = r3_ * 5u;
        s4_ = r4_ * 5u;
        pad0_ = load32_le(key + 16);
        pad1_ = load32_le(key + 20);
        pad2_ = load32_le(key + 24);
        pad3_ = load32_le(key + 28);
    }

    void update(std::span<const std::uint8_t> data) noexcept {
        std::size_t offset = 0;
        if (buffer_len_ > 0) {
            const std::size_t take = std::min<std::size_t>(16 - buffer_len_, data.size());
            std::memcpy(buffer_.data() + buffer_len_, data.data(), take);
            buffer_len_ += take;
            offset += take;
            if (buffer_len_ == 16) {
                processBlock(buffer_.data(), true);
                buffer_len_ = 0;
            }
        }
        while (offset + 16 <= data.size()) {
            processBlock(data.data() + offset, true);
            offset += 16;
        }
        if (offset < data.size()) {
            const std::size_t remaining = data.size() - offset;
            std::memcpy(buffer_.data(), data.data() + offset, remaining);
            buffer_len_ = remaining;
        }
    }

    void finalize(std::uint8_t* out) noexcept {
        if (buffer_len_ > 0) {
            buffer_[buffer_len_] = 1;
            if (buffer_len_ + 1 < 16) {
                std::memset(buffer_.data() + buffer_len_ + 1, 0, 16 - buffer_len_ - 1);
            }
            processBlock(buffer_.data(), false);
            buffer_len_ = 0;
        }

        std::uint32_t c = h1_ >> 26;
        h1_ &= 0x3ffffffu;
        h2_ += c;
        c = h2_ >> 26;
        h2_ &= 0x3ffffffu;
        h3_ += c;
        c = h3_ >> 26;
        h3_ &= 0x3ffffffu;
        h4_ += c;
        c = h4_ >> 26;
        h4_ &= 0x3ffffffu;
        h0_ += c * 5u;
        c = h0_ >> 26;
        h0_ &= 0x3ffffffu;
        h1_ += c;

        std::uint32_t g0 = h0_ + 5u;
        c = g0 >> 26;
        g0 &= 0x3ffffffu;
        std::uint32_t g1 = h1_ + c;
        c = g1 >> 26;
        g1 &= 0x3ffffffu;
        std::uint32_t g2 = h2_ + c;
        c = g2 >> 26;
        g2 &= 0x3ffffffu;
        std::uint32_t g3 = h3_ + c;
        c = g3 >> 26;
        g3 &= 0x3ffffffu;
        const std::uint32_t g4 = h4_ + c - (1u << 26);

        std::uint32_t mask = (g4 >> 31) - 1u;
        g0 &= mask;
        g1 &= mask;
        g2 &= mask;
        g3 &= mask;
        const std::uint32_t g4_masked = g4 & mask;
        mask = ~mask;
        h0_ = (h0_ & mask) | g0;
        h1_ = (h1_ & mask) | g1;
        h2_ = (h2_ & mask) | g2;
        h3_ = (h3_ & mask) | g3;
        h4_ = (h4_ & mask) | g4_masked;

        std::uint32_t f0 = ((h0_) | (h1_ << 26)) & 0xffffffffu;
        std::uint32_t f1 = ((h1_ >> 6) | (h2_ << 20)) & 0xffffffffu;
        std::uint32_t f2 = ((h2_ >> 12) | (h3_ << 14)) & 0xffffffffu;
        std::uint32_t f3 = ((h3_ >> 18) | (h4_ << 8)) & 0xffffffffu;

        std::uint64_t f = static_cast<std::uint64_t>(f0) + pad0_;
        f0 = static_cast<std::uint32_t>(f);
        f = static_cast<std::uint64_t>(f1) + pad1_ + (f >> 32);
        f1 = static_cast<std::uint32_t>(f);
        f = static_cast<std::uint64_t>(f2) + pad2_ + (f >> 32);
        f2 = static_cast<std::uint32_t>(f);
        f = static_cast<std::uint64_t>(f3) + pad3_ + (f >> 32);
        f3 = static_cast<std::uint32_t>(f);

        store32_le(out + 0, f0);
        store32_le(out + 4, f1);
        store32_le(out + 8, f2);
        store32_le(out + 12, f3);
    }

private:
    void processBlock(const std::uint8_t* m, bool full) noexcept {
        const std::uint32_t hibit = full ? (1u << 24) : 0u;
        h0_ += (load32_le(m + 0)) & 0x3ffffffu;
        h1_ += (load32_le(m + 3) >> 2) & 0x3ffffffu;
        h2_ += (load32_le(m + 6) >> 4) & 0x3ffffffu;
        h3_ += (load32_le(m + 9) >> 6) & 0x3ffffffu;
        h4_ += (load32_le(m + 12) >> 8) | hibit;

        const std::uint64_t d0 =
            static_cast<std::uint64_t>(h0_) * r0_ +
            static_cast<std::uint64_t>(h1_) * s4_ +
            static_cast<std::uint64_t>(h2_) * s3_ +
            static_cast<std::uint64_t>(h3_) * s2_ +
            static_cast<std::uint64_t>(h4_) * s1_;
        std::uint64_t d1 =
            static_cast<std::uint64_t>(h0_) * r1_ +
            static_cast<std::uint64_t>(h1_) * r0_ +
            static_cast<std::uint64_t>(h2_) * s4_ +
            static_cast<std::uint64_t>(h3_) * s3_ +
            static_cast<std::uint64_t>(h4_) * s2_;
        std::uint64_t d2 =
            static_cast<std::uint64_t>(h0_) * r2_ +
            static_cast<std::uint64_t>(h1_) * r1_ +
            static_cast<std::uint64_t>(h2_) * r0_ +
            static_cast<std::uint64_t>(h3_) * s4_ +
            static_cast<std::uint64_t>(h4_) * s3_;
        std::uint64_t d3 =
            static_cast<std::uint64_t>(h0_) * r3_ +
            static_cast<std::uint64_t>(h1_) * r2_ +
            static_cast<std::uint64_t>(h2_) * r1_ +
            static_cast<std::uint64_t>(h3_) * r0_ +
            static_cast<std::uint64_t>(h4_) * s4_;
        std::uint64_t d4 =
            static_cast<std::uint64_t>(h0_) * r4_ +
            static_cast<std::uint64_t>(h1_) * r3_ +
            static_cast<std::uint64_t>(h2_) * r2_ +
            static_cast<std::uint64_t>(h3_) * r1_ +
            static_cast<std::uint64_t>(h4_) * r0_;

        std::uint64_t c = d0 >> 26;
        h0_ = static_cast<std::uint32_t>(d0 & 0x3ffffffu);
        d1 += c;
        c = d1 >> 26;
        h1_ = static_cast<std::uint32_t>(d1 & 0x3ffffffu);
        d2 += c;
        c = d2 >> 26;
        h2_ = static_cast<std::uint32_t>(d2 & 0x3ffffffu);
        d3 += c;
        c = d3 >> 26;
        h3_ = static_cast<std::uint32_t>(d3 & 0x3ffffffu);
        d4 += c;
        c = d4 >> 26;
        h4_ = static_cast<std::uint32_t>(d4 & 0x3ffffffu);
        h0_ += static_cast<std::uint32_t>(c) * 5u;
        c = h0_ >> 26;
        h0_ &= 0x3ffffffu;
        h1_ += static_cast<std::uint32_t>(c);
    }

    std::uint32_t r0_{0}, r1_{0}, r2_{0}, r3_{0}, r4_{0};
    std::uint32_t s1_{0}, s2_{0}, s3_{0}, s4_{0};
    std::uint32_t pad0_{0}, pad1_{0}, pad2_{0}, pad3_{0};
    std::uint32_t h0_{0}, h1_{0}, h2_{0}, h3_{0}, h4_{0};
    std::array<std::uint8_t, 16> buffer_{};
    std::size_t buffer_len_{0};
};

void computeAeadTag(const std::uint8_t* poly_key,
                    std::span<const std::uint8_t> aad,
                    std::span<const std::uint8_t> ciphertext,
                    std::uint8_t* tag_out) noexcept {
    Poly1305Context poly(poly_key);
    poly.update(aad);
    static constexpr std::array<std::uint8_t, 16> kZeros{};
    const std::size_t aad_pad = (16u - (aad.size() % 16u)) % 16u;
    if (aad_pad > 0) {
        poly.update(std::span<const std::uint8_t>(kZeros.data(), aad_pad));
    }
    poly.update(ciphertext);
    const std::size_t ct_pad = (16u - (ciphertext.size() % 16u)) % 16u;
    if (ct_pad > 0) {
        poly.update(std::span<const std::uint8_t>(kZeros.data(), ct_pad));
    }
    std::array<std::uint8_t, 16> lengths{};
    store64_le(lengths.data(), static_cast<std::uint64_t>(aad.size()));
    store64_le(lengths.data() + 8, static_cast<std::uint64_t>(ciphertext.size()));
    poly.update(lengths);
    poly.finalize(tag_out);
}

} // namespace

// ---------------------------------------------------------------------------
// Public helpers
// ---------------------------------------------------------------------------

bool constant_time_equal(std::span<const std::uint8_t> a,
                         std::span<const std::uint8_t> b) noexcept {
    if (a.size() != b.size()) return false;
    std::uint8_t diff = 0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        diff = static_cast<std::uint8_t>(diff | (a[i] ^ b[i]));
    }
    return diff == 0;
}

void secure_zero(std::span<std::uint8_t> data) noexcept {
    volatile std::uint8_t* p = data.data();
    for (std::size_t i = 0; i < data.size(); ++i) {
        p[i] = 0;
    }
}

bool random_bytes(std::span<std::uint8_t> out) noexcept {
    return platform::secure_random_bytes(out);
}

Sha256Digest sha256(std::span<const std::uint8_t> data) noexcept {
    Sha256Context ctx;
    ctx.update(data);
    return ctx.finalize();
}

Sha256Digest hmac_sha256(std::span<const std::uint8_t> key,
                         std::span<const std::uint8_t> message) noexcept {
    HmacSha256Context ctx(key);
    ctx.update(message);
    return ctx.finalize();
}

Sha256Digest hkdf_extract(std::span<const std::uint8_t> salt,
                          std::span<const std::uint8_t> ikm) noexcept {
    static constexpr std::array<std::uint8_t, kSha256Size> kZeroSalt{};
    if (salt.empty()) {
        return hmac_sha256(kZeroSalt, ikm);
    }
    return hmac_sha256(salt, ikm);
}

bool hkdf_expand(std::span<const std::uint8_t> prk,
                 std::span<const std::uint8_t> info,
                 std::span<std::uint8_t> out) noexcept {
    if (out.empty()) return true;
    if (prk.empty() || out.size() > 255u * kSha256Size) return false;

    Sha256Digest previous{};
    bool have_previous = false;
    std::size_t written = 0;
    std::uint8_t counter = 1;
    while (written < out.size()) {
        HmacSha256Context ctx(prk);
        if (have_previous) ctx.update(previous);
        ctx.update(info);
        ctx.updateByte(counter);
        previous = ctx.finalize();
        have_previous = true;
        const std::size_t take = std::min<std::size_t>(kSha256Size, out.size() - written);
        std::memcpy(out.data() + written, previous.data(), take);
        written += take;
        ++counter;
    }
    secure_zero(previous);
    return true;
}

bool hkdf_sha256(std::span<const std::uint8_t> ikm,
                 std::span<const std::uint8_t> salt,
                 std::span<const std::uint8_t> info,
                 std::span<std::uint8_t> out) noexcept {
    Sha256Digest prk = hkdf_extract(salt, ikm);
    const bool ok = hkdf_expand(prk, info, out);
    secure_zero(prk);
    return ok;
}

// ---------------------------------------------------------------------------
// X25519
// ---------------------------------------------------------------------------

bool x25519(std::span<const std::uint8_t> scalar,
            std::span<const std::uint8_t> u_coordinate,
            X25519Key& out) noexcept {
    if (scalar.size() != kX25519ScalarSize || u_coordinate.size() != kX25519KeySize) {
        return false;
    }

    std::array<std::uint8_t, 32> z{};
    std::memcpy(z.data(), scalar.data(), 32);
    z[31] = static_cast<std::uint8_t>((z[31] & 127u) | 64u);
    z[0] = static_cast<std::uint8_t>(z[0] & 248u);

    Fe x{};
    feUnpack(x, u_coordinate.data());

    Fe a{}, b{}, c{}, d{}, e{}, f{};
    b = x;
    a[0] = 1;
    d[0] = 1;

    constexpr Fe kA24 = {0xDB41, 1};

    for (int i = 254; i >= 0; --i) {
        const int r = (z[static_cast<std::size_t>(i) >> 3] >> (i & 7)) & 1;
        feCswap(a, b, r);
        feCswap(c, d, r);
        feAdd(e, a, c);
        feSub(a, a, c);
        feAdd(c, b, d);
        feSub(b, b, d);
        feSquare(d, e);
        feSquare(f, a);
        feMul(a, c, a);
        feMul(c, b, e);
        feAdd(e, a, c);
        feSub(a, a, c);
        feSquare(b, a);
        feSub(c, d, f);
        feMul(a, c, kA24);
        feAdd(a, a, d);
        feMul(c, c, a);
        feMul(a, d, f);
        feMul(d, b, x);
        feSquare(b, e);
        feCswap(a, b, r);
        feCswap(c, d, r);
    }

    Fe inv{};
    feInvert(inv, c);
    Fe result{};
    feMul(result, a, inv);

    std::array<std::uint8_t, 32> packed{};
    fePack(packed.data(), result);
    secure_zero(z);
    secure_zero(std::span<std::uint8_t>(
        reinterpret_cast<std::uint8_t*>(inv.data()), sizeof(inv)));
    secure_zero(std::span<std::uint8_t>(
        reinterpret_cast<std::uint8_t*>(result.data()), sizeof(result)));

    out = packed;
    std::uint8_t acc = 0;
    for (std::uint8_t v : packed) acc = static_cast<std::uint8_t>(acc | v);
    return acc != 0;
}

bool x25519_public_key(std::span<const std::uint8_t> private_key,
                       X25519Key& out) noexcept {
    static constexpr std::array<std::uint8_t, 32> kBasePoint = {9};
    return x25519(private_key, kBasePoint, out);
}

bool x25519_keypair(X25519Key& private_key,
                    X25519Key& public_key) noexcept {
    if (!random_bytes(private_key)) return false;
    if (!x25519_public_key(private_key, public_key)) {
        secure_zero(private_key);
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// ChaCha20-Poly1305 AEAD
// ---------------------------------------------------------------------------

bool chacha20_poly1305_encrypt(std::span<const std::uint8_t> key,
                               std::span<const std::uint8_t> nonce,
                               std::span<const std::uint8_t> aad,
                               std::span<const std::uint8_t> plaintext,
                               std::span<std::uint8_t> ciphertext,
                               std::span<std::uint8_t> tag) noexcept {
    if (key.size() != kChaCha20KeySize || nonce.size() != kChaCha20NonceSize ||
        ciphertext.size() != plaintext.size() || tag.size() != kPoly1305TagSize) {
        return false;
    }

    std::array<std::uint8_t, 64> poly_block{};
    chacha20Block(key.data(), 0, nonce.data(), poly_block.data());
    chacha20Xor(key.data(), nonce.data(), 1, plaintext, ciphertext);
    computeAeadTag(poly_block.data(), aad, ciphertext, tag.data());
    secure_zero(poly_block);
    return true;
}

bool chacha20_poly1305_decrypt(std::span<const std::uint8_t> key,
                               std::span<const std::uint8_t> nonce,
                               std::span<const std::uint8_t> aad,
                               std::span<const std::uint8_t> ciphertext,
                               std::span<const std::uint8_t> tag,
                               std::span<std::uint8_t> plaintext) noexcept {
    if (key.size() != kChaCha20KeySize || nonce.size() != kChaCha20NonceSize ||
        plaintext.size() != ciphertext.size() || tag.size() != kPoly1305TagSize) {
        return false;
    }

    std::array<std::uint8_t, 64> poly_block{};
    chacha20Block(key.data(), 0, nonce.data(), poly_block.data());
    Poly1305Tag expected{};
    computeAeadTag(poly_block.data(), aad, ciphertext, expected.data());
    secure_zero(poly_block);

    const bool valid = constant_time_equal(expected, tag);
    if (!valid) {
        secure_zero(expected);
        return false;
    }
    chacha20Xor(key.data(), nonce.data(), 1, ciphertext, plaintext);
    secure_zero(expected);
    return true;
}

} // namespace vork::net
