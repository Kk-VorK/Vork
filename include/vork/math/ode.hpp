#pragma once
#include <vork/math/space.hpp>
#include <vork/math/fields.hpp>
#include <algorithm>
#include <cmath>
#include <functional>
#include <stdexcept>
#include <utility>
#include <vector>

namespace vork {

// ============================================================================
// 1. BASE STRUCTURES FOR INITIAL VALUE PROBLEMS: dx/dt = F(x, t)
// ============================================================================
template <std::size_t N>
struct ODEState {
    Real t{0.0};
    R<N> x{};
};

// Non-autonomous vector field F: R^N x R -> R^N
template <std::size_t N>
using NonAutonomousField = std::function<R<N>(const R<N>&, Real)>;

// ============================================================================
// 2. NUMERICAL INTEGRATION ENGINE (Euler, RK4, Adaptive RK45, Verlet)
// ============================================================================
template <std::size_t N>
class ODESolver {
public:
    // --- A. Euler method (1st order - basic reference) ---
    static ODEState<N> stepEuler(const NonAutonomousField<N>& f, const ODEState<N>& state, Real dt) {
        R<N> dx = f(state.x, state.t) * dt;
        return {state.t + dt, state.x + dx};
    }

    // --- B. Classical 4th-order Runge-Kutta (RK4 - fixed step) ---
    static ODEState<N> stepRK4(const NonAutonomousField<N>& f, const ODEState<N>& state, Real dt) {
        Real half_dt = dt * Real(0.5);
        Real sixth_dt = dt / Real(6.0);

        R<N> k1 = f(state.x, state.t);
        R<N> k2 = f(state.x + k1 * half_dt, state.t + half_dt);
        R<N> k3 = f(state.x + k2 * half_dt, state.t + half_dt);
        R<N> k4 = f(state.x + k3 * dt, state.t + dt);

        R<N> next_x = state.x + (k1 + k2 * Real(2.0) + k3 * Real(2.0) + k4) * sixth_dt;
        return {state.t + dt, next_x};
    }

    // Direct overload for autonomous systems defined with VectorField<N>
    static ODEState<N> stepRK4(const VectorField<N>& field, const ODEState<N>& state, Real dt) {
        return stepRK4([&field](const R<N>& x, Real) { return field(x); }, state, dt);
    }

    // Full integration on [t0, t_end] with fixed-step RK4
    static std::vector<ODEState<N>> solveRK4(
        const NonAutonomousField<N>& f,
        const R<N>& x0,
        Real t0,
        Real t_end,
        Real dt
    ) {
        if (dt.value() <= 0.0 || t_end.value() < t0.value()) {
            throw std::invalid_argument("Invalid interval or step dt in solveRK4");
        }

        std::vector<ODEState<N>> trajectory;
        ODEState<N> current{t0, x0};
        trajectory.push_back(current);

        while (current.t.value() < t_end.value() - 1e-12) {
            Real step = std::min(dt.value(), t_end.value() - current.t.value());
            current = stepRK4(f, current, step);
            trajectory.push_back(current);
        }
        return trajectory;
    }

    static std::vector<ODEState<N>> solveRK4(
        const VectorField<N>& field,
        const R<N>& x0,
        Real t0,
        Real t_end,
        Real dt
    ) {
        return solveRK4([&field](const R<N>& x, Real) { return field(x); }, x0, t0, t_end, dt);
    }

    // --- C. Dormand-Prince RK45 (adaptive step with error control) ---
    static std::vector<ODEState<N>> solveRK45(
        const NonAutonomousField<N>& f,
        const R<N>& x0,
        Real t0,
        Real t_end,
        double tol = 1e-8,
        double h_init = 1e-2,
        double h_min = 1e-10,
        double h_max = 0.5
    ) {
        std::vector<ODEState<N>> trajectory;
        ODEState<N> curr{t0, x0};
        trajectory.push_back(curr);

        double t = t0.value();
        double tf = t_end.value();
        double h = std::min(h_init, tf - t);

        // Dormand-Prince coefficients
        while (t < tf - 1e-12) {
            if (t + h > tf) h = tf - t;
            Real H(h);

            R<N> k1 = f(curr.x, Real(t));
            R<N> k2 = f(curr.x + k1 * (H * Real(1.0 / 5.0)), Real(t + h * (1.0 / 5.0)));
            R<N> k3 = f(curr.x + (k1 * Real(3.0 / 40.0) + k2 * Real(9.0 / 40.0)) * H, Real(t + h * (3.0 / 10.0)));
            R<N> k4 = f(curr.x + (k1 * Real(44.0 / 45.0) - k2 * Real(56.0 / 15.0) + k3 * Real(32.0 / 9.0)) * H, Real(t + h * (4.0 / 5.0)));
            R<N> k5 = f(curr.x + (k1 * Real(19372.0 / 6561.0) - k2 * Real(25360.0 / 2187.0) + k3 * Real(64448.0 / 6561.0) - k4 * Real(212.0 / 729.0)) * H, Real(t + h * (8.0 / 9.0)));
            R<N> k6 = f(curr.x + (k1 * Real(9017.0 / 3168.0) - k2 * Real(355.0 / 33.0) + k3 * Real(46732.0 / 5247.0) + k4 * Real(49.0 / 176.0) - k5 * Real(5103.0 / 18656.0)) * H, Real(t + h));

            // 5th-order solution
            R<N> x5 = curr.x + (k1 * Real(35.0 / 384.0) + k3 * Real(500.0 / 1113.0) + k4 * Real(125.0 / 192.0) - k5 * Real(2187.0 / 6784.0) + k6 * Real(11.0 / 84.0)) * H;
            R<N> k7 = f(x5, Real(t + h));

            // 4th-order solution used to estimate the local error
            R<N> x4 = curr.x + (k1 * Real(5179.0 / 57600.0) + k3 * Real(7571.0 / 16695.0) + k4 * Real(393.0 / 640.0) - k5 * Real(92097.0 / 339200.0) + k6 * Real(187.0 / 2100.0) + k7 * Real(1.0 / 40.0)) * H;

            double err = (x5 - x4).norm().value();

            if (err <= tol || h <= h_min) {
                t += h;
                curr = {Real(t), x5};
                trajectory.push_back(curr);
            }

            // Optimal step size adjustment for h
            double scale = (err == 0.0) ? 2.0 : 0.9 * std::pow(tol / err, 0.2);
            h = std::clamp(h * std::clamp(scale, 0.2, 5.0), h_min, h_max);
        }
        return trajectory;
    }

    // --- D. Symplectic Velocity Verlet integrator (for 2nd-order systems: d^2q/dt^2 = a(q)) ---
    struct MechanicalState {
        Real t{0.0};
        R<N> q{}; // Generalized position
        R<N> v{}; // Generalized velocity
    };

    static MechanicalState stepVelocityVerlet(
        const VectorField<N>& acceleration_field,
        const MechanicalState& s,
        Real dt
    ) {
        Real half_dt = dt * Real(0.5);
        R<N> a_t = acceleration_field(s.q);
        R<N> v_half = s.v + a_t * half_dt;
        R<N> q_next = s.q + v_half * dt;
        R<N> a_next = acceleration_field(q_next);
        R<N> v_next = v_half + a_next * half_dt;

        return {s.t + dt, q_next, v_next};
    }
};

} // namespace vork
