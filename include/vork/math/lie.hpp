#pragma once
#include <vork/math/groups.hpp>
#include <vork/math/space.hpp>
#include "time.hpp"
#include <vork/math/complex.hpp>
#include <Eigen/Dense>
#include <cmath>
#include <complex>
#include <format>
#include <stdexcept>
#include <string>

namespace vork {

// ============================================================================
// 1. UNITARY GROUP U(1): Continuous phase symmetry (wrapping of Tau)
// ============================================================================
class U1 {
private:
    Tau phase_{};

public:
    U1() = default;
    explicit U1(Tau tau) : phase_(tau) {}
    explicit U1(Real rad) : phase_(rad) {}

    static U1 identity() { return U1(Tau(Real(0.0))); }
    U1 operator*(const U1& other) const { return U1(phase_ + other.phase_); }
    U1 inverse() const { return U1(Tau(Real(-phase_.value().value()))); }

    Complex toComplex() const { return Complex(phase_.cos(), phase_.sin()); }
    Tau phase() const { return phase_; }

    // Action on a complex number z -> e^(i*tau) * z
    Complex actOn(const Complex& z) const { return toComplex() * z; }

    bool operator==(const U1& other) const {
        return phase_.value().approxEqual(other.phase_.value(), 1e-10);
    }

    std::string toString() const { return std::format("U(1)[{}]", phase_.toString()); }
};

// ============================================================================
// 2. SPECIAL ORTHOGONAL GROUP SO(2): Rotations in the plane R^2
// ============================================================================
class SO2 {
private:
    Tau angle_{};

public:
    SO2() = default;
    explicit SO2(Tau theta) : angle_(theta) {}
    explicit SO2(Real rad) : angle_(rad) {}

    static SO2 identity() { return SO2(Real(0.0)); }
    SO2 operator*(const SO2& other) const { return SO2(angle_ + other.angle_); }
    SO2 inverse() const { return SO2(Tau(Real(-angle_.value().value()))); }

    // Action on a vector v in R^2
    R<2> actOn(const R<2>& v) const {
        Real c = angle_.cos();
        Real s = angle_.sin();
        return R<2>(c * v.x() - s * v.y(), s * v.x() + c * v.y());
    }

    bool operator==(const SO2& other) const {
        return angle_.value().approxEqual(other.angle_.value(), 1e-10);
    }

    std::string toString() const { return std::format("SO(2)[{}]", angle_.toString()); }
};

// ============================================================================
// 3. SU(2) GROUP / UNIT QUATERNIONS: Spinors and 3D Rotations
// ============================================================================
class SU2 {
private:
    // q = w + x*i + y*j + z*k, with |q|^2 = w^2 + x^2 + y^2 + z^2 = 1
    Real w_{1.0}, x_{0.0}, y_{0.0}, z_{0.0};

public:
    constexpr SU2() = default;

    // Constructs from a unit axis n in R^3 and angle theta: q = cos(theta/2) + sin(theta/2)*(n.sigma)
    static SU2 fromAxisAngle(const R<3>& axis, Real theta) {
        R<3> n = axis.normalized();
        double half = 0.5 * theta.value();
        double s = std::sin(half);
        SU2 q;
        q.w_ = Real(std::cos(half));
        q.x_ = Real(n.x().value() * s);
        q.y_ = Real(n.y().value() * s);
        q.z_ = Real(n.z().value() * s);
        return q;
    }

    static constexpr SU2 identity() { return SU2(); }

    // Hamilton product (non-commutative)
    constexpr SU2 operator*(const SU2& r) const {
        SU2 res;
        res.w_ = w_ * r.w_ - x_ * r.x_ - y_ * r.y_ - z_ * r.z_;
        res.x_ = w_ * r.x_ + x_ * r.w_ + y_ * r.z_ - z_ * r.y_;
        res.y_ = w_ * r.y_ - x_ * r.z_ + y_ * r.w_ + z_ * r.x_;
        res.z_ = w_ * r.z_ + x_ * r.y_ - y_ * r.x_ + z_ * r.w_;
        return res;
    }

    // Inverse in SU(2) is the conjugate q* (since |q| = 1)
    constexpr SU2 inverse() const {
        SU2 inv;
        inv.w_ = w_;
        inv.x_ = -x_;
        inv.y_ = -y_;
        inv.z_ = -z_;
        return inv;
    }

    // Adjoint action on R^3: v' = q * v * q^-1 (rotation in 3D)
    constexpr R<3> rotate(const R<3>& v) const {
        SU2 p;
        p.w_ = Real(0.0); p.x_ = v.x(); p.y_ = v.y(); p.z_ = v.z();
        SU2 res = (*this) * p * inverse();
        return R<3>(res.x_, res.y_, res.z_);
    }

    // Complex 2x2 matrix representation in C^2 (Pauli matrices)
    Eigen::Matrix2cd toMatrix() const {
        Eigen::Matrix2cd U;
        U(0, 0) = std::complex<double>(w_.value(), -z_.value());
        U(0, 1) = std::complex<double>(-y_.value(), -x_.value());
        U(1, 0) = std::complex<double>(y_.value(), -x_.value());
        U(1, 1) = std::complex<double>(w_.value(), z_.value());
        return U;
    }

    constexpr bool operator==(const SU2& o) const {
        return w_.approxEqual(o.w_, 1e-9) && x_.approxEqual(o.x_, 1e-9) &&
               y_.approxEqual(o.y_, 1e-9) && z_.approxEqual(o.z_, 1e-9);
    }

    std::string toString() const {
        return std::format("SU(2)[{:.4f} + {:.4f}i + {:.4f}j + {:.4f}k]",
                           w_.value(), x_.value(), y_.value(), z_.value());
    }
};

// ============================================================================
// 4. LIE ALGEBRA so(3) AND GROUP SO(3): Exponential Map (Rodrigues' formula)
// ============================================================================
struct so3_Algebra {
    R<3> omega; // Angular velocity vector / infinitesimal generator

    // Lie bracket [X, Y] in so(3) is isomorphic to the cross product in R^3
    static constexpr so3_Algebra bracket(const so3_Algebra& X, const so3_Algebra& Y) {
        return so3_Algebra{X.omega.cross(Y.omega)};
    }

    // Associated antisymmetric 3x3 matrix (hat operator: omega^)
    Eigen::Matrix3d toHatMatrix() const {
        Eigen::Matrix3d W;
        W << 0.0, -omega.z().value(), omega.y().value(),
             omega.z().value(), 0.0, -omega.x().value(),
             -omega.y().value(), omega.x().value(), 0.0;
        return W;
    }
};

class SO3 {
private:
    Eigen::Matrix3d R_mat_{Eigen::Matrix3d::Identity()};

public:
    SO3() = default;
    explicit SO3(const Eigen::Matrix3d& mat) : R_mat_(mat) {}

    static SO3 identity() { return SO3(); }

    SO3 operator*(const SO3& other) const { return SO3(R_mat_ * other.R_mat_); }
    SO3 inverse() const { return SO3(R_mat_.transpose()); }

    // Exponential map from so(3) to SO(3) via Rodrigues' formula
    static SO3 exp(const so3_Algebra& X) {
        double theta = X.omega.norm().value();
        Eigen::Matrix3d I = Eigen::Matrix3d::Identity();
        if (theta < 1e-12) return SO3(I);

        Eigen::Matrix3d K = X.toHatMatrix() / theta;
        Eigen::Matrix3d rot = I + std::sin(theta) * K + (1.0 - std::cos(theta)) * (K * K);
        return SO3(rot);
    }

    // Action on a vector v in R^3
    R<3> actOn(const R<3>& v) const {
        Eigen::Vector3d vec(v.x().value(), v.y().value(), v.z().value());
        Eigen::Vector3d res = R_mat_ * vec;
        return R<3>(res.x(), res.y(), res.z());
    }

    const Eigen::Matrix3d& matrix() const { return R_mat_; }

    bool operator==(const SO3& other) const {
        return (R_mat_ - other.R_mat_).norm() < 1e-9;
    }

    std::string toString() const { return "SO(3)[3x3 Matrix]"; }
};

// ============================================================================
// 5. RESTRICTED LORENTZ GROUP SO+(1, 3): Boosts in SpacetimePoint<3>
// ============================================================================
class LorentzBoost {
private:
    Eigen::Matrix4d Lambda_{Eigen::Matrix4d::Identity()};

public:
    LorentzBoost() = default;
    explicit LorentzBoost(const Eigen::Matrix4d& mat) : Lambda_(mat) {}

    static LorentzBoost identity() { return LorentzBoost(); }

    LorentzBoost operator*(const LorentzBoost& other) const {
        return LorentzBoost(Lambda_ * other.Lambda_);
    }

    LorentzBoost inverse() const {
        return LorentzBoost(Lambda_.inverse());
    }

    // Constructs a relativistic boost for velocity beta = v/c (with |beta| < 1)
    static LorentzBoost fromBeta(const R<3>& beta) {
        double b2 = beta.dot(beta).value();
        if (b2 >= 1.0) {
            throw std::domain_error("Causal violation in Lorentz boost: |beta| = v/c must be less than 1");
        }

        double gamma = 1.0 / std::sqrt(1.0 - b2);
        Eigen::Matrix4d mat = Eigen::Matrix4d::Identity();
        mat(0, 0) = gamma;

        if (b2 > 0.0) {
            double factor = (gamma - 1.0) / b2;
            for (std::size_t i = 0; i < 3; ++i) {
                double bi = beta[i].value();
                mat(0, i + 1) = -gamma * bi;
                mat(i + 1, 0) = -gamma * bi;
                for (std::size_t j = 0; j < 3; ++j) {
                    mat(i + 1, j + 1) += factor * bi * beta[j].value();
                }
            }
        }
        return LorentzBoost(mat);
    }

    // Applies the Lorentz transformation preserving the interval c^2*t_x^2 - ||r||^2
    SpacetimePoint<3> actOn(const SpacetimePoint<3>& p, double c = 1.0) const {
        Eigen::Vector4d x4(c * p.time.tx().value(), p.r.x().value(), p.r.y().value(), p.r.z().value());
        Eigen::Vector4d x4_prime = Lambda_ * x4;

        Real t_prime(x4_prime[0] / c);
        R<3> r_prime(x4_prime[1], x4_prime[2], x4_prime[3]);
        R<3> time_vec(t_prime, p.time.ty(), p.time.tz());
        return SpacetimePoint<3>(r_prime, Time<3>(time_vec, p.time.phase()));
    }

    bool operator==(const LorentzBoost& other) const {
        return (Lambda_ - other.Lambda_).norm() < 1e-9;
    }
};

// Compile-time verification that all Lie groups satisfy GroupElement
static_assert(GroupElement<U1>);
static_assert(GroupElement<SO2>);
static_assert(GroupElement<SU2>);
static_assert(GroupElement<SO3>);
static_assert(GroupElement<LorentzBoost>);

} // namespace vork
