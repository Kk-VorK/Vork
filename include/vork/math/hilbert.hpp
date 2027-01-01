#pragma once
#include <vork/math/complex.hpp>
#include "time.hpp"
#include <array>
#include <cmath>
#include <functional>
#include <numbers>
#include <stdexcept>
#include <utility>
#include <vector>

namespace vork {

// ============================================================================
// 1. FINITE HILBERT STRUCTURE (H = C^N with Hermitian Inner Product)
// ============================================================================
template <std::size_t N>
struct Hilbert {
    // Sesquilinear inner product: <u, v> = sum( conj(u_i) * v_i )
    static constexpr Complex innerProduct(const C<N>& u, const C<N>& v) {
        Complex sum{0.0, 0.0};
        for (std::size_t i = 0; i < N; ++i) {
            sum += u[i].conjugate() * v[i];
        }
        return sum;
    }

    // Norm induced by the inner product: ||u|| = sqrt(<u, u>)
    static Real norm(const C<N>& u) {
        return Real(std::sqrt(innerProduct(u, u).re().value()));
    }

    // Induced metric / distance: d(u, v) = ||u - v||
    static Real distance(const C<N>& u, const C<N>& v) {
        return norm(u - v);
    }

    // Normalization in H
    static C<N> normalize(const C<N>& u) {
        Real n = norm(u);
        if (n.approxEqual(0.0)) throw std::domain_error("Cannot normalize the zero vector in H");
        return u * (Complex(1.0) / Complex(n));
    }

    // Orthogonality check: <u, v> ~= 0
    static bool areOrthogonal(const C<N>& u, const C<N>& v, double tol = 1e-10) {
        return innerProduct(u, v).modulus().value() <= tol;
    }

    // Orthogonal projection of v onto u: proj_u(v) = (<u, v> / <u, u>) * u
    static C<N> project(const C<N>& v, const C<N>& onto_u) {
        Complex denom = innerProduct(onto_u, onto_u);
        if (denom.modulus().approxEqual(0.0)) {
            throw std::domain_error("Projection onto the zero vector is undefined");
        }
        Complex coeff = innerProduct(onto_u, v) / denom;
        return onto_u * coeff;
    }

    // Gram-Schmidt orthonormalization process
    static std::vector<C<N>> gramSchmidt(const std::vector<C<N>>& basis, double tol = 1e-10) {
        std::vector<C<N>> orthonormal;
        for (const auto& v : basis) {
            C<N> u = v;
            for (const auto& e : orthonormal) {
                // Since 'e' is already unit length, proj_e(u) = <e, u> * e
                u = u - (e * innerProduct(e, u));
            }
            if (norm(u).value() > tol) {
                orthonormal.push_back(normalize(u));
            }
        }
        return orthonormal;
    }
};

// ============================================================================
// 2. LINEAR OPERATOR BETWEEN HILBERT SPACES (T: C^M -> C^N)
// ============================================================================
template <std::size_t M, std::size_t N = M>
class LinearOperator {
public:
    using MatrixMN = std::array<std::array<Complex, M>, N>;

private:
    MatrixMN mat_{};

public:
    constexpr LinearOperator() = default;
    constexpr explicit LinearOperator(const MatrixMN& m) : mat_(m) {}

    constexpr Complex& operator()(std::size_t row, std::size_t col) { return mat_[row][col]; }
    constexpr const Complex& operator()(std::size_t row, std::size_t col) const { return mat_[row][col]; }

    // Identity operator (only for endomorphisms M == N)
    static constexpr LinearOperator identity() requires (M == N) {
        LinearOperator id;
        for (std::size_t i = 0; i < N; ++i) id(i, i) = Complex(1.0);
        return id;
    }

    // Operator application: T(v)
    constexpr C<N> operator()(const C<M>& v) const {
        C<N> res;
        for (std::size_t i = 0; i < N; ++i) {
            Complex sum{0.0, 0.0};
            for (std::size_t j = 0; j < M; ++j) {
                sum += mat_[i][j] * v[j];
            }
            res[i] = sum;
        }
        return res;
    }

    // Adjoint operator (dagger / conjugate transpose T^dagger: C^N -> C^M)
    constexpr LinearOperator<N, M> adjoint() const {
        LinearOperator<N, M> adj;
        for (std::size_t i = 0; i < N; ++i) {
            for (std::size_t j = 0; j < M; ++j) {
                adj(j, i) = mat_[i][j].conjugate();
            }
        }
        return adj;
    }

    // Operator composition: (T1 * T2)(v) = T1(T2(v))
    template <std::size_t K>
    constexpr LinearOperator<K, N> operator*(const LinearOperator<K, M>& rhs) const {
        LinearOperator<K, N> res;
        for (std::size_t i = 0; i < N; ++i) {
            for (std::size_t k = 0; k < K; ++k) {
                Complex sum{0.0, 0.0};
                for (std::size_t j = 0; j < M; ++j) {
                    sum += mat_[i][j] * rhs(j, k);
                }
                res(i, k) = sum;
            }
        }
        return res;
    }

    // Operator trace: Tr(T) = sum(T_ii)
    constexpr Complex trace() const requires (M == N) {
        Complex tr{0.0, 0.0};
        for (std::size_t i = 0; i < N; ++i) tr += mat_[i][i];
        return tr;
    }
};

// ============================================================================
// 3. SPACE OF SQUARE-INTEGRABLE FUNCTIONS L^2([a, b])
// ============================================================================
class L2Function {
public:
    using Func = std::function<Complex(Real)>;

private:
    Func f_;
    Real a_;
    Real b_;

public:
    L2Function(Func f, Real a, Real b) : f_(std::move(f)), a_(a), b_(b) {
        if (b_.value() <= a_.value()) throw std::invalid_argument("Invalid interval [a, b] in L2");
    }

    Complex operator()(Real x) const { return f_(x); }

    // Inner product on L^2([a,b]) via composite Simpson's rule: integral conj(f(x))*g(x) dx
    Complex innerProduct(const L2Function& g, std::size_t steps = 1000) const {
        if (!a_.approxEqual(g.a_) || !b_.approxEqual(g.b_)) {
            throw std::domain_error("Functions must belong to the same domain L^2([a, b])");
        }
        if (steps % 2 != 0) ++steps;
        double h = (b_.value() - a_.value()) / static_cast<double>(steps);

        auto integrand = [&](double x) {
            return f_(Real(x)).conjugate().value() * g(Real(x)).value();
        };

        std::complex<double> sum = integrand(a_.value()) + integrand(b_.value());
        for (std::size_t i = 1; i < steps; ++i) {
            double x = a_.value() + i * h;
            sum += (i % 2 == 0 ? 2.0 : 4.0) * integrand(x);
        }
        return Complex(sum * (h / 3.0));
    }

    Real norm(std::size_t steps = 1000) const {
        return Real(std::sqrt(innerProduct(*this, steps).re().value()));
    }
};

// ============================================================================
// 4. FOURIER SERIES ON L^2([a, b]) USING AN ORTHONORMAL BASIS AND TAU PHASE
// ============================================================================
class FourierSeries {
public:
    struct Harmonic {
        int n;                  // Harmonic index (-N ... +N)
        Complex coefficient;    // Complex coefficient c_n = <e_n, f>
    };

private:
    Real a_;
    Real b_;
    Real period_;
    std::vector<Harmonic> harmonics_;

    // Maps a position x in [a, b] to its cyclic phase tau(x) in [0, 2*pi)
    static Tau phaseAt(Real x, Real a, Real period) {
        double ratio = (x.value() - a.value()) / period.value();
        return Tau(Real(2.0 * std::numbers::pi * ratio));
    }

public:
    // Builds the orthonormal basis e_n(x) = (1 / sqrt(L)) * e^(i * n * tau(x)) on L^2([a, b])
    static L2Function basisElement(int n, Real a, Real b) {
        Real L = b - a;
        double norm_factor = 1.0 / std::sqrt(L.value());

        return L2Function([n, a, L, norm_factor](Real x) -> Complex {
            Tau tau = phaseAt(x, a, L);
            double angle = static_cast<double>(n) * tau.value().value();
            return Complex(norm_factor * std::cos(angle), norm_factor * std::sin(angle));
        }, a, b);
    }

    // Projects a function f in L^2([a, b]) onto the harmonics n in [-max_order, +max_order]
    static FourierSeries analyze(const L2Function& f, Real a, Real b, int max_order, std::size_t integration_steps = 1000) {
        FourierSeries series;
        series.a_ = a;
        series.b_ = b;
        series.period_ = b - a;

        for (int n = -max_order; n <= max_order; ++n) {
            L2Function e_n = basisElement(n, a, b);
            // Fourier coefficient as a Hilbert inner product: c_n = <e_n, f>
            Complex c_n = e_n.innerProduct(f, integration_steps);
            series.harmonics_.push_back({n, c_n});
        }
        return series;
    }

    // Reconstructs the approximation f_N(x) = sum c_n * e_n(x) at a point x
    Complex evaluate(Real x) const {
        Complex sum{0.0, 0.0};
        double norm_factor = 1.0 / std::sqrt(period_.value());
        Tau tau = phaseAt(x, a_, period_);

        for (const auto& h : harmonics_) {
            double angle = static_cast<double>(h.n) * tau.value().value();
            Complex e_nx(norm_factor * std::cos(angle), norm_factor * std::sin(angle));
            sum += h.coefficient * e_nx;
        }
        return sum;
    }

    // Converts the reconstructed series back into an L2Function element
    L2Function toL2Function() const {
        return L2Function([this](Real x) { return this->evaluate(x); }, a_, b_);
    }

    // Spectral energy according to Parseval's identity: sum |c_n|^2 ~= ||f||^2
    Real parsevalEnergy() const {
        double energy = 0.0;
        for (const auto& h : harmonics_) {
            energy += h.coefficient.modulusSq().value();
        }
        return Real(energy);
    }

    const std::vector<Harmonic>& harmonics() const { return harmonics_; }
};

// ============================================================================
// 5. DISCRETE FOURIER TRANSFORM (DFT) AS A UNITARY OPERATOR ON C^N
// ============================================================================
template <std::size_t N>
struct DiscreteFourier {
    static_assert(N > 0, "The dimension N of the DFT must be greater than 0");

    // Builds the unitary DFT operator: F_jk = (1 / sqrt(N)) * exp(-i * 2*pi * j * k / N)
    static LinearOperator<N, N> forwardOperator() {
        LinearOperator<N, N> F;
        const double inv_sqrt_n = 1.0 / std::sqrt(static_cast<double>(N));
        const double base_angle = -2.0 * std::numbers::pi / static_cast<double>(N);

        for (std::size_t j = 0; j < N; ++j) {
            for (std::size_t k = 0; k < N; ++k) {
                Tau phase(Real(base_angle * static_cast<double>(j * k)));
                F(j, k) = Complex(inv_sqrt_n * phase.cos().value(), inv_sqrt_n * phase.sin().value());
            }
        }
        return F;
    }

    // Builds the inverse transform (IDFT): since F is unitary, F^-1 = F^dagger
    static LinearOperator<N, N> inverseOperator() {
        return forwardOperator().adjoint();
    }

    // Functional shortcuts to transform vectors directly: X = F(x)
    static C<N> transform(const C<N>& signal) {
        return forwardOperator()(signal);
    }

    static C<N> inverseTransform(const C<N>& spectrum) {
        return inverseOperator()(spectrum);
    }
};

} // namespace vork
