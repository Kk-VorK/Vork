#pragma once
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <numbers>
#include <ostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include <vork/core/traits.hpp>

namespace vork {

// ============================================================================
// 1. THE REAL LINE (R1): Fundamental element of the field R
// ============================================================================
class Real {
private:
    double val_{0.0};
    static constexpr double EPSILON = 1e-12;

public:
    constexpr Real() = default;
    constexpr Real(double v) : val_(v) {}

    // Implicit conversion to double to interoperate with std::cos, std::sqrt, etc.
    constexpr operator double() const { return val_; }
    constexpr double value() const { return val_; }

    // Arithmetic operators in the field R
    constexpr Real operator+(Real other) const { return Real(val_ + other.val_); }
    constexpr Real operator-(Real other) const { return Real(val_ - other.val_); }
    constexpr Real operator-() const { return Real(-val_); }
    constexpr Real operator*(Real other) const { return Real(val_ * other.val_); }
    constexpr Real operator/(Real other) const {
        if (std::abs(other.val_) < EPSILON) throw std::domain_error("Division by zero in R");
        return Real(val_ / other.val_);
    }

    constexpr Real& operator+=(Real other) { val_ += other.val_; return *this; }
    constexpr Real& operator-=(Real other) { val_ -= other.val_; return *this; }

    // Physical equality with epsilon tolerance
    constexpr bool approxEqual(Real other, double tol = EPSILON) const {
        return std::abs(val_ - other.val_) <= tol;
    }

    std::string toString() const { return std::format("{:.4f}", val_); }
};

// ============================================================================
// 2. CARTESIAN PRODUCT R^N: N-dimensional Euclidean Vector Space
// ============================================================================
template <std::size_t N>
class R {
    static_assert(N > 0, "The dimension N of space R^N must be greater than 0");

private:
    std::array<Real, N> coords_{};

public:
    constexpr R() = default;

    // Variadic constructor: allows writing R<3>(1.0, 2.0, 3.0) or R<4>(1, 2, 3, 4)
    template <typename... Args>
    requires (sizeof...(Args) == N)
    constexpr R(Args... args) : coords_{Real(static_cast<double>(args))...} {}

    // Safe indexed access (0 .. N-1)
    constexpr Real& operator[](std::size_t i) { return coords_[i]; }
    constexpr const Real& operator[](std::size_t i) const { return coords_[i]; }
    constexpr std::size_t dimension() const { return N; }

    // Convenient named accessors (only available when the dimension supports it)
    constexpr Real x() const requires (N >= 1) { return coords_[0]; }
    constexpr Real y() const requires (N >= 2) { return coords_[1]; }
    constexpr Real z() const requires (N >= 3) { return coords_[2]; }
    constexpr Real w() const requires (N >= 4) { return coords_[3]; }

    // --- Vector Space Operations in R^N ---
    constexpr R operator+(const R& other) const {
        R res;
        for (std::size_t i = 0; i < N; ++i) res[i] = coords_[i] + other[i];
        return res;
    }

    constexpr R operator-(const R& other) const {
        R res;
        for (std::size_t i = 0; i < N; ++i) res[i] = coords_[i] - other[i];
        return res;
    }

    constexpr R operator-() const {
        R res;
        for (std::size_t i = 0; i < N; ++i) res[i] = -coords_[i];
        return res;
    }

    constexpr R operator*(Real scalar) const {
        R res;
        for (std::size_t i = 0; i < N; ++i) res[i] = coords_[i] * scalar;
        return res;
    }

    // Generalized dot product in R^N
    constexpr Real dot(const R& other) const {
        Real sum{0.0};
        for (std::size_t i = 0; i < N; ++i) sum += coords_[i] * other[i];
        return sum;
    }

    // Cross product (mathematically restricted to N == 3 via C++20 requires)
    constexpr R<3> cross(const R<3>& other) const requires (N == 3) {
        return R<3>(
            coords_[1] * other[2] - coords_[2] * other[1],
            coords_[2] * other[0] - coords_[0] * other[2],
            coords_[0] * other[1] - coords_[1] * other[0]
        );
    }

    // Euclidean norm in R^N
    Real norm() const {
        return Real(std::sqrt(dot(*this).value()));
    }

    R normalized() const {
        Real n = norm();
        if (n.approxEqual(0.0)) throw std::domain_error("Cannot normalize the zero vector");
        R res;
        for (std::size_t i = 0; i < N; ++i) res[i] = coords_[i] / n;
        return res;
    }

    std::string toString() const {
        std::ostringstream oss;
        oss << "R" << N << "(";
        for (std::size_t i = 0; i < N; ++i) {
            oss << coords_[i].toString() << (i + 1 < N ? ", " : "");
        }
        oss << ")";
        return oss.str();
    }
};

template <std::size_t N>
constexpr R<N> operator*(Real scalar, const R<N>& v) { return v * scalar; }

// Aliases for the most common dimensions
using R1 = R<1>;
using R2 = R<2>;
using R3 = R<3>;
using R4 = R<4>;

// ============================================================================
// 3. CYCLIC PARAMETER TAU [0, 2*pi) AND SPACE-TIME MANIFOLD (R^3 x T x Tau)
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

    std::string toString() const { return std::format("tau={:.4f} rad", value_.value()); }
};

// Generic manifold R^N x T x Tau (default N=3)
template <std::size_t N = 3>
struct SpacetimePoint {
    R<N> r{};      // Position in the Cartesian product R^N
    Real t{0.0};   // Temporal real line T
    Tau tau{};     // Cyclic phase in [0, 2*pi)

    SpacetimePoint() = default;
    SpacetimePoint(R<N> pos, Real time_t, Tau phase_tau)
        : r(pos), t(time_t), tau(phase_tau) {}

    // Projection onto the complex temporal plane (t * cos(tau), t * sin(tau))
    Real temporalReal() const { return t * tau.cos(); }
    Real temporalImag() const { return t * tau.sin(); }

    std::string toString() const {
        return std::format("[{} | T={} | {}]", r.toString(), t.toString(), tau.toString());
    }
};

// Spatial Customs rule: reject NaN and infinities
template <std::size_t N>
struct VorTraits<R<N>> {
    static bool validate(const R<N>& v) {
        double n = v.norm().value();
        return !std::isnan(n) && !std::isinf(n);
    }

    static std::vector<uint8_t> toBytes(const R<N>& v) {
        std::vector<uint8_t> buf(sizeof(R<N>));
        std::memcpy(buf.data(), &v, sizeof(R<N>));
        return buf;
    }

    static R<N> fromBytes(const std::vector<uint8_t>& buf) {
        R<N> v{};
        if (buf.size() >= sizeof(R<N>)) {
            std::memcpy(&v, buf.data(), sizeof(R<N>));
        }
        return v;
    }
};

// Temporal Customs rule
template <std::size_t N>
struct VorTraits<SpacetimePoint<N>> {
    static bool validate(const SpacetimePoint<N>& p) {
        return VorTraits<R<N>>::validate(p.r) &&
               !std::isnan(p.t.value()) && !std::isinf(p.t.value());
    }
    static std::vector<uint8_t> toBytes(const SpacetimePoint<N>& p) {
        std::vector<uint8_t> buf(sizeof(SpacetimePoint<N>));
        std::memcpy(buf.data(), &p, sizeof(SpacetimePoint<N>));
        return buf;
    }
    static SpacetimePoint<N> fromBytes(const std::vector<uint8_t>& buf) {
        SpacetimePoint<N> p{};
        if (buf.size() >= sizeof(SpacetimePoint<N>)) {
            std::memcpy(&p, buf.data(), sizeof(SpacetimePoint<N>));
        }
        return p;
    }
};

inline std::ostream& operator<<(std::ostream& os, const Real& x) {
    return os << x.toString();
}

template <std::size_t N>
inline std::ostream& operator<<(std::ostream& os, const R<N>& v) {
    return os << v.toString();
}

inline std::ostream& operator<<(std::ostream& os, const Tau& tau) {
    return os << tau.toString();
}

template <std::size_t N>
inline std::ostream& operator<<(std::ostream& os, const SpacetimePoint<N>& p) {
    return os << p.toString();
}

} // namespace vork
