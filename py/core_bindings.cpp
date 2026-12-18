#include <pybind11/pybind11.h>
#include <pybind11/stl.h>

#include "klib/core/vorcore.hpp"
#include "klib/math/space.hpp"
#include "klib/sys/moment.hpp"

namespace py = pybind11;
using namespace klib;

// Función auxiliar genérica para registrar cualquier VorticeDato<T> en Python
template <VortexCompatible T>
void registrarVortice(py::module_& m, const char* nombre_clase) {
    py::class_<VorticeDato<T>>(m, nombre_clase)
        .def(py::init<>())
        .def(py::init<const T&>(), py::arg("inicial"))
        .def("setter", &VorticeDato<T>::setter,
             py::arg("dato"), py::arg("puerto") = PuertoEntrada::PythonIn,
             "Ingresa, valida en Aduana y cifra el dato en RAM")
        .def("getter", [](const VorticeDato<T>& self, PuertoSalida puerto) -> py::object {
            T salida{};
            if (self.getter(salida, puerto)) {
                return py::cast(salida);
            }
            return py::none();
        }, py::arg("puerto") = PuertoSalida::PythonOut,
           "Descifra, verifica integridad y devuelve el dato (o None si es invalido)")
        .def("ingestar_binario", [](VorticeDato<T>& self, const std::string& raw_bytes, PuertoEntrada puerto) {
            std::vector<uint8_t> vec(raw_bytes.begin(), raw_bytes.end());
            return self.ingestarBinario(vec, puerto);
        }, py::arg("datos_bytes"), py::arg("puerto") = PuertoEntrada::PythonIn)
        .def("exportar_binario", [](const VorticeDato<T>& self, PuertoSalida puerto) -> py::bytes {
            auto vec = self.exportarBinario(puerto);
            return py::bytes(reinterpret_cast<const char*>(vec.data()), vec.size());
        }, py::arg("puerto") = PuertoSalida::PythonOut)
        .def("anulacion_nucleo", &VorticeDato<T>::anulacionNucleo,
             "Sobrescribe la RAM cifrada con ceros (Nuller)")
        .def("destructor_seguro", &VorticeDato<T>::destructorSeguro,
             "Destruye el vortice y limpia telemetria (Polo Sur)")
        .def_property_readonly("es_valido", &VorticeDato<T>::esValido)
        .def_property_readonly("nodo_actual", &VorticeDato<T>::nodoActual)
        .def_property_readonly("bytes_en_ram", &VorticeDato<T>::bytesEnRAM)
        .def_property_readonly("telemetria_tablero", &VorticeDato<T>::telemetriaTablero);
}

// Función de enlace que puedes llamar desde tu módulo principal PYBIND11_MODULE
void init_core_bindings(py::module_& m) {
    // 1. Enums de Geometría 3D y Macro-Tablero 3x3
    py::enum_<NodoBipiramide>(m, "NodoBipiramide")
        .value("Constructor", NodoBipiramide::Constructor)
        .value("Nuller", NodoBipiramide::Nuller)
        .value("Setter", NodoBipiramide::Setter)
        .value("Aduana", NodoBipiramide::Aduana)
        .value("Getter", NodoBipiramide::Getter)
        .value("Destructor", NodoBipiramide::Destructor);

    py::enum_<PuertoEntrada>(m, "PuertoEntrada")
        .value("IngestaBinaria", PuertoEntrada::IngestaBinaria)
        .value("Lector", PuertoEntrada::Lector)
        .value("PythonIn", PuertoEntrada::PythonIn)
        .value("Digitor", PuertoEntrada::Digitor);

    py::enum_<PuertoSalida>(m, "PuertoSalida")
        .value("Visor", PuertoSalida::Visor)
        .value("PythonOut", PuertoSalida::PythonOut)
        .value("Impresor", PuertoSalida::Impresor)
        .value("ExportacionAuditoria", PuertoSalida::ExportacionAuditoria);

    // 2. Tipos primitivos y contenedores estándar protegidos por VorCore
    registrarVortice<double>(m, "VorticeDouble");
    registrarVortice<std::string>(m, "VorticeString");
    registrarVortice<std::vector<double>>(m, "VorticeVectorDouble");

    // 3. Integración directa con klib::math y klib::sys
    registrarVortice<R3>(m, "VorticeR3");
    registrarVortice<SpacetimePoint<3>>(m, "VorticeSpacetime");
    registrarVortice<Moment>(m, "VorticeMoment");
}

PYBIND11_MODULE(klib_core, m) {
    m.doc() = "Nucleo cifrado y geometrico VorCore para klib";
    init_core_bindings(m);
}
