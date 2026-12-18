#include <pybind11/pybind11.h>
#include <pybind11/operators.h>
#include <pybind11/functional.h>
#include <pybind11/stl.h>
#include <pybind11/complex.h>
#include "klib/math/analysis.hpp"

namespace py = pybind11;

// Helper para registrar R<N> de forma limpia en cualquier dimensión
template <std::size_t N>
void bind_rn(py::module_& m, const char* name) {
    py::class_<klib::R<N>>(m, name)
        .def(py::init<>())
        .def("dimension", &klib::R<N>::dimension)
        .def("__getitem__", [](const klib::R<N>& v, std::size_t i) {
            if (i >= N) throw py::index_error();
            return v[i].value();
        })
        .def("__setitem__", [](klib::R<N>& v, std::size_t i, double val) {
            if (i >= N) throw py::index_error();
            v[i] = klib::Real(val);
        })
        .def(py::self + py::self)
        .def(py::self - py::self)
        .def(-py::self)
        .def("scale", [](const klib::R<N>& v, double s) { return v * klib::Real(s); })
        .def("dot", [](const klib::R<N>& a, const klib::R<N>& b) { return a.dot(b).value(); })
        .def("norm", [](const klib::R<N>& v) { return v.norm().value(); })
        .def("normalized", &klib::R<N>::normalized)
        .def("__str__", &klib::R<N>::toString);
}

// Helper para registrar VectorField<N> y FieldAnalyzer<N>
template <std::size_t N>
void bind_field_analysis(py::module_& m, const char* vf_name, const char* cp_name, const char* analyzer_name) {
    py::class_<klib::VectorField<N>>(m, vf_name)
        .def(py::init([](std::function<klib::R<N>(const klib::R<N>&)> f) {
            return klib::VectorField<N>(std::move(f));
        }))
        .def("__call__", &klib::VectorField<N>::operator())
        .def("divergence", [](const klib::VectorField<N>& vf, const klib::R<N>& x) {
            return vf.divergence(x).value();
        });

    py::class_<klib::CriticalPoint<N>>(m, cp_name)
        .def_readonly("position", &klib::CriticalPoint<N>::position)
        .def_readonly("type", &klib::CriticalPoint<N>::type)
        .def_readonly("eigenvalues", &klib::CriticalPoint<N>::eigenvalues)
        .def("__str__", &klib::CriticalPoint<N>::summary);

    py::class_<klib::FieldAnalyzer<N>>(m, analyzer_name)
        .def_static("classify", &klib::FieldAnalyzer<N>::classify,
                    py::arg("field"), py::arg("x"), py::arg("tol") = 1e-6)
        .def_static("find_critical_point", &klib::FieldAnalyzer<N>::findCriticalPoint,
                    py::arg("field"), py::arg("guess"), py::arg("max_iter") = 60, py::arg("tol") = 1e-8);
}

void init_math_bindings(py::module_& m) {
    m.doc() = "Libreria C++20 de Espacios R^N, Campos Vectoriales y Analisis Topologico";

    // Espacios R2 y R3 con sus constructores y accesos directos
    bind_rn<2>(m, "R2");
    m.attr("R2").cast<py::class_<klib::R2>>()
        .def(py::init<double, double>(), py::arg("x"), py::arg("y"))
        .def_property_readonly("x", [](const klib::R2& v) { return v.x().value(); })
        .def_property_readonly("y", [](const klib::R2& v) { return v.y().value(); });

    bind_rn<3>(m, "R3");
    m.attr("R3").cast<py::class_<klib::R3>>()
        .def(py::init<double, double, double>(), py::arg("x"), py::arg("y"), py::arg("z"))
        .def_property_readonly("x", [](const klib::R3& v) { return v.x().value(); })
        .def_property_readonly("y", [](const klib::R3& v) { return v.y().value(); })
        .def_property_readonly("z", [](const klib::R3& v) { return v.z().value(); })
        .def("cross", &klib::R3::cross);

    // Fase cíclica Tau y variedad SpacetimePoint<3>
    py::class_<klib::Tau>(m, "Tau")
        .def(py::init<>())
        .def(py::init([](double rad) { return klib::Tau(klib::Real(rad)); }), py::arg("rad"))
        .def_property_readonly("value", [](const klib::Tau& t) { return t.value().value(); })
        .def("cos", [](const klib::Tau& t) { return t.cos().value(); })
        .def("sin", [](const klib::Tau& t) { return t.sin().value(); })
        .def(py::self + py::self)
        .def("__str__", &klib::Tau::toString);

    py::class_<klib::SpacetimePoint<3>>(m, "SpacetimePoint")
        .def(py::init([](klib::R3 r, double t, klib::Tau tau) {
            return klib::SpacetimePoint<3>(r, klib::Real(t), tau);
        }), py::arg("r"), py::arg("t"), py::arg("tau"))
        .def_readwrite("r", &klib::SpacetimePoint<3>::r)
        .def_property_readonly("t", [](const klib::SpacetimePoint<3>& p) { return p.t.value(); })
        .def_readwrite("tau", &klib::SpacetimePoint<3>::tau)
        .def("__str__", &klib::SpacetimePoint<3>::toString);

    // Tipos de puntos críticos
    py::enum_<klib::CriticalPointType>(m, "CriticalPointType")
        .value("Sink", klib::CriticalPointType::Sink)
        .value("Source", klib::CriticalPointType::Source)
        .value("Saddle", klib::CriticalPointType::Saddle)
        .value("StableFocus", klib::CriticalPointType::StableFocus)
        .value("UnstableFocus", klib::CriticalPointType::UnstableFocus)
        .value("Center", klib::CriticalPointType::Center)
        .value("Degenerate", klib::CriticalPointType::Degenerate)
        .value("Singularity", klib::CriticalPointType::Singularity);

    // Campos vectoriales y analizadores para R2 y R3
    bind_field_analysis<2>(m, "VectorField2", "CriticalPoint2", "FieldAnalyzer2");
    bind_field_analysis<3>(m, "VectorField3", "CriticalPoint3", "FieldAnalyzer3");

    // Añade el rotacional (curl) exclusivo de R3
    m.attr("VectorField3").cast<py::class_<klib::VectorField<3>>>()
        .def("curl", [](const klib::VectorField<3>& vf, const klib::R3& x) {
            return vf.curl(x);
        });
}
