#pragma once
#include <vork/math/space.hpp>
#include <vork/math/groups.hpp>
#include <array>
#include <concepts>
#include <cstddef>
#include <numeric>
#include <stdexcept>
#include <utility>

namespace vork {

// ============================================================================
// 1. GENERIC TENSOR OF RANK K OVER R^N (N^K components)
// ============================================================================
template <std::size_t N, std::size_t Rank>
class Tensor {
    static_assert(N > 0, "The dimension N of the space must be greater than 0");

public:
    static constexpr std::size_t size() {
        std::size_t res = 1;
        for (std::size_t i = 0; i < Rank; ++i) res *= N;
        return res;
    }

    using MultiIndex = std::array<std::size_t, Rank>;

private:
    std::array<Real, size()> data_{};

    static constexpr std::size_t flatten(const MultiIndex& idx) {
        std::size_t flat = 0;
        std::size_t stride = 1;
        for (std::size_t k = Rank; k > 0; --k) {
            if (idx[k - 1] >= N) throw std::out_of_range("Tensor index out of range");
            flat += idx[k - 1] * stride;
            stride *= N;
        }
        return flat;
    }

public:
    constexpr Tensor() = default;

    // Safe variadic access: T(i, j, k)
    template <typename... Indices>
    requires (sizeof...(Indices) == Rank && (std::convertible_to<Indices, std::size_t> && ...))
    constexpr Real& operator()(Indices... indices) {
        return data_[flatten(MultiIndex{static_cast<std::size_t>(indices)...})];
    }

    template <typename... Indices>
    requires (sizeof...(Indices) == Rank && (std::convertible_to<Indices, std::size_t> && ...))
    constexpr const Real& operator()(Indices... indices) const {
        return data_[flatten(MultiIndex{static_cast<std::size_t>(indices)...})];
    }

    constexpr Real& at(const MultiIndex& idx) { return data_[flatten(idx)]; }
    constexpr const Real& at(const MultiIndex& idx) const { return data_[flatten(idx)]; }

    // Tensor vector space operations
    constexpr Tensor operator+(const Tensor& other) const {
        Tensor res;
        for (std::size_t i = 0; i < size(); ++i) res.data_[i] = data_[i] + other.data_[i];
        return res;
    }

    constexpr Tensor operator-(const Tensor& other) const {
        Tensor res;
        for (std::size_t i = 0; i < size(); ++i) res.data_[i] = data_[i] - other.data_[i];
        return res;
    }

    constexpr Tensor operator*(Real scalar) const {
        Tensor res;
        for (std::size_t i = 0; i < size(); ++i) res.data_[i] = data_[i] * scalar;
        return res;
    }

    // Conversion from vector R<N> for rank-1 tensors
    static constexpr Tensor fromVector(const R<N>& v) requires (Rank == 1) {
        Tensor t;
        for (std::size_t i = 0; i < N; ++i) t(i) = v[i];
        return t;
    }

    constexpr R<N> toVector() const requires (Rank == 1) {
        R<N> v;
        for (std::size_t i = 0; i < N; ++i) v[i] = (*this)(i);
        return v;
    }

    // Kronecker delta delta_ij (rank 2)
    static constexpr Tensor kroneckerDelta() requires (Rank == 2) {
        Tensor delta;
        for (std::size_t i = 0; i < N; ++i) delta(i, i) = Real(1.0);
        return delta;
    }

    // Levi-Civita symbol epsilon_{i1...iN} using the parity of Permutation<N> from groups.hpp
    static constexpr Tensor leviCivita() requires (Rank == N) {
        Tensor eps;
        MultiIndex idx{};
        for (std::size_t i = 0; i < N; ++i) idx[i] = i;

        // Generates all permutations and assigns their sign (+1 or -1)
        auto generate = [&](auto& self, std::size_t k) -> void {
            if (k == N) {
                Permutation<N> p(idx);
                eps.at(idx) = Real(static_cast<double>(p.sign()));
                return;
            }
            for (std::size_t i = k; i < N; ++i) {
                std::swap(idx[k], idx[i]);
                self(self, k + 1);
                std::swap(idx[k], idx[i]);
            }
        };
        generate(generate, 0);
        return eps;
    }

    // Contraction of a pair of indices (idx1, idx2) -> reduces rank by 2
    template <std::size_t Idx1, std::size_t Idx2>
    requires (Rank >= 2 && Idx1 < Idx2 && Idx2 < Rank)
    constexpr Tensor<N, Rank - 2> contract() const {
        Tensor<N, Rank - 2> res;
        typename Tensor<N, Rank - 2>::MultiIndex out_idx{};
        MultiIndex in_idx{};

        auto recurse = [&](auto& self, std::size_t out_pos, std::size_t in_pos) -> void {
            if (in_pos == Rank) {
                Real sum{0.0};
                for (std::size_t k = 0; k < N; ++k) {
                    in_idx[Idx1] = k;
                    in_idx[Idx2] = k;
                    sum += this->at(in_idx);
                }
                res.at(out_idx) = sum;
                return;
            }
            if (in_pos == Idx1 || in_pos == Idx2) {
                self(self, out_pos, in_pos + 1);
            } else {
                for (std::size_t i = 0; i < N; ++i) {
                    out_idx[out_pos] = i;
                    in_idx[in_pos] = i;
                    self(self, out_pos + 1, in_pos + 1);
                }
            }
        };
        recurse(recurse, 0, 0);
        return res;
    }
};

// ============================================================================
// 2. EXTERIOR TENSOR PRODUCT: (A (x) B)_{i1..iR1, j1..jR2} = A_{i...} * B_{j...}
// ============================================================================
template <std::size_t N, std::size_t R1, std::size_t R2>
constexpr Tensor<N, R1 + R2> tensorProduct(const Tensor<N, R1>& A, const Tensor<N, R2>& B) {
    Tensor<N, R1 + R2> res;
    typename Tensor<N, R1>::MultiIndex idxA{};
    typename Tensor<N, R2>::MultiIndex idxB{};
    typename Tensor<N, R1 + R2>::MultiIndex idxOut{};

    auto fillB = [&](auto& selfB, std::size_t posB) -> void {
        if (posB == R2) {
            res.at(idxOut) = A.at(idxA) * B.at(idxB);
            return;
        }
        for (std::size_t i = 0; i < N; ++i) {
            idxB[posB] = i;
            idxOut[R1 + posB] = i;
            selfB(selfB, posB + 1);
        }
    };

    auto fillA = [&](auto& selfA, std::size_t posA) -> void {
        if (posA == R1) {
            fillB(fillB, 0);
            return;
        }
        for (std::size_t i = 0; i < N; ++i) {
            idxA[posA] = i;
            idxOut[posA] = i;
            selfA(selfA, posA + 1);
        }
    };

    fillA(fillA, 0);
    return res;
}

// Useful aliases in physics and differential geometry
template <std::size_t N> using Covector = Tensor<N, 1>;
template <std::size_t N> using MetricTensor = Tensor<N, 2>;
template <std::size_t N> using ConnectionSymbols = Tensor<N, 3>; // Gamma^lambda_{mu nu}
template <std::size_t N> using RiemannTensor = Tensor<N, 4>;     // R^rho_{sigma mu nu}

} // namespace vork
