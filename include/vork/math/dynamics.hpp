#pragma once
#include <vork/math/ode.hpp>
#include <vork/math/analysis.hpp>
#include "time.hpp"
#include <cmath>
#include <format>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace vork {

// ============================================================================
// 1. ORBIT / INTEGRAL CURVE IN PHASE SPACE
// ============================================================================
template <std::size_t N>
struct PhaseOrbit {
    R<N> initial_condition;
    std::vector<ODEState<N>> states;

    // Converts the orbit to the SpacetimePoint<N, 3> manifold using angular frequency omega
    std::vector<SpacetimePoint<N>> toSpacetime(Real omega = Real(1.0)) const {
        std::vector<SpacetimePoint<N>> out;
        out.reserve(states.size());
        for (const auto& s : states) {
            Tau tau(Real(omega.value() * s.t.value()));
            out.emplace_back(s.x, Time<3>(s.t, tau));
        }
        return out;
    }

    Real duration() const {
        if (states.size() < 2) return Real(0.0);
        return states.back().t - states.front().t;
    }
};

// ============================================================================
// 2. ANALYZER FOR AUTONOMOUS DYNAMICAL SYSTEMS: dx/dt = F(x)
// ============================================================================
template <std::size_t N>
class DynamicalSystem {
private:
    VectorField<N> field_;

public:
    explicit DynamicalSystem(VectorField<N> field) : field_(std::move(field)) {}

    const VectorField<N>& vectorField() const { return field_; }

    // 1. Generates a complete orbit using adaptive RK45
    PhaseOrbit<N> integrateOrbit(const R<N>& x0, Real t_end, double tol = 1e-8) const {
        auto states = ODESolver<N>::solveRK45(
            [this](const R<N>& x, Real) { return field_(x); },
            x0, Real(0.0), t_end, tol
        );
        return PhaseOrbit<N>{x0, std::move(states)};
    }

    // 2. Generates a complete phase portrait from multiple initial conditions
    std::vector<PhaseOrbit<N>> phasePortrait(const std::vector<R<N>>& seeds, Real t_end, double tol = 1e-7) const {
        std::vector<PhaseOrbit<N>> portrait;
        portrait.reserve(seeds.size());
        for (const auto& seed : seeds) {
            portrait.push_back(integrateOrbit(seed, t_end, tol));
        }
        return portrait;
    }

    // 3. Analyzes the equilibrium at a point using FieldAnalyzer<N>
    CriticalPoint<N> analyzeEquilibrium(const R<N>& point) const {
        return FieldAnalyzer<N>::classify(field_, point);
    }

    // 4. Maximum Lyapunov Exponent (lambda_max): measures sensitivity to initial conditions
    //    (chaos if lambda_max > 0)
    Real maxLyapunovExponent(
        const R<N>& x0,
        Real t_total,
        Real dt = Real(0.01),
        double d0 = 1e-8
    ) const {
        R<N> x = x0;
        // Initial perturbation at distance d0 along the first coordinate
        R<N> delta{};
        delta[0] = Real(d0);
        R<N> x_pert = x + delta;

        double sum_log = 0.0;
        int steps = static_cast<int>(t_total.value() / dt.value());
        if (steps <= 0) return Real(0.0);

        for (int i = 0; i < steps; ++i) {
            Real t_curr(i * dt.value());
            x = ODESolver<N>::stepRK4(field_, {t_curr, x}, dt).x;
            x_pert = ODESolver<N>::stepRK4(field_, {t_curr, x_pert}, dt).x;

            R<N> diff = x_pert - x;
            double dist = diff.norm().value();
            if (dist <= 0.0 || std::isnan(dist) || std::isinf(dist)) break;

            // Accumulates the logarithmic divergence rate and renormalizes the perturbation
            sum_log += std::log(dist / d0);
            x_pert = x + diff * Real(d0 / dist);
        }

        return Real(sum_log / (steps * dt.value()));
    }

    // 5. Poincare section: records orbit intersections with the hyperplane x[coord_idx] == plane_val
    std::vector<ODEState<N>> poincareSection(
        const PhaseOrbit<N>& orbit,
        std::size_t coord_idx,
        Real plane_val,
        int direction = 1 // +1 upward crossing, -1 downward crossing, 0 both
    ) const {
        if (coord_idx >= N) throw std::out_of_range("Invalid coordinate index in Poincare section");

        std::vector<ODEState<N>> crossings;
        const auto& pts = orbit.states;
        double target = plane_val.value();

        for (std::size_t i = 1; i < pts.size(); ++i) {
            double prev = pts[i - 1].x[coord_idx].value() - target;
            double curr = pts[i].x[coord_idx].value() - target;

            bool crossed_up = (prev < 0.0 && curr >= 0.0);
            bool crossed_down = (prev > 0.0 && curr <= 0.0);

            if ((direction >= 0 && crossed_up) || (direction <= 0 && crossed_down)) {
                // Exact linear interpolation of the crossing instant
                double alpha = std::abs(prev) / (std::abs(prev) + std::abs(curr));
                Real t_cross = pts[i - 1].t + (pts[i].t - pts[i - 1].t) * Real(alpha);
                R<N> x_cross = pts[i - 1].x + (pts[i].x - pts[i - 1].x) * Real(alpha);
                crossings.push_back({t_cross, x_cross});
            }
        }
        return crossings;
    }
};

// ============================================================================
// 3. HAMILTONIAN SYSTEM: Automatically generates the symplectic flow from H(q, p)
// ============================================================================
template <std::size_t DOF> // DOF = degrees of freedom (phase space dimension 2*DOF)
class HamiltonianSystem {
public:
    static constexpr std::size_t DIM = 2 * DOF;

private:
    ScalarField<DIM> H_; // Hamiltonian H(q_0..q_{DOF-1}, p_0..p_{DOF-1})

public:
    explicit HamiltonianSystem(ScalarField<DIM> hamiltonian) : H_(std::move(hamiltonian)) {}

    Real energy(const R<DIM>& state) const {
        return H_(state)[0];
    }

    // Builds the symplectic VectorField: dq/dt = partial H / partial p, dp/dt = -partial H / partial q
    VectorField<DIM> flowField(Real h = Real(1e-6)) const {
        return VectorField<DIM>([this, h](const R<DIM>& z) -> R<DIM> {
            R<DIM> gradH = H_.gradient(z, h);
            R<DIM> dz;
            for (std::size_t i = 0; i < DOF; ++i) {
                dz[i] = gradH[DOF + i];         // dq_i/dt = +partial H / partial p_i
                dz[DOF + i] = -gradH[i];        // dp_i/dt = -partial H / partial q_i
            }
            return dz;
        });
    }

    DynamicalSystem<DIM> toDynamicalSystem(Real h = Real(1e-6)) const {
        return DynamicalSystem<DIM>(flowField(h));
    }
};

} // namespace vork
