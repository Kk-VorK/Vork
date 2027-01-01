#include "runner.hpp"

#include <vork/math.hpp>

#include <Eigen/Dense>
#include <cmath>
#include <limits>
#include <vector>

namespace {

bool approx(double a, double b, double tol = 1e-6) {
    return std::abs(a - b) <= tol;
}

bool allFinite(const std::vector<vork::R<2>>& points) {
    for (const auto& p : points) {
        if (!std::isfinite(p.x().value()) || !std::isfinite(p.y().value())) return false;
    }
    return true;
}

} // namespace

VORK_TEST("math/fractal_complex_sets") {
    using namespace vork;

    const auto inside = ComplexFractal::mandelbrot(Complex(0.0, 0.0), 64);
    CHECK(!inside.escaped);
    CHECK(inside.iterations == 64);

    const auto outside = ComplexFractal::mandelbrot(Complex(2.0, 2.0), 64);
    CHECK(outside.escaped);
    CHECK(outside.iterations < 64);
    CHECK(std::isfinite(outside.smooth_value.value()));

    const auto julia_inside = ComplexFractal::julia(Complex(0.0, 0.0), Complex(0.0, 0.0), 64);
    CHECK(!julia_inside.escaped);

    const auto julia_outside = ComplexFractal::julia(Complex(2.0, 2.0), Complex(0.0, 0.0), 64);
    CHECK(julia_outside.escaped);

    const auto ship_inside = ComplexFractal::burningShip(Complex(0.0, 0.0), 64);
    CHECK(!ship_inside.escaped);
}

VORK_TEST("math/fractal_ifs") {
    using namespace vork;

    auto sierpinski = IteratedFunctionSystem::sierpinskiTriangle();
    const auto sierpinski_points = sierpinski.generate(512, 50, 7);
    CHECK(sierpinski_points.size() == 512);
    CHECK(allFinite(sierpinski_points));
    for (const auto& p : sierpinski_points) {
        CHECK(p.x().value() >= -1e-9 && p.x().value() <= 1.0 + 1e-9);
        CHECK(p.y().value() >= -1e-9 && p.y().value() <= 1.0 + 1e-9);
    }

    auto fern = IteratedFunctionSystem::barnsleyFern();
    const auto fern_points = fern.generate(256, 20, 11);
    CHECK(fern_points.size() == 256);
    CHECK(allFinite(fern_points));

    const auto similarity = AffineTransform2D::fromSimilarity(
        Real(2.0), SO2::identity(), R<2>(1.0, -1.0));
    const R<2> mapped = similarity(R<2>(3.0, 4.0));
    CHECK(approx(mapped.x().value(), 7.0));
    CHECK(approx(mapped.y().value(), 7.0));

    bool threw = false;
    try {
        IteratedFunctionSystem empty({});
        (void)empty;
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);
}

VORK_TEST("math/fractal_box_counting") {
    using namespace vork;

    std::vector<R<2>> line;
    for (int i = 0; i < 65; ++i) {
        line.emplace_back(static_cast<double>(i) / 64.0, 0.0);
    }
    const Real dim = FractalDimension<2>::boxCounting(line, 6);
    CHECK(dim.value() > 0.7 && dim.value() < 1.3);

    auto sierpinski = IteratedFunctionSystem::sierpinskiTriangle();
    const auto cloud = sierpinski.generate(2048, 50, 3);
    const Real fractal_dim = FractalDimension<2>::boxCounting(cloud, 6);
    CHECK(fractal_dim.value() > 1.0 && fractal_dim.value() < 2.0);

    CHECK(FractalDimension<2>::boxCounting({R<2>(0.0, 0.0)}).value() == 0.0);
}

VORK_TEST("math/probability_statistics") {
    using namespace vork;

    const std::vector<Real> samples = {Real(1.0), Real(2.0), Real(3.0), Real(4.0)};
    CHECK(approx(Statistics::mean(samples).value(), 2.5));
    CHECK(approx(Statistics::variance(samples).value(), 5.0 / 3.0));
    CHECK(approx(Statistics::variance(samples, false).value(), 1.25));
    CHECK(approx(Statistics::stdDev(samples).value(), std::sqrt(5.0 / 3.0)));

    const std::vector<R<2>> points = {R<2>(0.0, 0.0), R<2>(2.0, 0.0), R<2>(2.0, 2.0)};
    const R<2> centroid = Statistics::meanVector(points);
    CHECK(approx(centroid.x().value(), 4.0 / 3.0));
    CHECK(approx(centroid.y().value(), 2.0 / 3.0));

    const auto cov = Statistics::covarianceMatrix(points);
    CHECK(cov.rows() == 2 && cov.cols() == 2);
    CHECK(cov(0, 0) > 0.0 && cov(1, 1) > 0.0);
}

VORK_TEST("math/probability_distributions") {
    using namespace vork;

    const NormalDistribution normal(Real(1.0), Real(2.0));
    CHECK(approx(normal.pdf(Real(1.0)).value(), 1.0 / (2.0 * std::sqrt(2.0 * std::numbers::pi))));
    CHECK(approx(normal.cdf(Real(1.0)).value(), 0.5));
    std::mt19937 gen(42);
    CHECK(std::isfinite(normal.sample(gen).value()));

    const DiscreteDistribution uniform({1.0, 1.0, 1.0, 1.0});
    CHECK(uniform.probabilities().size() == 4);
    CHECK(approx(uniform.shannonEntropy().value(), std::log(4.0)));
    CHECK(uniform.sample(gen) < 4);

    const DiscreteDistribution deterministic({0.0, 5.0, 0.0});
    CHECK(approx(deterministic.shannonEntropy().value(), 0.0));
    CHECK(deterministic.sample(gen) == 1);

    bool threw = false;
    try {
        DiscreteDistribution invalid({0.0, 0.0});
        (void)invalid;
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);
}

VORK_TEST("math/probability_monte_carlo") {
    using namespace vork;

    ScalarField<2> f([](const R<2>& x) -> R<1> {
        return R<1>(x.x() * x.x() + x.y());
    });
    const auto result = MonteCarloIntegrator<2>::integrate(
        f, R<2>(0.0, 0.0), R<2>(1.0, 1.0), 20000, 42);
    CHECK(approx(result.estimate.value(), 5.0 / 6.0, 0.05));
    CHECK(result.std_error.value() >= 0.0);
    CHECK(std::isfinite(result.std_error.value()));

    bool threw = false;
    try {
        MonteCarloIntegrator<2>::integrate(f, R<2>(1.0, 0.0), R<2>(0.0, 1.0), 10, 1);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);
}

VORK_TEST("math/probability_stochastic_processes") {
    using namespace vork;

    const auto wiener = StochasticSolver<2>::wienerProcess(Real(0.0), Real(1.0), Real(0.05), 42);
    CHECK(wiener.size() > 1);
    CHECK(approx(wiener.front().t.value(), 0.0));
    CHECK(approx(wiener.front().x.x().value(), 0.0));
    CHECK(wiener.back().t.value() > 0.95 && wiener.back().t.value() <= 1.0 + 1e-9);

    const auto path = StochasticSolver<2>::solveEulerMaruyama(
        [](const R<2>& x, Real) -> R<2> { return x * Real(-1.0); },
        [](const R<2>&, Real) -> R<2> { return R<2>(0.05, 0.05); },
        R<2>(1.0, 2.0), Real(0.0), Real(1.0), Real(0.05), 7);
    CHECK(path.size() > 1);
    CHECK(approx(path.front().x.x().value(), 1.0));
    CHECK(approx(path.front().x.y().value(), 2.0));
    CHECK(std::isfinite(path.back().x.x().value()));
}

VORK_TEST("math/probability_markov_chain") {
    using namespace vork;

    using Matrix2 = MarkovChain<2>::MatrixN;
    Matrix2 P;
    P << 0.9, 0.1,
         0.2, 0.8;
    const MarkovChain<2> chain(P);

    const R<2> evolved = chain.evolve(R<2>(1.0, 0.0), 100);
    CHECK(approx(evolved.x().value(), 2.0 / 3.0, 1e-4));
    CHECK(approx(evolved.y().value(), 1.0 / 3.0, 1e-4));

    const R<2> stationary = chain.stationaryDistribution();
    CHECK(approx(stationary.x().value(), 2.0 / 3.0, 1e-4));
    CHECK(approx(stationary.y().value(), 1.0 / 3.0, 1e-4));

    bool threw = false;
    try {
        Matrix2 bad;
        bad << 0.5, 0.1,
               0.2, 0.8;
        MarkovChain<2> invalid(bad);
        (void)invalid;
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);
}
