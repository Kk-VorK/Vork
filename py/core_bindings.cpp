#include <pybind11/pybind11.h>
#include <pybind11/stl.h>

#include "klib/core/vorcore.hpp"
#include "klib/db/vordb.hpp"
#include "klib/fs/vault.hpp"
#include "klib/math/space.hpp"
#include "klib/sys/moment.hpp"

namespace py = pybind11;
using namespace klib;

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

    // 2. Vórtices individuales
    registrarVortice<double>(m, "VorticeDouble");
    registrarVortice<std::string>(m, "VorticeString");
    registrarVortice<std::vector<double>>(m, "VorticeVectorDouble");
    registrarVortice<R3>(m, "VorticeR3");
    registrarVortice<SpacetimePoint<3>>(m, "VorticeSpacetime");
    registrarVortice<Moment>(m, "VorticeMoment");

    // 3. Base de Datos cifrada en RAM: VorDB
    py::class_<VorDB>(m, "VorDB")
        .def(py::init<>())
        .def("put", [](VorDB& self, const std::string& clave, py::object val, PuertoEntrada puerto) -> bool {
            // Orden importante: en Python bool hereda de int, así que comprobamos bool antes que int
            if (py::isinstance<py::bool_>(val)) {
                return self.put(clave, val.cast<bool>(), puerto);
            } else if (py::isinstance<py::int_>(val)) {
                return self.put(clave, val.cast<int64_t>(), puerto);
            } else if (py::isinstance<py::float_>(val)) {
                return self.put(clave, val.cast<double>(), puerto);
            } else if (py::isinstance<py::str>(val)) {
                return self.put(clave, val.cast<std::string>(), puerto);
            } else if (py::isinstance<py::bytes>(val)) {
                std::string raw = val.cast<std::string>();
                std::vector<uint8_t> blob(raw.begin(), raw.end());
                return self.put(clave, blob, puerto);
            } else if (py::isinstance<R3>(val)) {
                return self.put(clave, val.cast<R3>(), puerto);
            } else if (py::isinstance<Moment>(val)) {
                return self.put(clave, val.cast<Moment>(), puerto);
            }
            return false;
        }, py::arg("clave"), py::arg("valor"), py::arg("puerto") = PuertoEntrada::PythonIn,
           "Inserta o actualiza un registro cifrado en VorDB")
        .def("get", [](const VorDB& self, const std::string& clave, PuertoSalida puerto) -> py::object {
            VorCelda celda;
            if (!self.get(clave, celda, puerto)) return py::none();

            return std::visit([](const auto& v) -> py::object {
                using T = std::decay_t<decltype(v)>;
                if constexpr (std::is_same_v<T, std::vector<uint8_t>>) {
                    return py::bytes(reinterpret_cast<const char*>(v.data()), v.size());
                } else {
                    return py::cast(v);
                }
            }, celda);
        }, py::arg("clave"), py::arg("puerto") = PuertoSalida::PythonOut,
           "Recupera y descifra el valor asociado a la clave (o None)")
        .def("erase", &VorDB::erase, py::arg("clave"))
        .def("clear", &VorDB::clear)
        .def("contains", &VorDB::contains, py::arg("clave"))
        .def("keys", &VorDB::keys)
        .def("__len__", &VorDB::size)
        .def("__contains__", &VorDB::contains)
        .def("empaquetar", [](const VorDB& self) -> py::bytes {
            auto vec = self.empaquetarDB();
            return py::bytes(reinterpret_cast<const char*>(vec.data()), vec.size());
        })
        .def("desempaquetar", [](VorDB& self, const std::string& raw_bytes) -> bool {
            std::vector<uint8_t> vec(raw_bytes.begin(), raw_bytes.end());
            return self.desempaquetarDB(vec);
        });

    // 4. Almacenamiento atómico POSIX en archivos .k: KFileVault
    py::class_<fs::KFileVault>(m, "KFileVault")
        .def_static("guardar", &fs::KFileVault::guardarDB,
                    py::arg("db"), py::arg("ruta"),
                    "Guarda la VorDB de forma atomica en un archivo .k (C POSIX + fsync)")
        .def_static("cargar", &fs::KFileVault::cargarDB,
                    py::arg("db"), py::arg("ruta"),
                    "Carga y verifica un archivo .k desde disco hacia VorDB");
}
