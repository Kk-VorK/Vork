#include <iostream>
#include "klib/sys/moment.hpp"
#include "klib/math/analysis.hpp"

int main() {
    // 1. Telemetría de tu Raspi 5
    std::cout << klib::Moment::capture("analysis_test").summary() << "\n\n";

    // 2. Campo vectorial no lineal en R^2:
    //    dx/dt = y
    //    dy/dt = x - x^3 - 0.5*y  (Potencial de doble pozo con fricción)
    // Tiene puntos críticos en (0,0) [Silla] y en (±1, 0) [Focos Espirales Estables]
    klib::VectorField<2> double_well([](const klib::R2& p) -> klib::R2 {
        double x = p.x().value();
        double y = p.y().value();
        return klib::R2(y, x - x * x * x - 0.5 * y);
    });

    std::vector<klib::R2> seeds = {
        klib::R2(0.1, 0.1),
        klib::R2(1.2, -0.3),
        klib::R2(-1.3, 0.2)
    };

    std::cout << "=== Analisis de Puntos Criticos (Doble Pozo) ===\n";
    for (const auto& seed : seeds) {
        if (auto cp = klib::FieldAnalyzer<2>::findCriticalPoint(double_well, seed)) {
            std::cout << "  * " << cp->summary() << '\n';
        }
    }

    return 0;
}
