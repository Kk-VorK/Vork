#pragma once
#include <Eigen/Dense>
#include <Eigen/Eigenvalues>
#include <cmath>
#include <complex>
#include <cstddef>
#include <format>
#include <optional>
#include <string>
#include <vector>

#include <vork/math/fields.hpp>

namespace vork {

// Topological classification of critical points and singularities
enum class CriticalPointType {
    Sink,           // Sink / Stable node: Re(lambda) < 0 for all lambda
    Source,         // Source / Unstable node: Re(lambda) > 0 for all lambda
    Saddle,         // Saddle point: Re(lambda) with opposite signs
    StableFocus,    // Focus / Stable spiral: complex with Re(lambda) < 0
    UnstableFocus,  // Focus / Unstable spiral: complex with Re(lambda) > 0
    Center,         // Center / Closed orbit: pure imaginary Re(lambda) ~ 0
    Degenerate,     // Degenerate / Non-hyperbolic: some lambda ~ 0
    Singularity     // Pole or discontinuity: ||F(x)|| -> inf or NaN
};

inline std::string toString(CriticalPointType type) {
    switch (type) {
        case CriticalPointType::Sink:          return "Sink (Stable Node)";
        case CriticalPointType::Source:        return "Source (Unstable Node)";
        case CriticalPointType::Saddle:        return "Saddle Point (Unstable)";
        case CriticalPointType::StableFocus:   return "Stable Spiral Focus";
        case CriticalPointType::UnstableFocus: return "Unstable Spiral Focus";
        case CriticalPointType::Center:        return "Center (Closed Orbit)";
        case CriticalPointType::Degenerate:    return "Degenerate Point (det(J)=0)";
        case CriticalPointType::Singularity:   return "SINGULARITY / Physical Pole";
    }
    return "Unknown";
}

template <std::size_t N>
struct CriticalPoint {
    R<N> position;
    CriticalPointType type;
    std::vector<std::complex<double>> eigenvalues;

    std::string summary() const {
        return std::format("{} -> {}", position.toString(), toString(type));
    }
};

// ============================================================================
// LAYER 3: VECTOR FIELD ANALYZER IN R^N (Eigen-powered engine)
// ============================================================================
template <std::size_t N>
class FieldAnalyzer {
public:
    using MatrixN = Eigen::Matrix<double, N, N>;
    using VectorN = Eigen::Matrix<double, N, 1>;

    // 1. Computes the Jacobian matrix J_ij = dF_i / dx_j at a point x
    static MatrixN jacobian(const VectorField<N>& field, const R<N>& x, Real h = Real(1e-6)) {
        MatrixN J;
        for (std::size_t j = 0; j < N; ++j) {
            R<N> dF_dxj = field.partial(x, j, h);
            for (std::size_t i = 0; i < N; ++i) {
                J(i, j) = dF_dxj[i].value();
            }
        }
        return J;
    }

    // 2. Classifies a given point (detecting singularities or analyzing eigenvalues)
    static CriticalPoint<N> classify(const VectorField<N>& field, const R<N>& x, double tol = 1e-6) {
        CriticalPoint<N> cp;
        cp.position = x;

        // Checks if the field diverges or is undefined (Singularity)
        R<N> val = field(x);
        double mag = val.norm().value();
        if (std::isnan(mag) || std::isinf(mag) || mag > 1e8) {
            cp.type = CriticalPointType::Singularity;
            return cp;
        }

        MatrixN J = jacobian(field, x);
        if (!J.allFinite() || J.norm() > 1e8) {
            cp.type = CriticalPointType::Singularity;
            return cp;
        }

        // Computes complex eigenvalues using Eigen
        Eigen::EigenSolver<MatrixN> solver(J, false);
        auto evals = solver.eigenvalues();

        bool has_pos_real = false;
        bool has_neg_real = false;
        bool has_zero_real = false;
        bool has_imag = false;

        for (std::size_t i = 0; i < N; ++i) {
            std::complex<double> lambda = evals[i];
            cp.eigenvalues.push_back(lambda);

            double re = lambda.real();
            double im = std::abs(lambda.imag());

            if (im > tol) has_imag = true;
            if (re > tol) has_pos_real = true;
            else if (re < -tol) has_neg_real = true;
            else has_zero_real = true;
        }

        // Topological classification logic
        if (has_pos_real && has_neg_real) {
            cp.type = CriticalPointType::Saddle;
        } else if (has_zero_real && has_imag && !has_pos_real && !has_neg_real) {
            cp.type = CriticalPointType::Center;
        } else if (has_zero_real) {
            cp.type = CriticalPointType::Degenerate;
        } else if (has_neg_real && !has_pos_real) {
            cp.type = has_imag ? CriticalPointType::StableFocus : CriticalPointType::Sink;
        } else if (has_pos_real && !has_neg_real) {
            cp.type = has_imag ? CriticalPointType::UnstableFocus : CriticalPointType::Source;
        } else {
            cp.type = CriticalPointType::Degenerate;
        }

        return cp;
    }

    // 3. Searches for a critical point or singularity starting from a seed (Newton-Raphson)
    static std::optional<CriticalPoint<N>> findCriticalPoint(
        const VectorField<N>& field,
        R<N> guess,
        int max_iter = 60,
        double tol = 1e-8
    ) {
        for (int iter = 0; iter < max_iter; ++iter) {
            R<N> f_val = field(guess);
            double norm = f_val.norm().value();

            // If the field blows up near a pole (e.g. 1/r^2), we have located a singularity
            if (std::isnan(norm) || std::isinf(norm) || norm > 1e8) {
                return classify(field, guess, tol);
            }

            // Convergence: F(x) ~ 0
            if (norm < tol) {
                return classify(field, guess, 1e-5);
            }

            MatrixN J = jacobian(field, guess);
            if (!J.allFinite()) {
                return classify(field, guess, tol);
            }

            VectorN F_vec;
            for (std::size_t i = 0; i < N; ++i) F_vec[i] = f_val[i].value();

            // Solves J * delta = -F (numerically more stable than inverting J)
            VectorN delta = J.colPivHouseholderQr().solve(-F_vec);
            if (!delta.allFinite()) return std::nullopt;

            for (std::size_t i = 0; i < N; ++i) {
                guess[i] += Real(delta[i]);
            }
        }
        return std::nullopt;
    }
};

} // namespace vork
