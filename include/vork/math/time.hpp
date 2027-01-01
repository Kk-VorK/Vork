#pragma once
#include "space.hpp"
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <format>
#include <numbers>
#include <ostream>
#include <string>
#include <vector>

namespace vork {

// ============================================================================
// 1. CYCLIC PARAMETER TAU [0, 2*pi): S^1 topology (periodic time / phase)
// ============================================================================
class Tau {
private:
    Real value_{0.0};
    static constexpr double TWO_PI = 2.0 * std::numbers::pi;

    static double wrap(double val) {
        double res = std::fmod(val, TWO_PI);
        if (res < 0.0) res += TWO_PI;
        return res;
    }

public:
    Tau() = default;
    explicit Tau(Real rad) : value_(wrap(rad.value())) {}

    Real value() const { return value_; }
    Real cos() const { return Real(std::cos(value_.value())); }
    Real sin() const { return Real(std::sin(value_.value())); }

    Tau operator+(const Tau& other) const { return Tau(value_ + other.value_); }
    Tau operator+(Real delta_rad) const { return Tau(value_ + delta_rad); }
    Tau operator-(const Tau& other) const { return Tau(value_ - other.value_); }

    std::string toString() const { return std::format("tau={:.4f} rad", value_.value()); }
};

// ============================================================================
// 2. TEMPORAL PARAMETER SPACE T^M x Tau (M = 3 dimensions by default)
// ============================================================================
template <std::size_t M = 3>
class Time {
    static_assert(M > 0, "The temporal dimension M must be greater than 0");

private:
    R<M> vec_{};    // Temporal coordinate vector in R^M (e.g. t_x, t_y, t_z)
    Tau tau_{};     // Coupled cyclic phase in [0, 2*pi)

public:
    Time() = default;
    explicit Time(const R<M>& t_vec, Tau phase = Tau{}) : vec_(t_vec), tau_(phase) {}

    // Convenience constructor for a single scalar time (placed on the first temporal axis)
    explicit Time(Real scalar_t, Tau phase = Tau{}) : tau_(phase) {
        vec_[0] = scalar_t;
    }

    // Access to temporal components
    constexpr Real& operator[](std::size_t i) { return vec_[i]; }
    constexpr const Real& operator[](std::size_t i) const { return vec_[i]; }
    constexpr const R<M>& vector() const { return vec_; }
    Tau phase() const { return tau_; }

    // Named temporal-axis accessors when M supports them
    constexpr Real tx() const requires (M >= 1) { return vec_[0]; }
    constexpr Real ty() const requires (M >= 2) { return vec_[1]; }
    constexpr Real tz() const requires (M >= 3) { return vec_[2]; }

    // Euclidean norm of the temporal vector ||t||
    Real norm() const { return vec_.norm(); }

    // Projection onto a unit temporal direction u (reduces to 1D scalar time)
    Real projectOnto(const R<M>& unit_dir) const {
        return vec_.dot(unit_dir.normalized());
    }

    // Projection onto the complex temporal plane using temporal norm and phase Tau
    Real complexReal() const { return norm() * tau_.cos(); }
    Real complexImag() const { return norm() * tau_.sin(); }

    // Temporal evolution / translation
    Time operator+(const Time& other) const {
        return Time(vec_ + other.vec_, tau_ + other.tau_);
    }

    Time operator-(const Time& other) const {
        return Time(vec_ - other.vec_, tau_ - other.tau_);
    }

    std::string toString() const {
        return std::format("T{}({}, {})", M, vec_.toString(), tau_.toString());
    }
};

using Time1 = Time<1>;
using Time2 = Time<2>;
using Time3 = Time<3>;

// ============================================================================
// 3. GENERALIZED SPACETIME MANIFOLD: R^N x T^M x Tau (default R^3 x T^3)
// ============================================================================
template <std::size_t N = 3, std::size_t M = 3>
struct SpacetimePoint {
    R<N> r{};           // Spatial position in R^N
    Time<M> time{};     // Multidimensional temporal coordinate in T^M x Tau

    SpacetimePoint() = default;
    SpacetimePoint(const R<N>& pos, const Time<M>& t_coord)
        : r(pos), time(t_coord) {}

    // Compatibility constructor with scalar time on the first temporal axis
    SpacetimePoint(const R<N>& pos, Real scalar_t, Tau phase_tau = Tau{})
        : r(pos), time(scalar_t, phase_tau) {}

    // Generalized pseudo-Euclidean interval (ultra-hyperbolic metric: c^2 * ||t||^2 - ||r||^2)
    Real invariantIntervalSq(double c = 1.0) const {
        Real t_sq = time.vector().dot(time.vector());
        Real r_sq = r.dot(r);
        return Real(c * c) * t_sq - r_sq;
    }

    // Projection onto the complex temporal plane (||t|| * cos(tau), ||t|| * sin(tau))
    Real temporalReal() const { return time.complexReal(); }
    Real temporalImag() const { return time.complexImag(); }

    std::string toString() const {
        return std::format("[{} | {}]", r.toString(), time.toString());
    }
};

// ============================================================================
// 4. SERIALIZATION AND VALIDATION CUSTOMS (VorTraits)
// ============================================================================
template <std::size_t M>
struct VorTraits<Time<M>> {
    static bool validate(const Time<M>& t) {
        return VorTraits<R<M>>::validate(t.vector()) &&
               !std::isnan(t.phase().value().value()) && !std::isinf(t.phase().value().value());
    }
    static std::vector<uint8_t> toBytes(const Time<M>& t) {
        std::vector<uint8_t> buf(sizeof(Time<M>));
        std::memcpy(buf.data(), &t, sizeof(Time<M>));
        return buf;
    }
    static Time<M> fromBytes(const std::vector<uint8_t>& buf) {
        Time<M> t{};
        if (buf.size() >= sizeof(Time<M>)) std::memcpy(&t, buf.data(), sizeof(Time<M>));
        return t;
    }
};

template <std::size_t N, std::size_t M>
struct VorTraits<SpacetimePoint<N, M>> {
    static bool validate(const SpacetimePoint<N, M>& p) {
        return VorTraits<R<N>>::validate(p.r) && VorTraits<Time<M>>::validate(p.time);
    }
    static std::vector<uint8_t> toBytes(const SpacetimePoint<N, M>& p) {
        std::vector<uint8_t> buf(sizeof(SpacetimePoint<N, M>));
        std::memcpy(buf.data(), &p, sizeof(SpacetimePoint<N, M>));
        return buf;
    }
    static SpacetimePoint<N, M> fromBytes(const std::vector<uint8_t>& buf) {
        SpacetimePoint<N, M> p{};
        if (buf.size() >= sizeof(SpacetimePoint<N, M>)) {
            std::memcpy(&p, buf.data(), sizeof(SpacetimePoint<N, M>));
        }
        return p;
    }
};

inline std::ostream& operator<<(std::ostream& os, const Tau& tau) { return os << tau.toString(); }

template <std::size_t M>
inline std::ostream& operator<<(std::ostream& os, const Time<M>& t) { return os << t.toString(); }

template <std::size_t N, std::size_t M>
inline std::ostream& operator<<(std::ostream& os, const SpacetimePoint<N, M>& p) { return os << p.toString(); }

} // namespace vork
