#include <pybind11/pybind11.h>
#include <pybind11/stl.h>

#include "klib/core/memguard.hpp"
#include "klib/core/vor.hpp"
#include "klib/db/vordb.hpp"
#include "klib/fs/vault.hpp"
#include "klib/ipc/client.hpp"
#include "klib/math/space.hpp"
#include "klib/sys/moment.hpp"

namespace py = pybind11;
using namespace klib;

namespace {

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

bool pythonACelda(py::handle val, VorCelda& out) {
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

    // 1.5 Telemetría de seguridad en RAM (local y remota)
    py::class_<seguridad::TelemetriaMemoria>(m, "TelemetriaMemoria")
        .def_readonly("tamano_pagina_bytes", &seguridad::TelemetriaMemoria::tamano_pagina_bytes)
        .def_readonly("bloques_anclados_mlock", &seguridad::TelemetriaMemoria::bloques_anclados_mlock)
        .def_readonly("bloques_excluidos_dump", &seguridad::TelemetriaMemoria::bloques_excluidos_dump)
        .def_readonly("degradaciones_mlock", &seguridad::TelemetriaMemoria::degradaciones_mlock);

    py::class_<ipc::TelemetriaRemota>(m, "TelemetriaRemota")
        .def_readonly("tamano_pagina_bytes", &ipc::TelemetriaRemota::tamano_pagina_bytes)
        .def_readonly("bloques_anclados_mlock", &ipc::TelemetriaRemota::bloques_anclados_mlock)
        .def_readonly("bloques_excluidos_dump", &ipc::TelemetriaRemota::bloques_excluidos_dump)
        .def_readonly("degradaciones_mlock", &ipc::TelemetriaRemota::degradaciones_mlock)
        .def_readonly("bovedas_activas", &ipc::TelemetriaRemota::bovedas_activas);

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

    // 3. Base de Datos cifrada en RAM Multi-Tabla (Local): VorDB
    py::class_<VorDB>(m, "VorDB")
        .def(py::init<>())
        .def_static("estado_seguridad_ram", &VorDB::estadoSeguridadRAM,
                    "Devuelve la telemetria del blindaje fisico de memoria (mlock / MADV_DONTDUMP)")
        .def("create_table", &VorDB::createTable, py::arg("tabla"))
        .def("drop_table", &VorDB::dropTable, py::arg("tabla"))
        .def("has_table", &VorDB::hasTable, py::arg("tabla"))
        .def("tables", &VorDB::tables)
        .def("put", [](VorDB& self, const std::string& clave, py::object val,
                       PuertoEntrada puerto, const std::string& tabla) -> bool {
            VorCelda celda;
            if (!pythonACelda(val, celda)) return false;
            py::gil_scoped_release release;
            return self.put(tabla, clave, celda, puerto);
        }, py::arg("clave"), py::arg("valor"),
           py::arg("puerto") = PuertoEntrada::PythonIn,
           py::arg("tabla") = std::string(VorDB::TABLA_DEFAULT))
        .def("get", [](const VorDB& self, const std::string& clave,
                       PuertoSalida puerto, const std::string& tabla) -> py::object {
            VorCelda celda;
            bool ok = false;
            {
                py::gil_scoped_release release;
                ok = self.get(tabla, clave, celda, puerto);
            }
            if (!ok) return py::none();
            return celdaAPython(celda);
        }, py::arg("clave"),
           py::arg("puerto") = PuertoSalida::PythonOut,
           py::arg("tabla") = std::string(VorDB::TABLA_DEFAULT))
        .def("erase", [](VorDB& self, const std::string& clave, const std::string& tabla) -> bool {
            py::gil_scoped_release release;
            return self.erase(tabla, clave);
        }, py::arg("clave"), py::arg("tabla") = std::string(VorDB::TABLA_DEFAULT))
        .def("clear", [](VorDB& self) {
            py::gil_scoped_release release;
            self.clear();
        })
        .def("contains", [](const VorDB& self, const std::string& clave, const std::string& tabla) -> bool {
            py::gil_scoped_release release;
            return self.contains(clave, tabla);
        }, py::arg("clave"), py::arg("tabla") = std::string(VorDB::TABLA_DEFAULT))
        .def("keys", [](const VorDB& self, const std::string& tabla) {
            py::gil_scoped_release release;
            return self.keys(tabla);
        }, py::arg("tabla") = std::string(VorDB::TABLA_DEFAULT))
        .def("size", [](const VorDB& self, const std::string& tabla) {
            py::gil_scoped_release release;
            return self.size(tabla);
        }, py::arg("tabla") = std::string(VorDB::TABLA_DEFAULT))
        .def("total_records", [](const VorDB& self) {
            py::gil_scoped_release release;
            return self.totalRecords();
        })
        .def("scan_prefix", [](const VorDB& self, const std::string& prefijo,
                               std::size_t limite, PuertoSalida puerto, const std::string& tabla) {
            std::vector<VorDB::ResultadoConsulta> res;
            {
                py::gil_scoped_release release;
                res = self.scanPrefix(tabla, prefijo, limite, puerto);
            }
            return resultadosAPython(res);
        }, py::arg("prefijo"), py::arg("limite") = 0,
           py::arg("puerto") = PuertoSalida::PythonOut,
           py::arg("tabla") = std::string(VorDB::TABLA_DEFAULT))
        .def("scan_range", [](const VorDB& self, const std::string& inicio, const std::string& fin,
                              std::size_t limite, PuertoSalida puerto, const std::string& tabla) {
            std::vector<VorDB::ResultadoConsulta> res;
            {
                py::gil_scoped_release release;
                res = self.scanRange(tabla, inicio, fin, limite, puerto);
            }
            return resultadosAPython(res);
        }, py::arg("inicio"), py::arg("fin") = "", py::arg("limite") = 0,
           py::arg("puerto") = PuertoSalida::PythonOut,
           py::arg("tabla") = std::string(VorDB::TABLA_DEFAULT))
        .def("ultimos_n", [](const VorDB& self, std::size_t n,
                             PuertoSalida puerto, const std::string& tabla) {
            std::vector<VorDB::ResultadoConsulta> res;
            {
                py::gil_scoped_release release;
                res = self.ultimosN(tabla, n, puerto);
            }
            return resultadosAPython(res);
        }, py::arg("n"), py::arg("puerto") = PuertoSalida::PythonOut,
           py::arg("tabla") = std::string(VorDB::TABLA_DEFAULT))
        .def("purgar_anteriores_a", [](VorDB& self, int64_t limite_timestamp_ns, const std::string& tabla) {
            py::gil_scoped_release release;
            return self.purgarAnterioresA(tabla, limite_timestamp_ns);
        }, py::arg("limite_timestamp_ns"), py::arg("tabla") = std::string(VorDB::TABLA_DEFAULT))
        .def("purgar_expirados", [](VorDB& self, int64_t ttl_nanosegundos, const std::string& tabla) {
            py::gil_scoped_release release;
            return self.purgarExpirados(tabla, ttl_nanosegundos);
        }, py::arg("ttl_nanosegundos"), py::arg("tabla") = std::string(VorDB::TABLA_DEFAULT))
        .def("__len__", [](const VorDB& self) {
            py::gil_scoped_release release;
            return self.totalRecords();
        })
        .def("__contains__", [](const VorDB& self, const std::string& clave) {
            py::gil_scoped_release release;
            return self.contains(clave, VorDB::TABLA_DEFAULT);
        })
        .def("empaquetar", [](const VorDB& self) -> py::bytes {
            std::vector<uint8_t> vec;
            {
                py::gil_scoped_release release;
                vec = self.empaquetarDB();
            }
            return py::bytes(reinterpret_cast<const char*>(vec.data()), vec.size());
        })
        .def("desempaquetar", [](VorDB& self, const std::string& raw_bytes) -> bool {
            std::vector<uint8_t> vec(raw_bytes.begin(), raw_bytes.end());
            py::gil_scoped_release release;
            return self.desempaquetarDB(vec);
        });

    // 4. Cliente IPC hacia klibd (Unix Domain Socket): VorClient
    py::class_<ipc::VorClient>(m, "VorClient")
        .def(py::init<std::string, std::string>(),
             py::arg("boveda") = "default",
             py::arg("ruta_socket") = "/run/klibd/vortex.sock",
             "Conecta con el demonio klibd para operar sobre una boveda aislada")
        .def_property_readonly("boveda", &ipc::VorClient::boveda)
        .def_property_readonly("ruta_socket", &ipc::VorClient::rutaSocket)
        .def("ping", [](ipc::VorClient& self) {
            py::gil_scoped_release release;
            return self.ping();
        })
        .def("telemetria", [](ipc::VorClient& self) -> py::object {
            ipc::TelemetriaRemota out;
            bool ok = false;
            {
                py::gil_scoped_release release;
                ok = self.telemetria(out);
            }
            if (!ok) return py::none();
            return py::cast(out);
        })
        .def("save_now", [](ipc::VorClient& self) {
            py::gil_scoped_release release;
            return self.saveNow();
        })
        .def("create_table", [](ipc::VorClient& self, const std::string& tabla) {
            py::gil_scoped_release release;
            return self.createTable(tabla);
        }, py::arg("tabla"))
        .def("drop_table", [](ipc::VorClient& self, const std::string& tabla) {
            py::gil_scoped_release release;
            return self.dropTable(tabla);
        }, py::arg("tabla"))
        .def("has_table", [](ipc::VorClient& self, const std::string& tabla) {
            py::gil_scoped_release release;
            return self.hasTable(tabla);
        }, py::arg("tabla"))
        .def("tables", [](ipc::VorClient& self) {
            py::gil_scoped_release release;
            return self.tables();
        })
        .def("put", [](ipc::VorClient& self, const std::string& clave, py::object val,
                       const std::string& tabla) -> bool {
            VorCelda celda;
            if (!pythonACelda(val, celda)) return false;
            py::gil_scoped_release release;
            return self.put(tabla, clave, celda);
        }, py::arg("clave"), py::arg("valor"),
           py::arg("tabla") = std::string(VorDB::TABLA_DEFAULT))
        .def("get", [](ipc::VorClient& self, const std::string& clave,
                       const std::string& tabla) -> py::object {
            VorCelda celda;
            bool ok = false;
            {
                py::gil_scoped_release release;
                ok = self.get(tabla, clave, celda);
            }
            if (!ok) return py::none();
            return celdaAPython(celda);
        }, py::arg("clave"), py::arg("tabla") = std::string(VorDB::TABLA_DEFAULT))
        .def("erase", [](ipc::VorClient& self, const std::string& clave,
                         const std::string& tabla) -> bool {
            py::gil_scoped_release release;
            return self.erase(tabla, clave);
        }, py::arg("clave"), py::arg("tabla") = std::string(VorDB::TABLA_DEFAULT))
        .def("clear", [](ipc::VorClient& self) {
            py::gil_scoped_release release;
            return self.clear();
        })
        .def("contains", [](ipc::VorClient& self, const std::string& clave,
                            const std::string& tabla) -> bool {
            py::gil_scoped_release release;
            return self.contains(clave, tabla);
        }, py::arg("clave"), py::arg("tabla") = std::string(VorDB::TABLA_DEFAULT))
        .def("keys", [](ipc::VorClient& self, const std::string& tabla) {
            py::gil_scoped_release release;
            return self.keys(tabla);
        }, py::arg("tabla") = std::string(VorDB::TABLA_DEFAULT))
        .def("size", [](ipc::VorClient& self, const std::string& tabla) {
            py::gil_scoped_release release;
            return self.size(tabla);
        }, py::arg("tabla") = std::string(VorDB::TABLA_DEFAULT))
        .def("total_records", [](ipc::VorClient& self) {
            py::gil_scoped_release release;
            return self.totalRecords();
        })
        .def("scan_prefix", [](ipc::VorClient& self, const std::string& prefijo,
                               std::size_t limite, const std::string& tabla) {
            std::vector<VorDB::ResultadoConsulta> res;
            {
                py::gil_scoped_release release;
                res = self.scanPrefix(tabla, prefijo, limite);
            }
            return resultadosAPython(res);
        }, py::arg("prefijo"), py::arg("limite") = 0,
           py::arg("tabla") = std::string(VorDB::TABLA_DEFAULT))
        .def("scan_range", [](ipc::VorClient& self, const std::string& inicio, const std::string& fin,
                              std::size_t limite, const std::string& tabla) {
            std::vector<VorDB::ResultadoConsulta> res;
            {
                py::gil_scoped_release release;
                res = self.scanRange(tabla, inicio, fin, limite);
            }
            return resultadosAPython(res);
        }, py::arg("inicio"), py::arg("fin") = "", py::arg("limite") = 0,
           py::arg("tabla") = std::string(VorDB::TABLA_DEFAULT))
        .def("ultimos_n", [](ipc::VorClient& self, std::size_t n, const std::string& tabla) {
            std::vector<VorDB::ResultadoConsulta> res;
            {
                py::gil_scoped_release release;
                res = self.ultimosN(tabla, n);
            }
            return resultadosAPython(res);
        }, py::arg("n"), py::arg("tabla") = std::string(VorDB::TABLA_DEFAULT))
        .def("purgar_anteriores_a", [](ipc::VorClient& self, int64_t limite_timestamp_ns,
                                       const std::string& tabla) {
            py::gil_scoped_release release;
            return self.purgarAnterioresA(tabla, limite_timestamp_ns);
        }, py::arg("limite_timestamp_ns"), py::arg("tabla") = std::string(VorDB::TABLA_DEFAULT))
        .def("__len__", [](ipc::VorClient& self) {
            py::gil_scoped_release release;
            return self.totalRecords();
        })
        .def("__contains__", [](ipc::VorClient& self, const std::string& clave) {
            py::gil_scoped_release release;
            return self.contains(clave, VorDB::TABLA_DEFAULT);
        });

    // 5. Almacenamiento atómico POSIX en archivos .k: KFileVault
    py::class_<fs::KFileVault>(m, "KFileVault")
        .def_static("guardar", [](const VorDB& db, const std::string& ruta) {
            py::gil_scoped_release release;
            return fs::KFileVault::guardarDB(db, ruta);
        }, py::arg("db"), py::arg("ruta"))
        .def_static("cargar", [](VorDB& db, const std::string& ruta) {
            py::gil_scoped_release release;
            return fs::KFileVault::cargarDB(db, ruta);
        }, py::arg("db"), py::arg("ruta"));
}
