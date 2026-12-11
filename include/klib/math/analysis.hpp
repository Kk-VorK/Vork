#pragma once
#include "fields.hpp"
#include <Eigen/Dense>
#include <Eigen/Eigenvalues>
#include <cmath>
#include <complex>
#include <format>
#include <optional>
#include <string>
#include <vector>

namespace klib {

// Clasificación topológica de puntos críticos y singularidades
enum class CriticalPointType {
    Sink,           // Sumidero / Nodo estable: Re(λ) < 0 para todo λ
    Source,         // Fuente / Nodo inestable: Re(λ) > 0 para todo λ
    Saddle,         // Punto de silla: Re(λ) con signos opuestos
    StableFocus,    // Foco / Espiral estable: complejos con Re(λ) < 0
    UnstableFocus,  // Foco / Espiral inestable: complejos con Re(λ) > 0
    Center,         // Centro / Órbita cerrada: imaginarios puros Re(λ) ≈ 0
    Degenerate,     // Degenerado / No hiperbólico: algún λ ≈ 0
    Singularity     // Polo o discontinuidad: ||F(x)|| -> ∞ o NaN
};

inline std::string toString(CriticalPointType type) {
    switch (type) {
        case CriticalPointType::Sink:          return "Sumidero (Nodo Estable)";
        case CriticalPointType::Source:        return "Fuente (Nodo Inestable)";
        case CriticalPointType::Saddle:        return "Punto de Silla (Inestable)";
        case CriticalPointType::StableFocus:   return "Foco Espiral Estable";
        case CriticalPointType::UnstableFocus: return "Foco Espiral Inestable";
        case CriticalPointType::Center:        return "Centro (Orbita Cerrada)";
        case CriticalPointType::Degenerate:    return "Punto Degenerado (det(J)=0)";
        case CriticalPointType::Singularity:   return "SINGULARIDAD / Polo Fisico";
    }
    return "Desconocido";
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
// CAPA 3: ANALIZADOR DE CAMPOS VECTORIALES EN R^N (Motor con Eigen)
// ============================================================================
template <std::size_t N>
class FieldAnalyzer {
public:
    using MatrixN = Eigen::Matrix<double, N, N>;
    using VectorN = Eigen::Matrix<double, N, 1>;

    // 1. Calcula la Matriz Jacobiana J_ij = ∂F_i / ∂x_j en un punto x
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

    // 2. Clasifica un punto dado (detectando si es singularidad o analizando autovalores)
    static CriticalPoint<N> classify(const VectorField<N>& field, const R<N>& x, double tol = 1e-6) {
        CriticalPoint<N> cp;
        cp.position = x;

        // Comprueba si el campo diverge o no está definido (Singularidad)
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

        // Calcula autovalores complejos mediante Eigen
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

        // Lógica de clasificación topológica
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

    // 3. Busca un punto crítico o singularidad partiendo de una semilla (Newton-Raphson)
    static std::optional<CriticalPoint<N>> findCriticalPoint(
        const VectorField<N>& field,
        R<N> guess,
        int max_iter = 60,
        double tol = 1e-8
    ) {
        for (int iter = 0; iter < max_iter; ++iter) {
            R<N> f_val = field(guess);
            double norm = f_val.norm().value();

            // Si el campo explota cerca de un polo (ej. 1/r^2), hemos localizado una singularidad
            if (std::isnan(norm) || std::isinf(norm) || norm > 1e8) {
                return classify(field, guess, tol);
            }

            // Convergencia: F(x) ≈ 0
            if (norm < tol) {
                return classify(field, guess, 1e-5);
            }

            MatrixN J = jacobian(field, guess);
            if (!J.allFinite()) {
                return classify(field, guess, tol);
            }

            VectorN F_vec;
            for (std::size_t i = 0; i < N; ++i) F_vec[i] = f_val[i].value();

            // Resuelve J * delta = -F (más estable numéricamente que invertir J)
            VectorN delta = J.colPivHouseholderQr().solve(-F_vec);
            if (!delta.allFinite()) return std::nullopt;

            for (std::size_t i = 0; i < N; ++i) {
                guess[i] += Real(delta[i]);
            }
        }
        return std::nullopt;
    }
};

} // namespace klib
