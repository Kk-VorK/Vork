#include <pybind11/pybind11.h>

namespace py = pybind11;

void init_math_bindings(py::module_& m);
void init_sys_bindings(py::module_& m);
void init_core_bindings(py::module_& m);

PYBIND11_MODULE(klib, m) {
    m.doc() = "Biblioteca unificada klib (Math R^N, Sys Telemetry y Core VorCore)";
    init_math_bindings(m);
    init_sys_bindings(m);
    init_core_bindings(m);
}
