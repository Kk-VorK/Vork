#include <vork/math/time.hpp>

#include <cassert>
#include <cmath>
#include <sstream>

namespace {

bool approx(double a, double b, double tol = 1e-9) {
    return std::abs(a - b) <= tol;
}

} // namespace

int main() {
    using namespace vork;

    // Time<3> temporal vector and coupled cyclic phase
    const Tau phase(Real(0.5));
    const Time<3> t(R3(1.5, 2.5, 3.5), phase);
    assert(approx(t.tx().value(), 1.5));
    assert(approx(t.ty().value(), 2.5));
    assert(approx(t.tz().value(), 3.5));
    assert(approx(t.phase().value().value(), phase.value().value()));
    assert(approx(t.norm().value(), std::sqrt(1.5 * 1.5 + 2.5 * 2.5 + 3.5 * 3.5)));
    assert(approx(t.complexReal().value(), t.norm().value() * std::cos(0.5)));
    assert(approx(t.complexImag().value(), t.norm().value() * std::sin(0.5)));

    // Scalar time helper places t on the first temporal axis
    const Time<3> scalar_time(Real(2.0), Tau(Real(0.25)));
    assert(approx(scalar_time.tx().value(), 2.0));
    assert(approx(scalar_time.ty().value(), 0.0));
    assert(approx(scalar_time.phase().value().value(), 0.25));

    const Time<3> sum = t + scalar_time;
    assert(approx(sum.tx().value(), 3.5));
    assert(approx(sum.phase().value().value(), 0.75));

    // SpacetimePoint<3, 3> construction and generalized invariant interval
    const SpacetimePoint<3, 3> p(R3(1.0, 0.0, 0.0), t);
    assert(approx(p.time.tx().value(), 1.5));
    assert(approx(p.time.phase().value().value(), 0.5));
    const double t_sq = 1.5 * 1.5 + 2.5 * 2.5 + 3.5 * 3.5;
    assert(approx(p.invariantIntervalSq().value(), t_sq - 1.0));

    const SpacetimePoint<3, 3> p_scalar(R3(0.0, 0.0, 0.0), Real(3.0), Tau(Real(0.1)));
    assert(approx(p_scalar.time.tx().value(), 3.0));
    assert(approx(p_scalar.invariantIntervalSq(2.0).value(), 4.0 * 9.0));

    // Serialization and validation
    assert(VorTraits<Time<3>>::validate(t));
    const auto time_bytes = VorTraits<Time<3>>::toBytes(t);
    const auto time_roundtrip = VorTraits<Time<3>>::fromBytes(time_bytes);
    assert(approx(time_roundtrip.tx().value(), 1.5));

    using Spacetime33 = SpacetimePoint<3, 3>;
    assert(VorTraits<Spacetime33>::validate(p));
    const auto point_bytes = VorTraits<Spacetime33>::toBytes(p);
    const auto point_roundtrip = VorTraits<Spacetime33>::fromBytes(point_bytes);
    assert(approx(point_roundtrip.time.tz().value(), 3.5));

    // Stream insertion
    std::ostringstream oss;
    oss << p;
    assert(!oss.str().empty());

    return 0;
}
