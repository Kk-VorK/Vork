#pragma once
#include <array>
#include <concepts>
#include <cstddef>
#include <format>
#include <numeric>
#include <ostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace vork {

// ============================================================================
// 1. C++20 GROUP CONCEPT: Defines the algebraic structure (G, *)
// ============================================================================
template <typename G>
concept GroupElement = requires(G a, G b) {
    { G::identity() } -> std::same_as<G>;   // Existence of the identity element e
    { a * b } -> std::same_as<G>;           // Closed binary operation
    { a.inverse() } -> std::same_as<G>;     // Existence of the inverse element a^-1
    { a == b } -> std::convertible_to<bool>;
};

// Generic group axiom checker for any type satisfying GroupElement
template <GroupElement G>
struct GroupAxioms {
    static bool checkIdentity(const G& a) {
        G e = G::identity();
        return (a * e == a) && (e * a == a);
    }

    static bool checkInverse(const G& a) {
        G e = G::identity();
        G inv = a.inverse();
        return (a * inv == e) && (inv * a == e);
    }

    static bool checkAssociativity(const G& a, const G& b, const G& c) {
        return ((a * b) * c) == (a * (b * c));
    }
};

// ============================================================================
// 2. FINITE CYCLIC GROUP Z_N (Modular arithmetic, discrete analogue of Tau)
// ============================================================================
template <std::size_t N>
class Cyclic {
    static_assert(N > 0, "The order N of cyclic group Z_N must be greater than 0");

private:
    std::size_t k_{0};

    static constexpr std::size_t mod(long long val) {
        long long m = val % static_cast<long long>(N);
        return static_cast<std::size_t>(m < 0 ? m + static_cast<long long>(N) : m);
    }

public:
    constexpr Cyclic() = default;
    constexpr explicit Cyclic(long long k) : k_(mod(k)) {}

    constexpr std::size_t value() const { return k_; }
    static constexpr std::size_t order() { return N; }

    // Group axioms
    static constexpr Cyclic identity() { return Cyclic(0); }

    constexpr Cyclic operator*(const Cyclic& other) const {
        return Cyclic(static_cast<long long>(k_ + other.k_));
    }

    constexpr Cyclic inverse() const {
        return Cyclic(k_ == 0 ? 0 : static_cast<long long>(N - k_));
    }

    // Group exponentiation: g^m
    constexpr Cyclic power(long long m) const {
        return Cyclic(static_cast<long long>(k_) * m);
    }

    constexpr bool operator==(const Cyclic& other) const = default;

    std::string toString() const {
        return std::format("[{}]_Z{}", k_, N);
    }
};

// ============================================================================
// 3. SYMMETRIC GROUP S_N (Permutations of N elements)
// ============================================================================
template <std::size_t N>
class Permutation {
    static_assert(N > 0, "The degree N of symmetric group S_N must be greater than 0");

private:
    std::array<std::size_t, N> map_{};

public:
    // By default constructs the identity permutation: (0, 1, ..., N-1)
    constexpr Permutation() {
        for (std::size_t i = 0; i < N; ++i) map_[i] = i;
    }

    // Constructor from an image list, e.g. Permutation<3>({1, 2, 0})
    constexpr explicit Permutation(const std::array<std::size_t, N>& mapping) : map_(mapping) {
        std::array<bool, N> seen{};
        for (std::size_t x : map_) {
            if (x >= N || seen[x]) {
                throw std::invalid_argument("Invalid permutation: not a bijection on {0..N-1}");
            }
            seen[x] = true;
        }
    }

    static constexpr Permutation identity() { return Permutation(); }

    constexpr std::size_t operator()(std::size_t i) const { return map_[i]; }

    // Permutation composition: (sigma * tau)(i) = sigma(tau(i))
    constexpr Permutation operator*(const Permutation& other) const {
        std::array<std::size_t, N> composed{};
        for (std::size_t i = 0; i < N; ++i) {
            composed[i] = map_[other.map_[i]];
        }
        return Permutation(composed);
    }

    // Inverse permutation sigma^-1
    constexpr Permutation inverse() const {
        std::array<std::size_t, N> inv{};
        for (std::size_t i = 0; i < N; ++i) {
            inv[map_[i]] = i;
        }
        return Permutation(inv);
    }

    // Sign / parity of the permutation (+1 if even, -1 if odd -> Levi-Civita symbol)
    constexpr int sign() const {
        int inversions = 0;
        for (std::size_t i = 0; i < N; ++i) {
            for (std::size_t j = i + 1; j < N; ++j) {
                if (map_[i] > map_[j]) ++inversions;
            }
        }
        return (inversions % 2 == 0) ? 1 : -1;
    }

    // Action of S_N on any vector R<N> (permutes its coordinates)
    template <typename Vec>
    constexpr Vec actOn(const Vec& v) const {
        Vec res;
        for (std::size_t i = 0; i < N; ++i) {
            res[map_[i]] = v[i];
        }
        return res;
    }

    constexpr bool operator==(const Permutation& other) const = default;

    std::string toString() const {
        std::ostringstream oss;
        oss << "S" << N << "(";
        for (std::size_t i = 0; i < N; ++i) {
            oss << map_[i] << (i + 1 < N ? " " : "");
        }
        oss << ")";
        return oss.str();
    }
};

// Compile-time verification that both satisfy the GroupElement concept
static_assert(GroupElement<Cyclic<5>>);
static_assert(GroupElement<Permutation<3>>);

template <std::size_t N>
inline std::ostream& operator<<(std::ostream& os, const Cyclic<N>& c) { return os << c.toString(); }

template <std::size_t N>
inline std::ostream& operator<<(std::ostream& os, const Permutation<N>& p) { return os << p.toString(); }

} // namespace vork
