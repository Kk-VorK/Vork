#include <iostream>
#include "klib/sys/moment.hpp"
#include "klib/math/analysis.hpp"

int main() {
    // 1. Telemetry from your Raspberry Pi 5
    std::cout << klib::Moment::capture("analysis_test").summary() << "\n\n";

    // 2. Nonlinear vector field in R^2:
    //    dx/dt = y
    //    dy/dt = x - x^3 - 0.5*y  (Double-well potential with friction)
    // It has critical points at (0,0) [Saddle] and at (±1, 0) [Stable Spiral Foci]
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

    std::cout << "=== Critical Point Analysis (Double Well) ===\n";
    for (const auto& seed : seeds) {
        if (auto cp = klib::FieldAnalyzer<2>::findCriticalPoint(double_well, seed)) {
            std::cout << "  * " << cp->summary() << '\n';
        }
    }

    return 0;
}
