#pragma once
#include "space.hpp"
#include "fields.hpp"
#include <Eigen/Dense>
#include <Eigen/Eigenvalues>
#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <functional>
#include <numbers>
#include <numeric>
#include <random>
#include <stdexcept>
#include <vector>

namespace vork {

// ============================================================================
// 1. ESTADISTICA DESCRIPTIVA Y MOMENTOS EN R^N
// ============================================================================
class Statistics {
public:
    static Real mean(const std::vector<Real>& samples) {
        if (samples.empty()) throw std::invalid_argument("Muestra vacia en Statistics::mean");
        double sum = 0.0;
        for (const auto& s : samples) sum += s.value();
        return Real(sum / static_cast<double>(samples.size()));
    }

    static Real variance(const std::vector<Real>& samples, bool sample_correction = true) {
        if (samples.size() < 2) return Real(0.0);
        double m = mean(samples).value();
        double sq_diff = 0.0;
        for (const auto& s : samples) {
            double d = s.value() - m;
            sq_diff += d * d;
        }
        double denom = static_cast<double>(sample_correction ? samples.size() - 1 : samples.size());
        return Real(sq_diff / denom);
    }

    static Real stdDev(const std::vector<Real>& samples, bool sample_correction = true) {
        return Real(std::sqrt(variance(samples, sample_correction).value()));
    }

    // Centroide y matriz de covarianza de una nube de puntos en R^N
    template <std::size_t N>
    static R<N> meanVector(const std::vector<R<N>>& points) {
        if (points.empty()) throw std::invalid_argument("Muestra vacia en meanVector");
        R<N> acc{};
        for (const auto& p : points) acc = acc + p;
        return acc * Real(1.0 / static_cast<double>(points.size()));
    }

    template <std::size_t N>
    static Eigen::Matrix<double, N, N> covarianceMatrix(const std::vector<R<N>>& points) {
        Eigen::Matrix<double, N, N> cov = Eigen::Matrix<double, N, N>::Zero();
        if (points.size() < 2) return cov;

        R<N> mu = meanVector(points);
        for (const auto& p : points) {
            R<N> diff = p - mu;
            for (std::size_t i = 0; i < N; ++i) {
                for (std::size_t j = 0; j < N; ++j) {
                    cov(i, j) += diff[i].value() * diff[j].value();
                }
            }
        }
        return cov / static_cast<double>(points.size() - 1);
    }
};

// ============================================================================
// 2. DISTRIBUCIONES DE PROBABILIDAD CONTINUAS Y DISCRETAS
// ============================================================================
class NormalDistribution {
private:
    Real mu_{0.0};
    Real sigma_{1.0};

public:
    NormalDistribution(Real mean = Real(0.0), Real std_dev = Real(1.0))
        : mu_(mean), sigma_(std_dev) {
        if (sigma_.value() <= 0.0) throw std::invalid_argument("Desviacion estandar debe ser > 0");
    }

    Real pdf(Real x) const {
        double z = (x.value() - mu_.value()) / sigma_.value();
        double norm = 1.0 / (sigma_.value() * std::sqrt(2.0 * std::numbers::pi));
        return Real(norm * std::exp(-0.5 * z * z));
    }

    Real cdf(Real x) const {
        double z = (x.value() - mu_.value()) / (sigma_.value() * std::sqrt(2.0));
        return Real(0.5 * (1.0 + std::erf(z)));
    }

    Real sample(std::mt19937& gen) const {
        std::normal_distribution<double> dist(mu_.value(), sigma_.value());
        return Real(dist(gen));
    }
};

class DiscreteDistribution {
private:
    std::vector<double> probs_;

public:
    explicit DiscreteDistribution(const std::vector<double>& weights) {
        if (weights.empty()) throw std::invalid_argument("Pesos vacios en DiscreteDistribution");
        double total = std::accumulate(weights.begin(), weights.end(), 0.0);
        if (total <= 0.0) throw std::invalid_argument("La suma de pesos debe ser positiva");
        probs_.reserve(weights.size());
        for (double w : weights) {
            if (w < 0.0) throw std::invalid_argument("Probabilidades no pueden ser negativas");
            probs_.push_back(w / total);
        }
    }

    // Entropia de Shannon: H(X) = -sum p_i ln(p_i) (clave para fisica estadistica y cuantica)
    Real shannonEntropy() const {
        double h = 0.0;
        for (double p : probs_) {
            if (p > 1e-15) h -= p * std::log(p);
        }
        return Real(h);
    }

    std::size_t sample(std::mt19937& gen) const {
        std::discrete_distribution<std::size_t> dist(probs_.begin(), probs_.end());
        return dist(gen);
    }

    const std::vector<double>& probabilities() const { return probs_; }
};

// ============================================================================
// 3. INTEGRACION DE MONTE CARLO MULTIDIMENSIONAL EN [a, b]^N
// ============================================================================
template <std::size_t N>
class MonteCarloIntegrator {
public:
    struct Result {
        Real estimate;      // Valor estimado de la integral
        Real std_error;     // Error estandar estimado sigma / sqrt(M)
    };

    static Result integrate(
        const ScalarField<N>& f,
        const R<N>& lower_bounds,
        const R<N>& upper_bounds,
        std::size_t num_samples = 10000,
        unsigned int seed = 42
    ) {
        if (num_samples == 0) throw std::invalid_argument("Numero de muestras debe ser > 0");

        double volume = 1.0;
        std::array<std::uniform_real_distribution<double>, N> dists;
        for (std::size_t d = 0; d < N; ++d) {
            double a = lower_bounds[d].value();
            double b = upper_bounds[d].value();
            if (b < a) throw std::invalid_argument("Limite superior menor que inferior en Monte Carlo");
            volume *= (b - a);
            dists[d] = std::uniform_real_distribution<double>(a, b);
        }

        std::mt19937 gen(seed);
        double sum = 0.0;
        double sum_sq = 0.0;

        for (std::size_t i = 0; i < num_samples; ++i) {
            R<N> pt;
            for (std::size_t d = 0; d < N; ++d) pt[d] = Real(dists[d](gen));
            double val = f(pt)[0].value();
            sum += val;
            sum_sq += val * val;
        }

        double n_d = static_cast<double>(num_samples);
        double mean_val = sum / n_d;
        double variance = std::max(0.0, (sum_sq / n_d) - (mean_val * mean_val));
        double std_err = volume * std::sqrt(variance / n_d);

        return {Real(volume * mean_val), Real(std_err)};
    }
};

// ============================================================================
// 4. PROCESOS ESTOCASTICOS Y EDOs ESTOCASTICAS (Euler-Maruyama):
//    dX_t = drift(X_t, t) dt + diffusion(X_t, t) dW_t
// ============================================================================
template <std::size_t N>
struct StochasticState {
    Real t{0.0};
    R<N> x{};
};

template <std::size_t N>
class StochasticSolver {
public:
    using DriftField = std::function<R<N>(const R<N>&, Real)>;
    using DiffusionField = std::function<R<N>(const R<N>&, Real)>; // Difusion diagonal por componente

    // Genera una trayectoria del proceso de Wiener estandar W_t en R^N
    static std::vector<StochasticState<N>> wienerProcess(
        Real t0,
        Real t_end,
        Real dt,
        unsigned int seed = 42
    ) {
        std::mt19937 gen(seed);
        std::normal_distribution<double> normal(0.0, 1.0);
        double sqrt_dt = std::sqrt(dt.value());

        std::vector<StochasticState<N>> path;
        StochasticState<N> curr{t0, R<N>{}};
        path.push_back(curr);

        while (curr.t.value() < t_end.value() - 1e-12) {
            R<N> dW;
            for (std::size_t d = 0; d < N; ++d) dW[d] = Real(sqrt_dt * normal(gen));
            curr.t += dt;
            curr.x = curr.x + dW;
            path.push_back(curr);
        }
        return path;
    }

    // Resuelve la SDE: dX_t = mu(X_t, t) dt + sigma(X_t, t) * dW_t mediante Euler-Maruyama
    static std::vector<StochasticState<N>> solveEulerMaruyama(
        const DriftField& drift,
        const DiffusionField& diffusion,
        const R<N>& x0,
        Real t0,
        Real t_end,
        Real dt,
        unsigned int seed = 42
    ) {
        std::mt19937 gen(seed);
        std::normal_distribution<double> normal(0.0, 1.0);
        double sqrt_dt = std::sqrt(dt.value());

        std::vector<StochasticState<N>> path;
        StochasticState<N> curr{t0, x0};
        path.push_back(curr);

        while (curr.t.value() < t_end.value() - 1e-12) {
            R<N> mu = drift(curr.x, curr.t);
            R<N> sigma = diffusion(curr.x, curr.t);

            R<N> dx;
            for (std::size_t d = 0; d < N; ++d) {
                double dW = sqrt_dt * normal(gen);
                dx[d] = mu[d] * dt + sigma[d] * Real(dW);
            }

            curr.t += dt;
            curr.x = curr.x + dx;
            path.push_back(curr);
        }
        return path;
    }
};

// ============================================================================
// 5. CADENAS DE MARKOV FINITAS EN R^N
// ============================================================================
template <std::size_t N>
class MarkovChain {
public:
    using MatrixN = Eigen::Matrix<double, N, N>;

private:
    MatrixN P_; // Matriz de transicion estocastica por filas: sum_j P_{ij} = 1

public:
    explicit MarkovChain(const MatrixN& transition_matrix) : P_(transition_matrix) {
        for (std::size_t i = 0; i < N; ++i) {
            double row_sum = 0.0;
            for (std::size_t j = 0; j < N; ++j) {
                if (P_(i, j) < -1e-12) throw std::invalid_argument("Probabilidades negativas en MarkovChain");
                row_sum += P_(i, j);
            }
            if (std::abs(row_sum - 1.0) > 1e-6) {
                throw std::invalid_argument("Cada fila de la matriz de Markov debe sumar 1.0");
            }
        }
    }

    // Evoluciona un vector de distribucion de probabilidad pi_{t+k} = pi_t * P^k
    R<N> evolve(const R<N>& initial_dist, std::size_t steps = 1) const {
        Eigen::Matrix<double, 1, N> pi;
        for (std::size_t i = 0; i < N; ++i) pi[i] = initial_dist[i].value();

        for (std::size_t s = 0; s < steps; ++s) pi = pi * P_;

        R<N> res;
        for (std::size_t i = 0; i < N; ++i) res[i] = Real(pi[i]);
        return res;
    }

    // Calcula la distribucion estacionaria pi tal que pi * P = pi (autovector izquierdo de lambda = 1)
    R<N> stationaryDistribution() const {
        Eigen::EigenSolver<MatrixN> solver(P_.transpose());
        auto evals = solver.eigenvalues();
        auto evecs = solver.eigenvectors();

        std::size_t best_idx = 0;
        double min_diff = std::abs(evals[0] - std::complex<double>(1.0, 0.0));
        for (std::size_t i = 1; i < N; ++i) {
            double diff = std::abs(evals[i] - std::complex<double>(1.0, 0.0));
            if (diff < min_diff) {
                min_diff = diff;
                best_idx = i;
            }
        }

        R<N> pi;
        double sum = 0.0;
        for (std::size_t i = 0; i < N; ++i) {
            double val = std::abs(evecs(i, best_idx).real());
            pi[i] = Real(val);
            sum += val;
        }
        return pi * Real(1.0 / sum);
    }
};

} // namespace vork
