#pragma once

// ============================================================================
// VORK::MATH - MASTER HEADER FOR THE MATHEMATICS ECOSYSTEM (C++23)
// ============================================================================
// Usage: #include <vork/math.hpp>
// ============================================================================

// --- LAYER 1: Fundamental Fields, Vector Spaces and Base Manifolds ---
#include <vork/math/space.hpp>              // Real, R<N>
#include <vork/math/time.hpp>               // Tau, Time<M>, SpacetimePoint<N, M>
#include <vork/math/complex.hpp>            // Complex, C<N>, complexification of R<N>

// --- LAYER 2: Group Theory and Continuous Symmetries ---
#include <vork/math/groups.hpp>             // GroupElement concept, Cyclic<N> (Z_N), Permutation<N> (S_N)
#include <vork/math/lie.hpp>                // U(1), SO(2), SU(2), SO(3), so(3) algebra, Lorentz SO+(1,3)

// --- LAYER 3: Differential Calculus, Multilinear Algebra and Riemannian Geometry ---
#include <vork/math/fields.hpp>             // Field<M,N>, gradient, divergence, curl, trajectories
#include <vork/math/tensors.hpp>            // Tensor<N, Rank>, tensor product, contraction, Levi-Civita
#include <vork/math/manifolds.hpp>          // RiemannianManifold<N>, metric, Christoffel, Riemann, geodesics

// --- LAYER 4: Functional Analysis, Hilbert Spaces and Fourier ---
#include <vork/math/hilbert.hpp>            // Hilbert<N>, Gram-Schmidt, LinearOperator, L2Function, Fourier, DFT
#include <vork/math/analyzer.hpp>           // HilbertAnalyzer<N>, operator classification and spectrum (Eigen)

// --- LAYER 5: Dynamical Systems, ODEs, Optimization and Variational Calculus ---
#include <vork/math/analysis.hpp>           // FieldAnalyzer<N>, Jacobian and topological critical points (Eigen)
#include <vork/math/ode.hpp>                // ODESolver<N>: Euler, RK4, adaptive RK45, Velocity Verlet
#include <vork/math/dynamics.hpp>           // DynamicalSystem<N>, orbits, Lyapunov, Poincare, HamiltonianSystem
#include <vork/math/optimization.hpp>       // Optimizer<N>, Hessian matrix, Armijo, multidimensional Newton
#include <vork/math/variational.hpp>        // LagrangianSystem<N>, action S[gamma], Legendre, Euler-Lagrange

// --- LAYER 6: Fractal Geometry, Probability, Statistics and Stochastic Processes ---
#include <vork/math/fractal.hpp>            // ComplexFractal, IteratedFunctionSystem, FractalDimension<N>
#include <vork/math/probability.hpp>        // Statistics, distributions, Monte Carlo, SDEs, MarkovChain<N>

namespace vork::math {
    inline constexpr const char* VERSION = "1.0.0";
} // namespace vork::math
