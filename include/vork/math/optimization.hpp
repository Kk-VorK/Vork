#pragma once
#include <vork/math/fields.hpp>
#include <Eigen/Dense>
#include <Eigen/Eigenvalues>
#include <cmath>
#include <format>
#include <optional>
#include <string>

namespace vork {

enum class ExtremumType {
    LocalMinimum,   // Positive definite Hessian: all eigenvalues lambda > 0
    LocalMaximum,   // Negative definite Hessian: all eigenvalues lambda < 0
    SaddlePoint,    // Indefinite Hessian: positive and negative eigenvalues
    Degenerate      // Semidefinite / singular Hessian: some lambda ~= 0
};

inline std::string toString(ExtremumType type) {
    switch (type) {
        case ExtremumType::LocalMinimum: return "Local Minimum (Positive Definite Hessian)";
        case ExtremumType::LocalMaximum: return "Local Maximum (Negative Definite Hessian)";
        case ExtremumType::SaddlePoint:  return "Saddle Point (Indefinite Hessian)";
        case ExtremumType::Degenerate:   return "Degenerate Stationary Point (det(H)=0)";
    }
    return "Unknown";
}

template <std::size_t N>
struct OptimizationResult {
    R<N> point;
    Real value;
    ExtremumType type;
    int iterations;

    std::string summary() const {
        return std::format("{} at {} | f(x) = {} (iterations: {})",
                           toString(type), point.toString(), value.toString(), iterations);
    }
};

// ============================================================================
// OPTIMIZATION AND SECOND-ORDER CALCULUS ENGINE OVER ScalarField<N>
// ============================================================================
template <std::size_t N>
class Optimizer {
public:
    using MatrixN = Eigen::Matrix<double, N, N>;
    using VectorN = Eigen::Matrix<double, N, 1>;

    // 1. Hessian matrix H_ij = d^2 f / (dx_i dx_j)
    static MatrixN hessian(const ScalarField<N>& f, const R<N>& x, Real h = Real(1e-5)) {
        MatrixN H;
        for (std::size_t j = 0; j < N; ++j) {
            R<N> x_plus = x;
            R<N> x_minus = x;
            x_plus[j] += h;
            x_minus[j] -= h;

            R<N> grad_diff = (f.gradient(x_plus, h) - f.gradient(x_minus, h)) * (Real(1.0) / (Real(2.0) * h));
            for (std::size_t i = 0; i < N; ++i) {
                H(i, j) = grad_diff[i].value();
            }
        }
        // Numerical symmetrization to compensate for rounding errors
        return 0.5 * (H + H.transpose());
    }

    // 2. Classifies the nature of a critical point from the Hessian spectrum
    static ExtremumType classifyPoint(const ScalarField<N>& f, const R<N>& x, double tol = 1e-6) {
        MatrixN H = hessian(f, x);
        Eigen::SelfAdjointEigenSolver<MatrixN> solver(H);
        auto evals = solver.eigenvalues();

        bool has_pos = false, has_neg = false, has_zero = false;
        for (std::size_t i = 0; i < N; ++i) {
            if (evals[i] > tol) has_pos = true;
            else if (evals[i] < -tol) has_neg = true;
            else has_zero = true;
        }

        if (has_zero) return ExtremumType::Degenerate;
        if (has_pos && has_neg) return ExtremumType::SaddlePoint;
        if (has_pos) return ExtremumType::LocalMinimum;
        return ExtremumType::LocalMaximum;
    }

    // 3. Gradient descent with backtracking line search (Armijo rule)
    static OptimizationResult<N> gradientDescent(
        const ScalarField<N>& f,
        R<N> x0,
        int max_iter = 1000,
        double tol = 1e-7
    ) {
        R<N> x = x0;
        int iter = 0;

        for (; iter < max_iter; ++iter) {
            R<N> grad = f.gradient(x);
            if (grad.norm().value() < tol) break;

            // Adaptive step search alpha (Armijo)
            double alpha = 1.0;
            double f_curr = f(x)[0].value();
            double grad_norm_sq = grad.dot(grad).value();

            while (alpha > 1e-12) {
                R<N> candidate = x - grad * Real(alpha);
                if (f(candidate)[0].value() <= f_curr - 1e-4 * alpha * grad_norm_sq) {
                    break;
                }
                alpha *= 0.5;
            }
            x = x - grad * Real(alpha);
        }

        return {x, f(x)[0], classifyPoint(f, x), iter};
    }

    // 4. Multidimensional Newton method: solves grad f(x) = 0 using the Hessian
    static std::optional<OptimizationResult<N>> newtonMinimize(
        const ScalarField<N>& f,
        R<N> x0,
        int max_iter = 100,
        double tol = 1e-9
    ) {
        R<N> x = x0;
        int iter = 0;

        for (; iter < max_iter; ++iter) {
            R<N> grad = f.gradient(x);
            if (grad.norm().value() < tol) {
                return OptimizationResult<N>{x, f(x)[0], classifyPoint(f, x), iter};
            }

            MatrixN H = hessian(f, x);
            VectorN g_vec;
            for (std::size_t i = 0; i < N; ++i) g_vec[i] = grad[i].value();

            // Solves H * delta = -grad f
            VectorN delta = H.ldlt().solve(-g_vec);
            if (!delta.allFinite()) return std::nullopt;

            for (std::size_t i = 0; i < N; ++i) {
                x[i] += Real(delta[i]);
            }
        }
        return std::nullopt;
    }
};

} // namespace vork
