#include <pybind11/pybind11.h>
#include <pybind11/stl.h>

#include "klib/core/vorcore.hpp"
#include "klib/db/vordb.hpp"
#include "klib/fs/vault.hpp"
#include "klib/math/space.hpp"
#include "klib/sys/moment.hpp"

namespace py = pybind11;
using namespace klib;

namespace {

// Helper para convertir VorCelda a objeto nativo de Python
py::object celdaAPython(const VorCelda& celda) {
    return std::visit([](const auto& v) -> py::object {
        using T = std::decay_t<decltype(v)>;
        if constexpr (std::is_same_v<T, std::vector<uint8_t>>) {
            return py::bytes(reinterpret_cast<const char*>(v.data()), v.size());
        } else {
            return py::cast(v);
        }
    }, celda);
}

// Helper para convertir un objeto de Python a VorCelda
bool pythonACelda(py::handle val, VorCelda& out) {
    // Orden importante: en Python bool hereda de int
    if (py::isinstance<py::bool_>(val)) {
        out = val.cast<bool>();
        return true;
    } else if (py::isinstance<py::int_>(val)) {
        out = val.cast<int64_t>();
        return true;
    } else if (py::isinstance<py::float_>(val)) {
        out = val.cast<double>();
        return true;
    } else if (py::isinstance<py::str>(val)) {
        out = val.cast<std::string>();
        return true;
    } else if (py::isinstance<py::bytes>(val)) {
        std::string raw = val.cast<std::string>();
        out = std::vector<uint8_t>(raw.begin(), raw.end());
        return true;
    } else if (py::isinstance<R3>(val)) {
        out = val.cast<R3>();
        return true;
    } else if (py::isinstance<Moment>(val)) {
        out = val.cast<Moment>();
        return true;
    }
    return false;
}

// Convierte resultados de scanPrefix / scanRange / ultimosN a lista de tuplas (clave, valor, ts_ns)
py::list resultadosAPython(const std::vector<VorDB::ResultadoConsulta>& resultados) {
    py::list lista;
    for (const auto& r : resultados) {
        lista.append(py::make_tuple(
            py::bytes(r.clave),
            celdaAPython(r.valor),
            r.timestamp_ns
        ));
    }
    return lista;
}

} // namespace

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

    // 2.5 Utilidad de claves ordenables Big-Endian
    py::class_<ClaveVortice>(m, "ClaveVortice")
        .def_static("desde_uint64", [](uint64_t id) -> py::bytes {
            return py::bytes(ClaveVortice::desdeUint64(id));
        }, py::arg("id"))
        .def_static("compuesta", [](const std::string& prefijo, uint64_t id) -> py::bytes {
            return py::bytes(ClaveVortice::compuesta(prefijo, id));
        }, py::arg("prefijo"), py::arg("id"));

    // 3. Base de Datos cifrada en RAM Multi-Tabla: VorDB (VORDB002)
    py::class_<VorDB>(m, "VorDB")
        .def(py::init<>())
        // Gestión de tablas
        .def("create_table", &VorDB::createTable, py::arg("tabla"))
        .def("drop_table", &VorDB::dropTable, py::arg("tabla"))
        .def("has_table", &VorDB::hasTable, py::arg("tabla"))
        .def("tables", &VorDB::tables)
        // CRUD con soporte de tabla opcional (retrocompatible con llamadas de 2 args)
        .def("put", [](VorDB& self, const std::string& clave, py::object val,
                       PuertoEntrada puerto, const std::string& tabla) -> bool {
            VorCelda celda;
            if (!pythonACelda(val, celda)) return false;
            return self.put(tabla, clave, celda, puerto);
        }, py::arg("clave"), py::arg("valor"),
           py::arg("puerto") = PuertoEntrada::PythonIn,
           py::arg("tabla") = std::string(VorDB::TABLA_DEFAULT),
           "Inserta o actualiza un registro cifrado en VorDB")
        .def("get", [](const VorDB& self, const std::string& clave,
                       PuertoSalida puerto, const std::string& tabla) -> py::object {
            VorCelda celda;
            if (!self.get(tabla, clave, celda, puerto)) return py::none();
            return celdaAPython(celda);
        }, py::arg("clave"),
           py::arg("puerto") = PuertoSalida::PythonOut,
           py::arg("tabla") = std::string(VorDB::TABLA_DEFAULT),
           "Recupera y descifra el valor asociado a la clave (o None)")
        .def("erase", [](VorDB& self, const std::string& clave, const std::string& tabla) -> bool {
            return self.erase(tabla, clave);
        }, py::arg("clave"), py::arg("tabla") = std::string(VorDB::TABLA_DEFAULT))
        .def("clear", &VorDB::clear)
        .def("contains", [](const VorDB& self, const std::string& clave, const std::string& tabla) -> bool {
            return self.contains(clave, tabla);
        }, py::arg("clave"), py::arg("tabla") = std::string(VorDB::TABLA_DEFAULT))
        .def("keys", [](const VorDB& self, const std::string& tabla) {
            return self.keys(tabla);
        }, py::arg("tabla") = std::string(VorDB::TABLA_DEFAULT))
        .def("size", [](const VorDB& self, const std::string& tabla) {
            return self.size(tabla);
        }, py::arg("tabla") = std::string(VorDB::TABLA_DEFAULT))
        .def("total_records", &VorDB::totalRecords)
        // Consultas por prefijo, rango y eje cronológico
        .def("scan_prefix", [](const VorDB& self, const std::string& prefijo,
                               std::size_t limite, PuertoSalida puerto, const std::string& tabla) {
            return resultadosAPython(self.scanPrefix(tabla, prefijo, limite, puerto));
        }, py::arg("prefijo"),
           py::arg("limite") = 0,
           py::arg("puerto") = PuertoSalida::PythonOut,
           py::arg("tabla") = std::string(VorDB::TABLA_DEFAULT))
        .def("scan_range", [](const VorDB& self, const std::string& inicio, const std::string& fin,
                              std::size_t limite, PuertoSalida puerto, const std::string& tabla) {
            return resultadosAPython(self.scanRange(tabla, inicio, fin, limite, puerto));
        }, py::arg("inicio"), py::arg("fin") = "",
           py::arg("limite") = 0,
           py::arg("puerto") = PuertoSalida::PythonOut,
           py::arg("tabla") = std::string(VorDB::TABLA_DEFAULT))
        .def("ultimos_n", [](const VorDB& self, std::size_t n,
                             PuertoSalida puerto, const std::string& tabla) {
            return resultadosAPython(self.ultimosN(tabla, n, puerto));
        }, py::arg("n"),
           py::arg("puerto") = PuertoSalida::PythonOut,
           py::arg("tabla") = std::string(VorDB::TABLA_DEFAULT))
        // Métodos mágicos de Python
        .def("__len__", [](const VorDB& self) { return self.totalRecords(); })
        .def("__contains__", [](const VorDB& self, const std::string& clave) {
            return self.contains(clave, VorDB::TABLA_DEFAULT);
        })
        // Serialización VORDB002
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
