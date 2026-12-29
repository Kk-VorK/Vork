#pragma once
#include <vork/math/tensors.hpp>
#include <vork/math/ode.hpp>
#include <Eigen/Dense>
#include <array>
#include <cmath>
#include <functional>
#include <utility>
#include <vector>

namespace vork {

// ============================================================================
// DIFFERENTIABLE MANIFOLD OF DIMENSION N WITH METRIC g_{mu nu}(x)
// ============================================================================
template <std::size_t N>
class RiemannianManifold {
public:
    using MetricField = std::function<MetricTensor<N>(const R<N>&)>;
    using MatrixN = Eigen::Matrix<double, N, N>;

private:
    MetricField metric_fn_;

    static MatrixN toEigen(const MetricTensor<N>& g) {
        MatrixN M;
        for (std::size_t i = 0; i < N; ++i) {
            for (std::size_t j = 0; j < N; ++j) {
                M(i, j) = g(i, j).value();
            }
        }
        return M;
    }

public:
    explicit RiemannianManifold(MetricField g) : metric_fn_(std::move(g)) {}

    // --- Fundamental predefined metrics ---
    static RiemannianManifold euclidean() {
        return RiemannianManifold([](const R<N>&) {
            return MetricTensor<N>::kroneckerDelta();
        });
    }

    // Minkowski metric (-+++) for flat spacetime of dimension N >= 2
    static RiemannianManifold minkowski() requires (N >= 2) {
        return RiemannianManifold([](const R<N>&) {
            MetricTensor<N> eta = MetricTensor<N>::kroneckerDelta();
            eta(0, 0) = Real(-1.0);
            return eta;
        });
    }

    // 1. Evaluates the covariant metric tensor g_{mu nu}(x)
    MetricTensor<N> metric(const R<N>& x) const {
        return metric_fn_(x);
    }

    // 2. Computes the inverse contravariant metric tensor g^{mu nu}(x)
    MetricTensor<N> inverseMetric(const R<N>& x) const {
        MatrixN G_inv = toEigen(metric(x)).inverse();
        MetricTensor<N> res;
        for (std::size_t i = 0; i < N; ++i) {
            for (std::size_t j = 0; j < N; ++j) {
                res(i, j) = Real(G_inv(i, j));
            }
        }
        return res;
    }

    // 3. Position-dependent inner product: <u, v>_x = g_{mu nu}(x) u^mu v^nu
    Real innerProduct(const R<N>& x, const R<N>& u, const R<N>& v) const {
        MetricTensor<N> g = metric(x);
        Real sum{0.0};
        for (std::size_t mu = 0; mu < N; ++mu) {
            for (std::size_t nu = 0; nu < N; ++nu) {
                sum += g(mu, nu) * u[mu] * v[nu];
            }
        }
        return sum;
    }

    // Local volume element: sqrt(|det(g_{mu nu})|)
    Real volumeElement(const R<N>& x) const {
        double det = toEigen(metric(x)).determinant();
        return Real(std::sqrt(std::abs(det)));
    }

    // 4. Partial derivative of the metric: partial_sigma g_{mu nu}(x) (central differences)
    MetricTensor<N> metricPartial(const R<N>& x, std::size_t sigma, Real h = Real(1e-6)) const {
        R<N> x_plus = x;
        R<N> x_minus = x;
        x_plus[sigma] += h;
        x_minus[sigma] -= h;
        return (metric(x_plus) - metric(x_minus)) * (Real(1.0) / (Real(2.0) * h));
    }

    // 5. Christoffel symbols of the second kind:
    //    Gamma^lambda_{mu nu} = 1/2 * g^{lambda sigma} * (partial_mu g_{sigma nu} + partial_nu g_{sigma mu} - partial_sigma g_{mu nu})
    ConnectionSymbols<N> christoffel(const R<N>& x, Real h = Real(1e-6)) const {
        MetricTensor<N> g_inv = inverseMetric(x);
        std::array<MetricTensor<N>, N> dg;
        for (std::size_t sigma = 0; sigma < N; ++sigma) {
            dg[sigma] = metricPartial(x, sigma, h);
        }

        ConnectionSymbols<N> Gamma;
        for (std::size_t lambda = 0; lambda < N; ++lambda) {
            for (std::size_t mu = 0; mu < N; ++mu) {
                for (std::size_t nu = 0; nu < N; ++nu) {
                    Real sum{0.0};
                    for (std::size_t sigma = 0; sigma < N; ++sigma) {
                        Real term = dg[mu](sigma, nu) + dg[nu](sigma, mu) - dg[sigma](mu, nu);
                        sum += g_inv(lambda, sigma) * term;
                    }
                    Gamma(lambda, mu, nu) = sum * Real(0.5);
                }
            }
        }
        return Gamma;
    }

    // 6. Riemann curvature tensor R^rho_{sigma mu nu}:
    //    R^rho_{sigma mu nu} = partial_mu Gamma^rho_{nu sigma} - partial_nu Gamma^rho_{mu sigma}
    //                          + Gamma^rho_{mu lambda} Gamma^lambda_{nu sigma}
    //                          - Gamma^rho_{nu lambda} Gamma^lambda_{mu sigma}
    RiemannTensor<N> riemannTensor(const R<N>& x, Real h = Real(1e-5)) const {
        ConnectionSymbols<N> G = christoffel(x, h);
        std::array<ConnectionSymbols<N>, N> dG;

        for (std::size_t mu = 0; mu < N; ++mu) {
            R<N> xp = x, xm = x;
            xp[mu] += h;
            xm[mu] -= h;
            dG[mu] = (christoffel(xp, h) - christoffel(xm, h)) * (Real(1.0) / (Real(2.0) * h));
        }

        RiemannTensor<N> Riem;
        for (std::size_t rho = 0; rho < N; ++rho) {
            for (std::size_t sigma = 0; sigma < N; ++sigma) {
                for (std::size_t mu = 0; mu < N; ++mu) {
                    for (std::size_t nu = 0; nu < N; ++nu) {
                        Real val = dG[mu](rho, nu, sigma) - dG[nu](rho, mu, sigma);
                        for (std::size_t lambda = 0; lambda < N; ++lambda) {
                            val += G(rho, mu, lambda) * G(lambda, nu, sigma)
                                 - G(rho, nu, lambda) * G(lambda, mu, sigma);
                        }
                        Riem(rho, sigma, mu, nu) = val;
                    }
                }
            }
        }
        return Riem;
    }

    // 7. Ricci tensor R_{mu nu} = R^lambda_{mu lambda nu} and scalar curvature R = g^{mu nu} R_{mu nu}
    MetricTensor<N> ricciTensor(const R<N>& x, Real h = Real(1e-5)) const {
        RiemannTensor<N> Riem = riemannTensor(x, h);
        MetricTensor<N> Ric;
        for (std::size_t mu = 0; mu < N; ++mu) {
            for (std::size_t nu = 0; nu < N; ++nu) {
                Real sum{0.0};
                for (std::size_t lambda = 0; lambda < N; ++lambda) {
                    sum += Riem(lambda, mu, lambda, nu);
                }
                Ric(mu, nu) = sum;
            }
        }
        return Ric;
    }

    Real ricciScalar(const R<N>& x, Real h = Real(1e-5)) const {
        MetricTensor<N> g_inv = inverseMetric(x);
        MetricTensor<N> Ric = ricciTensor(x, h);
        Real scalar{0.0};
        for (std::size_t mu = 0; mu < N; ++mu) {
            for (std::size_t nu = 0; nu < N; ++nu) {
                scalar += g_inv(mu, nu) * Ric(mu, nu);
            }
        }
        return scalar;
    }

    // 8. Geodesic equation: d^2 x^lambda/d tau^2 + Gamma^lambda_{mu nu} (dx^mu/d tau)(dx^nu/d tau) = 0
    //    Reduced to a first-order ODE system in R^(2N) and integrated with ODESolver
    std::vector<ODEState<2 * N>> geodesic(
        const R<N>& initial_pos,
        const R<N>& initial_vel,
        Real tau_end,
        double tol = 1e-8
    ) const {
        R<2 * N> state0;
        for (std::size_t i = 0; i < N; ++i) {
            state0[i] = initial_pos[i];
            state0[N + i] = initial_vel[i];
        }

        auto geodesic_flow = [this](const R<2 * N>& s, Real) -> R<2 * N> {
            R<N> pos, vel;
            for (std::size_t i = 0; i < N; ++i) {
                pos[i] = s[i];
                vel[i] = s[N + i];
            }

            ConnectionSymbols<N> Gamma = this->christoffel(pos);
            R<2 * N> ds;
            for (std::size_t lambda = 0; lambda < N; ++lambda) {
                ds[lambda] = vel[lambda]; // dx^lambda / d tau = v^lambda

                Real accel{0.0};
                for (std::size_t mu = 0; mu < N; ++mu) {
                    for (std::size_t nu = 0; nu < N; ++nu) {
                        accel -= Gamma(lambda, mu, nu) * vel[mu] * vel[nu];
                    }
                }
                ds[N + lambda] = accel;   // dv^lambda / d tau = -Gamma^lambda_{mu nu} v^mu v^nu
            }
            return ds;
        };

        return ODESolver<2 * N>::solveRK45(geodesic_flow, state0, Real(0.0), tau_end, tol);
    }
};

} // namespace vork
