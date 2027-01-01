#pragma once
#include "space.hpp"
#include "complex.hpp"
#include "lie.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <functional>
#include <random>
#include <set>
#include <stdexcept>
#include <vector>

namespace vork {

// ============================================================================
// 1. DINÁMICA COMPLEJA: Conjuntos de Escape (Mandelbrot, Julia, Burning Ship)
// ============================================================================
struct EscapeResult {
    std::size_t iterations;     // Iteraciones antes de escapar (max_iter si pertenece al conjunto)
    bool escaped;               // true si |z| > bailout_radius
    Real smooth_value;          // Conteo suavizado continuo (evita bandas discretas)
    Complex final_z;            // Valor final de z_n
};

class ComplexFractal {
public:
    // Conjunto de Mandelbrot: z_{n+1} = z_n^2 + c, con z_0 = 0
    static EscapeResult mandelbrot(
        const Complex& c,
        std::size_t max_iter = 256,
        double bailout_radius = 2.0
    ) {
        Complex z{0.0, 0.0};
        const double bailout_sq = bailout_radius * bailout_radius;

        for (std::size_t i = 0; i < max_iter; ++i) {
            double mod_sq = z.modulusSq().value();
            if (mod_sq > bailout_sq) {
                // Suavizado logarítmico continuo: n + 1 - log2(log(|z_n|))
                double log_zn = 0.5 * std::log(mod_sq);
                double nu = std::log(log_zn / std::log(bailout_radius)) / std::log(2.0);
                return {i, true, Real(static_cast<double>(i) + 1.0 - nu), z};
            }
            z = z * z + c;
        }
        return {max_iter, false, Real(static_cast<double>(max_iter)), z};
    }

    // Conjunto de Julia relleno: z_{n+1} = z_n^2 + c_param, con z_0 = z0
    static EscapeResult julia(
        const Complex& z0,
        const Complex& c_param,
        std::size_t max_iter = 256,
        double bailout_radius = 2.0
    ) {
        Complex z = z0;
        const double bailout_sq = bailout_radius * bailout_radius;

        for (std::size_t i = 0; i < max_iter; ++i) {
            double mod_sq = z.modulusSq().value();
            if (mod_sq > bailout_sq) {
                double log_zn = 0.5 * std::log(mod_sq);
                double nu = std::log(log_zn / std::log(bailout_radius)) / std::log(2.0);
                return {i, true, Real(static_cast<double>(i) + 1.0 - nu), z};
            }
            z = z * z + c_param;
        }
        return {max_iter, false, Real(static_cast<double>(max_iter)), z};
    }

    // Fractal Burning Ship: z_{n+1} = (|Re(z_n)| + i|Im(z_n)|)^2 + c
    static EscapeResult burningShip(
        const Complex& c,
        std::size_t max_iter = 256,
        double bailout_radius = 2.0
    ) {
        Complex z{0.0, 0.0};
        const double bailout_sq = bailout_radius * bailout_radius;

        for (std::size_t i = 0; i < max_iter; ++i) {
            if (z.modulusSq().value() > bailout_sq) {
                return {i, true, Real(static_cast<double>(i)), z};
            }
            Complex abs_z(std::abs(z.re().value()), std::abs(z.im().value()));
            z = abs_z * abs_z + c;
        }
        return {max_iter, false, Real(static_cast<double>(max_iter)), z};
    }
};

// ============================================================================
// 2. SISTEMAS DE FUNCIONES ITERADAS (IFS) EN R^2 (Juego del Caos)
// ============================================================================
struct AffineTransform2D {
    Real a{1.0}, b{0.0}, c{0.0}, d{1.0}; // Matriz lineal 2x2
    R<2> translation{};                  // Vector traslación (e, f)
    double probability{1.0};             // Peso probabilístico de selección

    R<2> operator()(const R<2>& p) const {
        return R<2>(
            a * p.x() + b * p.y() + translation.x(),
            c * p.x() + d * p.y() + translation.y()
        );
    }

    // Construye transformación afín desde escala, rotación SO(2) y traslación
    static AffineTransform2D fromSimilarity(Real scale, SO2 rotation, const R<2>& shift, double prob = 1.0) {
        R<2> e1 = rotation.actOn(R<2>(scale, Real(0.0)));
        R<2> e2 = rotation.actOn(R<2>(Real(0.0), scale));
        return {e1.x(), e2.x(), e1.y(), e2.y(), shift, prob};
    }
};

class IteratedFunctionSystem {
private:
    std::vector<AffineTransform2D> transforms_;

public:
    explicit IteratedFunctionSystem(std::vector<AffineTransform2D> transforms)
        : transforms_(std::move(transforms)) {
        if (transforms_.empty()) throw std::invalid_argument("IFS requiere al menos una transformacion");
    }

    // Genera nube de puntos del atractor fractal mediante el Juego del Caos
    std::vector<R<2>> generate(std::size_t num_points, std::size_t burn_in = 50, unsigned int seed = 42) const {
        std::mt19937 gen(seed);
        std::vector<double> weights;
        weights.reserve(transforms_.size());
        for (const auto& t : transforms_) weights.push_back(t.probability);

        std::discrete_distribution<std::size_t> dist(weights.begin(), weights.end());

        std::vector<R<2>> points;
        points.reserve(num_points);
        R<2> current(0.0, 0.0);

        for (std::size_t i = 0; i < num_points + burn_in; ++i) {
            current = transforms_[dist(gen)](current);
            if (i >= burn_in) {
                points.push_back(current);
            }
        }
        return points;
    }

    // Preset 1: Triángulo de Sierpinski (Dimensión teórica = ln(3)/ln(2) ≈ 1.58496)
    static IteratedFunctionSystem sierpinskiTriangle() {
        return IteratedFunctionSystem({
            {Real(0.5), Real(0.0), Real(0.0), Real(0.5), R<2>(0.0, 0.0), 1.0 / 3.0},
            {Real(0.5), Real(0.0), Real(0.0), Real(0.5), R<2>(0.5, 0.0), 1.0 / 3.0},
            {Real(0.5), Real(0.0), Real(0.0), Real(0.5), R<2>(0.25, std::sqrt(3.0) / 4.0), 1.0 / 3.0}
        });
    }

    // Preset 2: Helecho de Barnsley
    static IteratedFunctionSystem barnsleyFern() {
        return IteratedFunctionSystem({
            {Real(0.0),   Real(0.0),   Real(0.0),   Real(0.16), R<2>(0.0, 0.0),  0.01},
            {Real(0.85),  Real(0.04),  Real(-0.04), Real(0.85), R<2>(0.0, 1.60), 0.85},
            {Real(0.20),  Real(-0.26), Real(0.23),  Real(0.22), R<2>(0.0, 1.60), 0.07},
            {Real(-0.15), Real(0.28),  Real(0.26),  Real(0.24), R<2>(0.0, 0.44), 0.07}
        });
    }
};

// ============================================================================
// 3. DIMENSIÓN FRACTAL DE MINKOWSKI-BOULIGAND (BOX-COUNTING) EN R^N
// ============================================================================
template <std::size_t N>
class FractalDimension {
public:
    // Estima la dimensión fractal D_0 de cualquier nube de puntos (IFS o atractores caóticos de dynamics.hpp)
    // mediante regresión lineal log(N(ε)) vs log(1/ε)
    static Real boxCounting(const std::vector<R<N>>& points, std::size_t num_scales = 8) {
        if (points.size() < 2) return Real(0.0);

        // 1. Calcular caja delimitadora (bounding box)
        R<N> min_pt = points[0];
        R<N> max_pt = points[0];
        for (const auto& p : points) {
            for (std::size_t d = 0; d < N; ++d) {
                if (p[d].value() < min_pt[d].value()) min_pt[d] = p[d];
                if (p[d].value() > max_pt[d].value()) max_pt[d] = p[d];
            }
        }

        double max_span = 0.0;
        for (std::size_t d = 0; d < N; ++d) {
            max_span = std::max(max_span, max_pt[d].value() - min_pt[d].value());
        }
        if (max_span <= 1e-12) return Real(0.0);

        std::vector<double> log_inv_eps;
        std::vector<double> log_counts;

        // 2. Contar cajas ocupadas a escalas ε_k = max_span / 2^(k+2)
        for (std::size_t k = 0; k < num_scales; ++k) {
            long long divisions = 1LL << (k + 2);
            double eps = max_span / static_cast<double>(divisions);

            std::set<std::array<long long, N>> occupied_boxes;
            for (const auto& p : points) {
                std::array<long long, N> grid_coord{};
                for (std::size_t d = 0; d < N; ++d) {
                    grid_coord[d] = static_cast<long long>(
                        std::floor((p[d].value() - min_pt[d].value()) / eps)
                    );
                }
                occupied_boxes.insert(grid_coord);
            }

            if (occupied_boxes.size() > 1) {
                log_inv_eps.push_back(std::log(1.0 / eps));
                log_counts.push_back(std::log(static_cast<double>(occupied_boxes.size())));
            }
        }

        if (log_inv_eps.size() < 2) return Real(0.0);

        // 3. Regresión lineal por mínimos cuadrados para obtener la pendiente D_0
        double mean_x = 0.0, mean_y = 0.0;
        for (std::size_t i = 0; i < log_inv_eps.size(); ++i) {
            mean_x += log_inv_eps[i];
            mean_y += log_counts[i];
        }
        mean_x /= log_inv_eps.size();
        mean_y /= log_counts.size();

        double num = 0.0, den = 0.0;
        for (std::size_t i = 0; i < log_inv_eps.size(); ++i) {
            double dx = log_inv_eps[i] - mean_x;
            double dy = log_counts[i] - mean_y;
            num += dx * dy;
            den += dx * dx;
        }

        return Real(den > 1e-12 ? num / den : 0.0);
    }
};

} // namespace vork
