#pragma once
#include <vork/math/space.hpp>
#include <vork/math/fields.hpp>
#include <vork/math/ode.hpp>
#include <Eigen/Dense>
#include <functional>
#include <utility>
#include <vector>

namespace vork {

// ============================================================================
// VARIATIONAL CALCULUS AND LAGRANGIAN MECHANICS IN R^N
// ============================================================================
template <std::size_t N>
class LagrangianSystem {
public:
    // Lagrangian L(q, q_dot, t) -> Real scalar
    using LagrangianFunc = std::function<Real(const R<N>& q, const R<N>& q_dot, Real t)>;
    using MatrixN = Eigen::Matrix<double, N, N>;
    using VectorN = Eigen::Matrix<double, N, 1>;

private:
    LagrangianFunc L_;

public:
    explicit LagrangianSystem(LagrangianFunc lagrangian) : L_(std::move(lagrangian)) {}

    Real evaluate(const R<N>& q, const R<N>& q_dot, Real t = Real(0.0)) const {
        return L_(q, q_dot, t);
    }

    // 1. Action functional S[gamma] = integral_{t0}^{t1} L(gamma(t), gamma'(t), t) dt (Simpson quadrature)
    Real actionFunctional(const Trajectory<N>& gamma, Real t0, Real t1, std::size_t steps = 500) const {
        if (steps % 2 != 0) ++steps;
        double h = (t1.value() - t0.value()) / static_cast<double>(steps);

        auto integrand = [&](double t_val) -> double {
            Real t(t_val);
            R<N> q = gamma(R<1>(t));
            R<N> q_dot = gamma.velocity(t);
            return L_(q, q_dot, t).value();
        };

        double sum = integrand(t0.value()) + integrand(t1.value());
        for (std::size_t i = 1; i < steps; ++i) {
            double t = t0.value() + i * h;
            sum += (i % 2 == 0 ? 2.0 : 4.0) * integrand(t);
        }
        return Real(sum * (h / 3.0));
    }

    // 2. Gradient with respect to positions: partial L / partial q_i
    R<N> partialQ(const R<N>& q, const R<N>& q_dot, Real t = Real(0.0), Real h = Real(1e-6)) const {
        R<N> grad;
        for (std::size_t i = 0; i < N; ++i) {
            R<N> qp = q, qm = q;
            qp[i] += h;
            qm[i] -= h;
            grad[i] = (L_(qp, q_dot, t) - L_(qm, q_dot, t)) * (Real(1.0) / (Real(2.0) * h));
        }
        return grad;
    }

    // 3. Canonical conjugate momenta: p_i = partial L / partial q_dot_i
    R<N> conjugateMomentum(const R<N>& q, const R<N>& q_dot, Real t = Real(0.0), Real h = Real(1e-6)) const {
        R<N> p;
        for (std::size_t i = 0; i < N; ++i) {
            R<N> vp = q_dot, vm = q_dot;
            vp[i] += h;
            vm[i] -= h;
            p[i] = (L_(q, vp, t) - L_(q, vm, t)) * (Real(1.0) / (Real(2.0) * h));
        }
        return p;
    }

    // 4. Legendre transform (energy / Hamiltonian): H = p . q_dot - L(q, q_dot, t)
    Real legendreEnergy(const R<N>& q, const R<N>& q_dot, Real t = Real(0.0)) const {
        R<N> p = conjugateMomentum(q, q_dot, t);
        return p.dot(q_dot) - L_(q, q_dot, t);
    }

    // 5. Euler-Lagrange equations: d/dt(partial L / partial q_dot) - partial L / partial q = 0
    //    Solves for generalized accelerations:
    //    q_ddot = W^{-1} * (partial L / partial q - (partial^2 L / partial q_dot partial q)*q_dot
    //                      - partial^2 L / partial q_dot partial t)
    R<N> eulerLagrangeAcceleration(const R<N>& q, const R<N>& q_dot, Real t = Real(0.0), Real h = Real(1e-5)) const {
        MatrixN W;   // Generalized mass matrix: W_ij = partial^2 L / (partial q_dot_i partial q_dot_j)
        MatrixN C;   // Position-velocity coupling: C_ij = partial^2 L / (partial q_dot_i partial q_j)

        for (std::size_t j = 0; j < N; ++j) {
            R<N> vp = q_dot, vm = q_dot;
            vp[j] += h; vm[j] -= h;
            R<N> dp_dv = (conjugateMomentum(q, vp, t, h) - conjugateMomentum(q, vm, t, h)) * (Real(1.0) / (Real(2.0) * h));

            R<N> qp = q, qm = q;
            qp[j] += h; qm[j] -= h;
            R<N> dp_dq = (conjugateMomentum(qp, q_dot, t, h) - conjugateMomentum(qm, q_dot, t, h)) * (Real(1.0) / (Real(2.0) * h));

            for (std::size_t i = 0; i < N; ++i) {
                W(i, j) = dp_dv[i].value();
                C(i, j) = dp_dq[i].value();
            }
        }

        // Explicit time derivative: partial^2 L / (partial q_dot partial t)
        R<N> dp_dt = (conjugateMomentum(q, q_dot, t + h, h) - conjugateMomentum(q, q_dot, t - h, h)) * (Real(1.0) / (Real(2.0) * h));

        R<N> dL_dq = partialQ(q, q_dot, t, h);
        VectorN rhs;
        for (std::size_t i = 0; i < N; ++i) {
            double coriolis_term = 0.0;
            for (std::size_t j = 0; j < N; ++j) coriolis_term += C(i, j) * q_dot[j].value();
            rhs[i] = dL_dq[i].value() - coriolis_term - dp_dt[i].value();
        }

        // Solves W * q_ddot = rhs
        VectorN q_ddot_vec = W.ldlt().solve(rhs);
        R<N> q_ddot;
        for (std::size_t i = 0; i < N; ++i) q_ddot[i] = Real(q_ddot_vec[i]);
        return q_ddot;
    }

    // 6. Integrates the stationary trajectory (which extremizes the action S) using ODESolver<2*N>
    std::vector<ODEState<2 * N>> solveEulerLagrange(
        const R<N>& q0,
        const R<N>& q_dot0,
        Real t0,
        Real t_end,
        double tol = 1e-8
    ) const {
        R<2 * N> state0;
        for (std::size_t i = 0; i < N; ++i) {
            state0[i] = q0[i];
            state0[N + i] = q_dot0[i];
        }

        auto el_flow = [this](const R<2 * N>& s, Real t) -> R<2 * N> {
            R<N> q, q_dot;
            for (std::size_t i = 0; i < N; ++i) {
                q[i] = s[i];
                q_dot[i] = s[N + i];
            }
            R<N> q_ddot = this->eulerLagrangeAcceleration(q, q_dot, t);
            R<2 * N> ds;
            for (std::size_t i = 0; i < N; ++i) {
                ds[i] = q_dot[i];
                ds[N + i] = q_ddot[i];
            }
            return ds;
        };

        return ODESolver<2 * N>::solveRK45(el_flow, state0, t0, t_end, tol);
    }
};

} // namespace vork
