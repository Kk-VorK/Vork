#pragma once
#include <vork/math/hilbert.hpp>
#include <Eigen/Dense>
#include <Eigen/Eigenvalues>
#include <algorithm>
#include <complex>
#include <format>
#include <string>
#include <vector>

namespace vork {

// Algebraic classification of operators on Hilbert spaces
enum class OperatorClass {
    SelfAdjoint,    // Hermitian: T = T^dagger (purely real spectrum)
    SkewAdjoint,    // Skew-Hermitian: T = -T^dagger (purely imaginary spectrum)
    Unitary,        // Unitary: T^dagger * T = I (eigenvalues on the unit circle |lambda| = 1)
    Normal,         // Normal: [T, T^dagger] = 0 (orthogonally diagonalizable)
    Projection,     // Orthogonal projection: T^2 = T and T = T^dagger
    General         // Generic linear operator
};

inline std::string toString(OperatorClass op_class) {
    switch (op_class) {
        case OperatorClass::SelfAdjoint: return "Self-Adjoint Operator (Hermitian)";
        case OperatorClass::SkewAdjoint: return "Skew-Adjoint Operator";
        case OperatorClass::Unitary:     return "Unitary Operator (Isometry)";
        case OperatorClass::Normal:      return "Normal Operator ([T, T^dagger] = 0)";
        case OperatorClass::Projection:  return "Orthogonal Projection (T^2 = T = T^dagger)";
        case OperatorClass::General:     return "General Linear Operator";
    }
    return "Unknown";
}

template <std::size_t N>
struct SpectralDecomposition {
    OperatorClass classification;
    std::vector<Complex> eigenvalues;
    std::vector<C<N>> eigenvectors;
    Real spectral_radius{0.0};

    std::string summary() const {
        return std::format("{} | Spectral radius rho(T) = {}", toString(classification), spectral_radius.toString());
    }
};

// ============================================================================
// LAYER 3: SPECTRAL ANALYZER FOR OPERATORS ON HILBERT SPACES (Eigen engine)
// ============================================================================
template <std::size_t N>
class HilbertAnalyzer {
public:
    using MatrixCN = Eigen::Matrix<std::complex<double>, N, N>;
    using VectorCN = Eigen::Matrix<std::complex<double>, N, 1>;

    // Internal conversion from LinearOperator<N, N> to an Eigen matrix
    static MatrixCN toEigen(const LinearOperator<N, N>& T) {
        MatrixCN M;
        for (std::size_t i = 0; i < N; ++i) {
            for (std::size_t j = 0; j < N; ++j) {
                M(i, j) = T(i, j).value();
            }
        }
        return M;
    }

    // 1. Structural classification of the operator
    static OperatorClass classify(const LinearOperator<N, N>& T, double tol = 1e-9) {
        MatrixCN M = toEigen(T);
        MatrixCN M_adj = M.adjoint();
        MatrixCN I = MatrixCN::Identity();

        bool is_self_adj = (M - M_adj).norm() <= tol;
        bool is_idempotent = (M * M - M).norm() <= tol;

        if (is_self_adj && is_idempotent) return OperatorClass::Projection;
        if (is_self_adj) return OperatorClass::SelfAdjoint;
        if ((M + M_adj).norm() <= tol) return OperatorClass::SkewAdjoint;
        if ((M_adj * M - I).norm() <= tol) return OperatorClass::Unitary;
        if ((M * M_adj - M_adj * M).norm() <= tol) return OperatorClass::Normal;

        return OperatorClass::General;
    }

    // 2. Full spectral decomposition: eigenvalues, eigenvectors and spectral radius
    static SpectralDecomposition<N> analyzeSpectrum(const LinearOperator<N, N>& T, double tol = 1e-9) {
        SpectralDecomposition<N> spec;
        spec.classification = classify(T, tol);

        MatrixCN M = toEigen(T);
        double max_mod = 0.0;

        // For self-adjoint operators or projections, use SelfAdjointEigenSolver
        // (more accurate and guarantees orthogonal eigenvectors)
        if (spec.classification == OperatorClass::SelfAdjoint ||
            spec.classification == OperatorClass::Projection) {
            Eigen::SelfAdjointEigenSolver<MatrixCN> solver(M);
            auto evals = solver.eigenvalues();
            auto evecs = solver.eigenvectors();

            for (std::size_t k = 0; k < N; ++k) {
                Complex lambda(evals[k], 0.0);
                spec.eigenvalues.push_back(lambda);
                max_mod = std::max(max_mod, std::abs(evals[k]));

                C<N> vec;
                for (std::size_t i = 0; i < N; ++i) vec[i] = Complex(evecs(i, k));
                spec.eigenvectors.push_back(vec);
            }
        } else {
            // General complex case
            Eigen::ComplexEigenSolver<MatrixCN> solver(M);
            auto evals = solver.eigenvalues();
            auto evecs = solver.eigenvectors();

            for (std::size_t k = 0; k < N; ++k) {
                Complex lambda(evals[k]);
                spec.eigenvalues.push_back(lambda);
                max_mod = std::max(max_mod, std::abs(evals[k]));

                C<N> vec;
                for (std::size_t i = 0; i < N; ++i) vec[i] = Complex(evecs(i, k));
                spec.eigenvectors.push_back(vec);
            }
        }

        spec.spectral_radius = Real(max_mod);
        return spec;
    }

    // 3. Commutator [A, B] = A*B - B*A
    static LinearOperator<N, N> commutator(const LinearOperator<N, N>& A, const LinearOperator<N, N>& B) {
        MatrixCN res = toEigen(A) * toEigen(B) - toEigen(B) * toEigen(A);
        LinearOperator<N, N> out;
        for (std::size_t i = 0; i < N; ++i) {
            for (std::size_t j = 0; j < N; ++j) {
                out(i, j) = Complex(res(i, j));
            }
        }
        return out;
    }
};

} // namespace vork
