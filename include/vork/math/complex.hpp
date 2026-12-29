#pragma once
#include <vork/math/space.hpp>
#include <array>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstring>
#include <format>
#include <ostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace vork {

// ============================================================================
// 1. THE COMPLEX FIELD (C): Algebraic extension of Real
// ============================================================================
class Complex {
private:
    std::complex<double> val_{0.0, 0.0};
    static constexpr double EPSILON = 1e-12;

public:
    constexpr Complex() = default;
    constexpr Complex(double re, double im = 0.0) : val_(re, im) {}
    constexpr Complex(Real re, Real im = Real(0.0)) : val_(re.value(), im.value()) {}
    constexpr Complex(std::complex<double> c) : val_(c) {}

    constexpr operator std::complex<double>() const { return val_; }
    constexpr std::complex<double> value() const { return val_; }

    constexpr Real re() const { return Real(val_.real()); }
    constexpr Real im() const { return Real(val_.imag()); }

    // Operations defined on C
    constexpr Complex conjugate() const { return Complex(std::conj(val_)); }
    Real modulus() const { return Real(std::abs(val_)); }
    Real modulusSq() const { return Real(std::norm(val_)); }
    Real phase() const { return Real(std::arg(val_)); }

    // Arithmetic in the field C
    constexpr Complex operator+(const Complex& other) const { return Complex(val_ + other.val_); }
    constexpr Complex operator-(const Complex& other) const { return Complex(val_ - other.val_); }
    constexpr Complex operator-() const { return Complex(-val_); }
    constexpr Complex operator*(const Complex& other) const { return Complex(val_ * other.val_); }
    constexpr Complex operator/(const Complex& other) const {
        if (std::abs(other.val_) < EPSILON) throw std::domain_error("Division by zero in C");
        return Complex(val_ / other.val_);
    }

    constexpr Complex& operator+=(const Complex& other) { val_ += other.val_; return *this; }
    constexpr Complex& operator-=(const Complex& other) { val_ -= other.val_; return *this; }

    bool approxEqual(const Complex& other, double tol = EPSILON) const {
        return std::abs(val_ - other.val_) <= tol;
    }

    std::string toString() const {
        double i = val_.imag();
        return std::format("{:.4f} {} {:.4f}i", val_.real(), (i >= 0 ? "+" : "-"), std::abs(i));
    }
};

// Constant imaginary unit i
inline constexpr Complex I_UNIT{0.0, 1.0};

// ============================================================================
// 2. COMPLEX VECTOR SPACE C^N: Complexification of R^N
// ============================================================================
template <std::size_t N>
class C {
    static_assert(N > 0, "The dimension N of space C^N must be greater than 0");

private:
    std::array<Complex, N> coords_{};

public:
    constexpr C() = default;

    // Variadic constructor: C<2>(Complex(1, 2), Complex(3, -1))
    template <typename... Args>
    requires (sizeof...(Args) == N)
    constexpr C(Args... args) : coords_{Complex(args)...} {}

    // Direct complexification from a real vector R<N> (zero imaginary part)
    constexpr explicit C(const R<N>& real_vec) {
        for (std::size_t i = 0; i < N; ++i) {
            coords_[i] = Complex(real_vec[i], Real(0.0));
        }
    }

    // Complexification from real and imaginary parts: z = x + i*y
    constexpr C(const R<N>& real_part, const R<N>& imag_part) {
        for (std::size_t i = 0; i < N; ++i) {
            coords_[i] = Complex(real_part[i], imag_part[i]);
        }
    }

    constexpr Complex& operator[](std::size_t i) { return coords_[i]; }
    constexpr const Complex& operator[](std::size_t i) const { return coords_[i]; }
    constexpr std::size_t dimension() const { return N; }

    // Projections onto R^N
    constexpr R<N> realPart() const {
        R<N> res;
        for (std::size_t i = 0; i < N; ++i) res[i] = coords_[i].re();
        return res;
    }

    constexpr R<N> imagPart() const {
        R<N> res;
        for (std::size_t i = 0; i < N; ++i) res[i] = coords_[i].im();
        return res;
    }

    constexpr C conjugate() const {
        C res;
        for (std::size_t i = 0; i < N; ++i) res[i] = coords_[i].conjugate();
        return res;
    }

    // Vector space operations over C
    constexpr C operator+(const C& other) const {
        C res;
        for (std::size_t i = 0; i < N; ++i) res[i] = coords_[i] + other[i];
        return res;
    }

    constexpr C operator-(const C& other) const {
        C res;
        for (std::size_t i = 0; i < N; ++i) res[i] = coords_[i] - other[i];
        return res;
    }

    constexpr C operator-() const {
        C res;
        for (std::size_t i = 0; i < N; ++i) res[i] = -coords_[i];
        return res;
    }

    constexpr C operator*(const Complex& scalar) const {
        C res;
        for (std::size_t i = 0; i < N; ++i) res[i] = coords_[i] * scalar;
        return res;
    }

    std::string toString() const {
        std::ostringstream oss;
        oss << "C" << N << "(";
        for (std::size_t i = 0; i < N; ++i) {
            oss << coords_[i].toString() << (i + 1 < N ? ", " : "");
        }
        oss << ")";
        return oss.str();
    }
};

template <std::size_t N>
constexpr C<N> operator*(const Complex& scalar, const C<N>& v) { return v * scalar; }

using C1 = C<1>;
using C2 = C<2>;
using C3 = C<3>;
using C4 = C<4>;

// ============================================================================
// SERIALIZATION AND VALIDATION CUSTOMS (VorTraits)
// ============================================================================
template <>
struct VorTraits<Complex> {
    static bool validate(const Complex& c) {
        double m = c.modulus().value();
        return !std::isnan(m) && !std::isinf(m);
    }
    static std::vector<uint8_t> toBytes(const Complex& c) {
        std::vector<uint8_t> buf(sizeof(Complex));
        std::memcpy(buf.data(), &c, sizeof(Complex));
        return buf;
    }
    static Complex fromBytes(const std::vector<uint8_t>& buf) {
        Complex c{};
        if (buf.size() >= sizeof(Complex)) std::memcpy(&c, buf.data(), sizeof(Complex));
        return c;
    }
};

template <std::size_t N>
struct VorTraits<C<N>> {
    static bool validate(const C<N>& v) {
        for (std::size_t i = 0; i < N; ++i) {
            if (!VorTraits<Complex>::validate(v[i])) return false;
        }
        return true;
    }
    static std::vector<uint8_t> toBytes(const C<N>& v) {
        std::vector<uint8_t> buf(sizeof(C<N>));
        std::memcpy(buf.data(), &v, sizeof(C<N>));
        return buf;
    }
    static C<N> fromBytes(const std::vector<uint8_t>& buf) {
        C<N> v{};
        if (buf.size() >= sizeof(C<N>)) std::memcpy(&v, buf.data(), sizeof(C<N>));
        return v;
    }
};

inline std::ostream& operator<<(std::ostream& os, const Complex& c) { return os << c.toString(); }

template <std::size_t N>
inline std::ostream& operator<<(std::ostream& os, const C<N>& v) { return os << v.toString(); }

} // namespace vork
