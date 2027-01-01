#pragma once
#include <cstddef>
#include <functional>
#include <utility>
#include <vector>

#include <vork/math/space.hpp>
#include "time.hpp"

namespace vork {

// ============================================================================
// LAYER 2: GENERAL MAPPING BETWEEN SPACES (F: R^M -> R^N)
// ============================================================================
template <std::size_t M, std::size_t N>
class Field {
public:
    using Domain = R<M>;
    using Codomain = R<N>;
    using Mapping = std::function<Codomain(const Domain&)>;

private:
    Mapping func_;

public:
    explicit Field(Mapping f) : func_(std::move(f)) {}

    // Direct evaluation: F(x)
    Codomain operator()(const Domain& x) const {
        return func_(x);
    }

    // Directional / partial derivative with respect to the i-th coordinate (Central differences)
    Codomain partial(const Domain& x, std::size_t var_idx, Real h = Real(1e-6)) const {
        Domain x_plus = x;
        Domain x_minus = x;
        x_plus[var_idx] += h;
        x_minus[var_idx] -= h;
        return (func_(x_plus) - func_(x_minus)) * (Real(1.0) / (Real(2.0) * h));
    }

    // --- Dimension-specific operators (C++20 requires) ---

    // 1. Gradient (grad f) for Scalar Fields (N == 1) -> Returns a vector in R^M
    R<M> gradient(const Domain& x, Real h = Real(1e-6)) const requires (N == 1) {
        R<M> grad;
        for (std::size_t i = 0; i < M; ++i) {
            grad[i] = partial(x, i, h)[0];
        }
        return grad;
    }

    // 2. Tangent Vector / Velocity (dgamma/dt) for Trajectories (M == 1) -> Returns a vector in R^N
    R<N> velocity(Real t, Real h = Real(1e-6)) const requires (M == 1) {
        return partial(R<1>(t), 0, h);
    }

    // 3. Acceleration (d^2 gamma/dt^2) for Trajectories (M == 1) -> Returns a vector in R^N
    R<N> acceleration(Real t, Real h = Real(1e-5)) const requires (M == 1) {
        Domain t_plus(t + h), t_zero(t), t_minus(t - h);
        return (func_(t_plus) - func_(t_zero) * Real(2.0) + func_(t_minus)) * (Real(1.0) / (h * h));
    }

    // 4. Divergence (div F) for Vector Fields (M == N) -> Returns a Real scalar
    Real divergence(const Domain& x, Real h = Real(1e-6)) const requires (M == N) {
        Real div{0.0};
        for (std::size_t i = 0; i < N; ++i) {
            div += partial(x, i, h)[i];
        }
        return div;
    }

    // 5. Curl (curl F), exclusive to R^3 -> R^3
    R<3> curl(const R<3>& x, Real h = Real(1e-6)) const requires (M == 3 && N == 3) {
        auto dF_dx = partial(x, 0, h);
        auto dF_dy = partial(x, 1, h);
        auto dF_dz = partial(x, 2, h);

        return R<3>(
            dF_dy[2] - dF_dz[1], // dFz/dy - dFy/dz
            dF_dz[0] - dF_dx[2], // dFx/dz - dFz/dx
            dF_dx[1] - dF_dy[0]  // dFy/dx - dFx/dy
        );
    }
};

// ============================================================================
// SPECIAL CASES OF F: R^M -> R^N (Mathematical Aliases)
// ============================================================================
template <std::size_t N>
using VectorField = Field<N, N>;   // F: R^N -> R^N

template <std::size_t N>
using ScalarField = Field<N, 1>;   // f: R^N -> R^1

template <std::size_t N>
using Trajectory = Field<1, N>;    // gamma: R^1 -> R^N

// ============================================================================
// TRAJECTORY OVER EXTENDED TEMPORAL MANIFOLD (T x Tau -> R^N)
// ============================================================================
template <std::size_t N = 3>
class SpacetimeTrajectory {
public:
    using Mapping = std::function<R<N>(Real t, Tau tau)>;

private:
    Mapping func_;

public:
    explicit SpacetimeTrajectory(Mapping f) : func_(std::move(f)) {}

    // Evaluates the spatial position at instant (t, tau) and returns the complete SpacetimePoint
    SpacetimePoint<N> at(Real t, Tau tau) const {
        return SpacetimePoint<N>(func_(t, tau), Time<3>(t, tau));
    }

    // Samples a discretized temporal evolution
    std::vector<SpacetimePoint<N>> sample(Real t_start, Real t_end, Real dt, Real omega = Real(1.0)) const {
        std::vector<SpacetimePoint<N>> points;
        for (double t = t_start.value(); t <= t_end.value(); t += dt.value()) {
            Tau tau(Real(omega.value() * t));
            points.push_back(at(Real(t), tau));
        }
        return points;
    }
};

} // namespace vork
