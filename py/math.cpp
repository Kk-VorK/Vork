#include <pybind11/pybind11.h>
#include <pybind11/operators.h>
#include <pybind11/functional.h>
#include <pybind11/stl.h>
#include <pybind11/complex.h>

#include <vork/math/space.hpp>
#include <vork/math/time.hpp>
#ifdef VORK_ENABLE_MATH
#include <vork/math/analysis.hpp>
#endif

namespace py = pybind11;

// Helper to cleanly register R<N> in any dimension
template <std::size_t N>
void bind_rn(py::module_& m, const char* name) {
    py::class_<vork::R<N>>(m, name)
        .def(py::init<>())
        .def("dimension", &vork::R<N>::dimension)
        .def("__getitem__", [](const vork::R<N>& v, std::size_t i) {
            if (i >= N) throw py::index_error();
            return v[i].value();
        })
        .def("__setitem__", [](vork::R<N>& v, std::size_t i, double val) {
            if (i >= N) throw py::index_error();
            v[i] = vork::Real(val);
        })
        .def(py::self + py::self)
        .def(py::self - py::self)
        .def(-py::self)
        .def("scale", [](const vork::R<N>& v, double s) { return v * vork::Real(s); })
        .def("dot", [](const vork::R<N>& a, const vork::R<N>& b) { return a.dot(b).value(); })
        .def("norm", [](const vork::R<N>& v) { return v.norm().value(); })
        .def("normalized", &vork::R<N>::normalized)
        .def("__str__", &vork::R<N>::toString);
}

#ifdef VORK_ENABLE_MATH
// Helper to register VectorField<N> and FieldAnalyzer<N>
template <std::size_t N>
void bind_field_analysis(py::module_& m, const char* vf_name, const char* cp_name, const char* analyzer_name) {
    py::class_<vork::VectorField<N>>(m, vf_name)
        .def(py::init([](std::function<vork::R<N>(const vork::R<N>&)> f) {
            return vork::VectorField<N>(std::move(f));
        }))
        .def("__call__", &vork::VectorField<N>::operator())
        .def("divergence", [](const vork::VectorField<N>& vf, const vork::R<N>& x) {
            return vf.divergence(x).value();
        });

    py::class_<vork::CriticalPoint<N>>(m, cp_name)
        .def_readonly("position", &vork::CriticalPoint<N>::position)
        .def_readonly("type", &vork::CriticalPoint<N>::type)
        .def_readonly("eigenvalues", &vork::CriticalPoint<N>::eigenvalues)
        .def("__str__", &vork::CriticalPoint<N>::summary);

    py::class_<vork::FieldAnalyzer<N>>(m, analyzer_name)
        .def_static("classify", &vork::FieldAnalyzer<N>::classify,
                    py::arg("field"), py::arg("x"), py::arg("tol") = 1e-6)
        .def_static("find_critical_point", &vork::FieldAnalyzer<N>::findCriticalPoint,
                    py::arg("field"), py::arg("guess"), py::arg("max_iter") = 60, py::arg("tol") = 1e-8);
}
#endif

void init_math_bindings(py::module_& m) {
    m.doc() = "C++20 library for R^N Spaces, Vector Fields and Topological Analysis";

    // R2 and R3 spaces with constructors and direct accessors
    bind_rn<2>(m, "R2");
    m.attr("R2").cast<py::class_<vork::R2>>()
        .def(py::init<double, double>(), py::arg("x"), py::arg("y"))
        .def_property_readonly("x", [](const vork::R2& v) { return v.x().value(); })
        .def_property_readonly("y", [](const vork::R2& v) { return v.y().value(); });

    bind_rn<3>(m, "R3");
    m.attr("R3").cast<py::class_<vork::R3>>()
        .def(py::init<double, double, double>(), py::arg("x"), py::arg("y"), py::arg("z"))
        .def_property_readonly("x", [](const vork::R3& v) { return v.x().value(); })
        .def_property_readonly("y", [](const vork::R3& v) { return v.y().value(); })
        .def_property_readonly("z", [](const vork::R3& v) { return v.z().value(); })
        .def("cross", &vork::R3::cross);

    // Cyclic Tau phase and SpacetimePoint<3> manifold
    py::class_<vork::Tau>(m, "Tau")
        .def(py::init<>())
        .def(py::init([](double rad) { return vork::Tau(vork::Real(rad)); }), py::arg("rad"))
        .def_property_readonly("value", [](const vork::Tau& t) { return t.value().value(); })
        .def("cos", [](const vork::Tau& t) { return t.cos().value(); })
        .def("sin", [](const vork::Tau& t) { return t.sin().value(); })
        .def(py::self + py::self)
        .def("__str__", &vork::Tau::toString);

    py::class_<vork::SpacetimePoint<3>>(m, "SpacetimePoint")
        .def(py::init([](vork::R3 r, double t, vork::Tau tau) {
            return vork::SpacetimePoint<3>(r, vork::Real(t), tau);
        }), py::arg("r"), py::arg("t"), py::arg("tau"))
        .def_readwrite("r", &vork::SpacetimePoint<3>::r)
        .def_property_readonly("t", [](const vork::SpacetimePoint<3>& p) { return p.time.tx().value(); })
        .def_property_readonly("tau", [](const vork::SpacetimePoint<3>& p) { return p.time.phase(); })
        .def("__str__", &vork::SpacetimePoint<3>::toString);

#ifdef VORK_ENABLE_MATH
    // Critical point types
    py::enum_<vork::CriticalPointType>(m, "CriticalPointType")
        .value("Sink", vork::CriticalPointType::Sink)
        .value("Source", vork::CriticalPointType::Source)
        .value("Saddle", vork::CriticalPointType::Saddle)
        .value("StableFocus", vork::CriticalPointType::StableFocus)
        .value("UnstableFocus", vork::CriticalPointType::UnstableFocus)
        .value("Center", vork::CriticalPointType::Center)
        .value("Degenerate", vork::CriticalPointType::Degenerate)
        .value("Singularity", vork::CriticalPointType::Singularity);

    // Vector fields and analyzers for R2 and R3
    bind_field_analysis<2>(m, "VectorField2", "CriticalPoint2", "FieldAnalyzer2");
    bind_field_analysis<3>(m, "VectorField3", "CriticalPoint3", "FieldAnalyzer3");

    // Adds the R3-only curl operator
    m.attr("VectorField3").cast<py::class_<vork::VectorField<3>>>()
        .def("curl", [](const vork::VectorField<3>& vf, const vork::R3& x) {
            return vf.curl(x);
        });
#endif
}
