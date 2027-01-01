#include <pybind11/pybind11.h>
#include <pybind11/stl.h>

#include "vork/core/memguard.hpp"
#include "vork/core/vor.hpp"
#include "vork/db/vordb.hpp"
#include "vork/fs/vault.hpp"
#include "vork/ipc/client.hpp"
#include "vork/math/space.hpp"
#include "vork/math/time.hpp"
#include "vork/sys/moment.hpp"

namespace py = pybind11;
using namespace vork;

namespace {

py::object cellToPython(const VorCell& cell) {
    return std::visit([](const auto& v) -> py::object {
        using T = std::decay_t<decltype(v)>;
        if constexpr (std::is_same_v<T, std::vector<uint8_t>>) {
            return py::bytes(reinterpret_cast<const char*>(v.data()), v.size());
        } else {
            return py::cast(v);
        }
    }, cell);
}

bool pythonToCell(py::handle val, VorCell& out) {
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

py::list resultsToPython(const std::vector<VorDB::QueryResult>& results) {
    py::list list;
    for (const auto& r : results) {
        list.append(py::make_tuple(
            py::bytes(r.key),
            cellToPython(r.value),
            r.timestamp_ns
        ));
    }
    return list;
}

} // namespace

template <VorCompatible T>
void registerVor(py::module_& m, const char* class_name) {
    py::class_<VorData<T>>(m, class_name)
        .def(py::init<>())
        .def(py::init<const T&>(), py::arg("initial"))
        .def("setter", &VorData<T>::setter,
             py::arg("data"), py::arg("port") = InputPort::PythonIn,
             "Ingests, validates at Customs and encrypts the data in RAM")
        .def("getter", [](const VorData<T>& self, OutputPort port) -> py::object {
            T output{};
            if (self.getter(output, port)) {
                return py::cast(output);
            }
            return py::none();
        }, py::arg("port") = OutputPort::PythonOut,
           "Decrypts, verifies integrity and returns the data (or None if invalid)")
        .def("ingest_binary", [](VorData<T>& self, const std::string& raw_bytes, InputPort port) {
            const auto* data = reinterpret_cast<const uint8_t*>(raw_bytes.data());
            return self.ingestBinary(std::span<const uint8_t>(data, raw_bytes.size()), port);
        }, py::arg("data_bytes"), py::arg("port") = InputPort::PythonIn)
        .def("export_binary", [](const VorData<T>& self, OutputPort port) -> py::bytes {
            auto vec = self.exportBinary(port);
            return py::bytes(reinterpret_cast<const char*>(vec.data()), vec.size());
        }, py::arg("port") = OutputPort::PythonOut)
        .def("clear_core", &VorData<T>::clearCore,
             "Overwrites encrypted RAM with zeros (Nuller)")
        .def("safe_destructor", &VorData<T>::safeDestructor,
             "Destroys the Vor and clears telemetry (South Pole)")
        .def_property_readonly("is_valid", &VorData<T>::isValid)
        .def_property_readonly("current_node", &VorData<T>::currentNode)
        .def_property_readonly("bytes_in_ram", &VorData<T>::bytesInRAM)
        .def_property_readonly("board_telemetry", &VorData<T>::boardTelemetry);
}

void init_core_bindings(py::module_& m) {
    // 1. 3D Geometry and 3x3 Macro-Board enums
    py::enum_<BipyramidNode>(m, "BipyramidNode")
        .value("Constructor", BipyramidNode::Constructor)
        .value("Nuller", BipyramidNode::Nuller)
        .value("Setter", BipyramidNode::Setter)
        .value("Customs", BipyramidNode::Customs)
        .value("Getter", BipyramidNode::Getter)
        .value("Destructor", BipyramidNode::Destructor);

    py::enum_<InputPort>(m, "InputPort")
        .value("IngestBinary", InputPort::IngestBinary)
        .value("Reader", InputPort::Reader)
        .value("PythonIn", InputPort::PythonIn)
        .value("Digitizer", InputPort::Digitizer);

    py::enum_<OutputPort>(m, "OutputPort")
        .value("Viewer", OutputPort::Viewer)
        .value("PythonOut", OutputPort::PythonOut)
        .value("Printer", OutputPort::Printer)
        .value("AuditExport", OutputPort::AuditExport);

    // 1.5 RAM security telemetry (local and remote)
    py::class_<security::MemoryTelemetry>(m, "MemoryTelemetry")
        .def_readonly("page_size_bytes", &security::MemoryTelemetry::page_size_bytes)
        .def_readonly("mlock_locked_blocks", &security::MemoryTelemetry::mlock_locked_blocks)
        .def_readonly("dump_excluded_blocks", &security::MemoryTelemetry::dump_excluded_blocks)
        .def_readonly("mlock_degradations", &security::MemoryTelemetry::mlock_degradations)
        .def_readonly("posix_support_active", &security::MemoryTelemetry::posix_support_active);

    py::class_<ipc::RemoteTelemetry>(m, "RemoteTelemetry")
        .def_readonly("page_size_bytes", &ipc::RemoteTelemetry::page_size_bytes)
        .def_readonly("mlock_locked_blocks", &ipc::RemoteTelemetry::mlock_locked_blocks)
        .def_readonly("dump_excluded_blocks", &ipc::RemoteTelemetry::dump_excluded_blocks)
        .def_readonly("mlock_degradations", &ipc::RemoteTelemetry::mlock_degradations)
        .def_readonly("active_vaults", &ipc::RemoteTelemetry::active_vaults);

    // 2. Individual Vors
    registerVor<double>(m, "VorDouble");
    registerVor<std::string>(m, "VorString");
    registerVor<std::vector<double>>(m, "VorVectorDouble");
    registerVor<R3>(m, "VorR3");
    registerVor<SpacetimePoint<3>>(m, "VorSpacetime");
    registerVor<Moment>(m, "VorMoment");

    // 2.5 Big-Endian sortable key utility
    py::class_<VorKey>(m, "VorKey")
        .def_static("from_uint64", [](uint64_t id) -> py::bytes {
            return py::bytes(VorKey::fromUint64(id));
        }, py::arg("id"))
        .def_static("composite", [](const std::string& prefix, uint64_t id) -> py::bytes {
            return py::bytes(VorKey::composite(prefix, id));
        }, py::arg("prefix"), py::arg("id"));

    // 3. Multi-table encrypted RAM database (local): VorDB
    py::class_<VorDB>(m, "VorDB")
        .def(py::init<>())
        .def_static("ram_security_status", &VorDB::ramSecurityStatus,
                    "Returns physical memory protection telemetry (mlock / MADV_DONTDUMP)")
        .def("create_table", &VorDB::createTable, py::arg("table"))
        .def("drop_table", &VorDB::dropTable, py::arg("table"))
        .def("has_table", &VorDB::hasTable, py::arg("table"))
        .def("tables", &VorDB::tables)
        .def("put", [](VorDB& self, const std::string& key, py::object val,
                       InputPort port, const std::string& table) -> bool {
            VorCell cell;
            if (!pythonToCell(val, cell)) return false;
            py::gil_scoped_release release;
            return self.put(table, key, cell, port);
        }, py::arg("key"), py::arg("value"),
           py::arg("port") = InputPort::PythonIn,
           py::arg("table") = std::string(VorDB::DEFAULT_TABLE))
        .def("get", [](const VorDB& self, const std::string& key,
                       OutputPort port, const std::string& table) -> py::object {
            VorCell cell;
            bool ok = false;
            {
                py::gil_scoped_release release;
                ok = self.get(table, key, cell, port);
            }
            if (!ok) return py::none();
            return cellToPython(cell);
        }, py::arg("key"),
           py::arg("port") = OutputPort::PythonOut,
           py::arg("table") = std::string(VorDB::DEFAULT_TABLE))
        .def("erase", [](VorDB& self, const std::string& key, const std::string& table) -> bool {
            py::gil_scoped_release release;
            return self.erase(table, key);
        }, py::arg("key"), py::arg("table") = std::string(VorDB::DEFAULT_TABLE))
        .def("clear", [](VorDB& self) {
            py::gil_scoped_release release;
            self.clear();
        })
        .def("contains", [](const VorDB& self, const std::string& key, const std::string& table) -> bool {
            py::gil_scoped_release release;
            return self.contains(key, table);
        }, py::arg("key"), py::arg("table") = std::string(VorDB::DEFAULT_TABLE))
        .def("keys", [](const VorDB& self, const std::string& table) {
            py::gil_scoped_release release;
            return self.keys(table);
        }, py::arg("table") = std::string(VorDB::DEFAULT_TABLE))
        .def("size", [](const VorDB& self, const std::string& table) {
            py::gil_scoped_release release;
            return self.size(table);
        }, py::arg("table") = std::string(VorDB::DEFAULT_TABLE))
        .def("total_records", [](const VorDB& self) {
            py::gil_scoped_release release;
            return self.totalRecords();
        })
        .def("scan_prefix", [](const VorDB& self, const std::string& prefix,
                               std::size_t limit, OutputPort port, const std::string& table) {
            std::vector<VorDB::QueryResult> res;
            {
                py::gil_scoped_release release;
                res = self.scanPrefix(table, prefix, limit, port);
            }
            return resultsToPython(res);
        }, py::arg("prefix"), py::arg("limit") = 0,
           py::arg("port") = OutputPort::PythonOut,
           py::arg("table") = std::string(VorDB::DEFAULT_TABLE))
        .def("scan_range", [](const VorDB& self, const std::string& start, const std::string& end,
                              std::size_t limit, OutputPort port, const std::string& table) {
            std::vector<VorDB::QueryResult> res;
            {
                py::gil_scoped_release release;
                res = self.scanRange(table, start, end, limit, port);
            }
            return resultsToPython(res);
        }, py::arg("start"), py::arg("end") = "", py::arg("limit") = 0,
           py::arg("port") = OutputPort::PythonOut,
           py::arg("table") = std::string(VorDB::DEFAULT_TABLE))
        .def("last_n", [](const VorDB& self, std::size_t n,
                          OutputPort port, const std::string& table) {
            std::vector<VorDB::QueryResult> res;
            {
                py::gil_scoped_release release;
                res = self.lastN(table, n, port);
            }
            return resultsToPython(res);
        }, py::arg("n"), py::arg("port") = OutputPort::PythonOut,
           py::arg("table") = std::string(VorDB::DEFAULT_TABLE))
        .def("purge_before", [](VorDB& self, int64_t timestamp_limit_ns, const std::string& table) {
            py::gil_scoped_release release;
            return self.purgeBefore(table, timestamp_limit_ns);
        }, py::arg("timestamp_limit_ns"), py::arg("table") = std::string(VorDB::DEFAULT_TABLE))
        .def("purge_expired", [](VorDB& self, int64_t ttl_seconds, const std::string& table) {
            py::gil_scoped_release release;
            return self.purgeExpired(table, ttl_seconds);
        }, py::arg("ttl_seconds"), py::arg("table") = std::string(VorDB::DEFAULT_TABLE))
        .def("__len__", [](const VorDB& self) {
            py::gil_scoped_release release;
            return self.totalRecords();
        })
        .def("__contains__", [](const VorDB& self, const std::string& key) {
            py::gil_scoped_release release;
            return self.contains(key, VorDB::DEFAULT_TABLE);
        })
        .def("pack", [](const VorDB& self) -> py::bytes {
            std::vector<uint8_t> vec;
            {
                py::gil_scoped_release release;
                vec = self.packDB();
            }
            return py::bytes(reinterpret_cast<const char*>(vec.data()), vec.size());
        })
        .def("unpack", [](VorDB& self, const std::string& raw_bytes) -> bool {
            std::vector<uint8_t> vec(raw_bytes.begin(), raw_bytes.end());
            py::gil_scoped_release release;
            return self.unpackDB(vec);
        });

    // 4. IPC client to vorkd (Unix Domain Socket): VorClient
    py::class_<ipc::VorClient>(m, "VorClient")
        .def(py::init<std::string, std::string>(),
             py::arg("vault") = "default",
             py::arg("socket_path") = "/run/vorkd/vortex.sock",
             "Connects to the vorkd daemon to operate on an isolated vault")
        .def_property_readonly("vault", &ipc::VorClient::vault)
        .def_property_readonly("socket_path", &ipc::VorClient::socketPath)
        .def("ping", [](ipc::VorClient& self) {
            py::gil_scoped_release release;
            return self.ping();
        })
        .def("telemetry", [](ipc::VorClient& self) -> py::object {
            ipc::RemoteTelemetry out;
            bool ok = false;
            {
                py::gil_scoped_release release;
                ok = self.telemetry(out);
            }
            if (!ok) return py::none();
            return py::cast(out);
        })
        .def("save_now", [](ipc::VorClient& self) {
            py::gil_scoped_release release;
            return self.saveNow();
        })
        .def("create_table", [](ipc::VorClient& self, const std::string& table) {
            py::gil_scoped_release release;
            return self.createTable(table);
        }, py::arg("table"))
        .def("drop_table", [](ipc::VorClient& self, const std::string& table) {
            py::gil_scoped_release release;
            return self.dropTable(table);
        }, py::arg("table"))
        .def("has_table", [](ipc::VorClient& self, const std::string& table) {
            py::gil_scoped_release release;
            return self.hasTable(table);
        }, py::arg("table"))
        .def("tables", [](ipc::VorClient& self) {
            py::gil_scoped_release release;
            return self.tables();
        })
        .def("put", [](ipc::VorClient& self, const std::string& key, py::object val,
                       const std::string& table) -> bool {
            VorCell cell;
            if (!pythonToCell(val, cell)) return false;
            py::gil_scoped_release release;
            return self.put(table, key, cell);
        }, py::arg("key"), py::arg("value"),
           py::arg("table") = std::string(VorDB::DEFAULT_TABLE))
        .def("get", [](ipc::VorClient& self, const std::string& key,
                       const std::string& table) -> py::object {
            VorCell cell;
            bool ok = false;
            {
                py::gil_scoped_release release;
                ok = self.get(table, key, cell);
            }
            if (!ok) return py::none();
            return cellToPython(cell);
        }, py::arg("key"), py::arg("table") = std::string(VorDB::DEFAULT_TABLE))
        .def("erase", [](ipc::VorClient& self, const std::string& key,
                         const std::string& table) -> bool {
            py::gil_scoped_release release;
            return self.erase(table, key);
        }, py::arg("key"), py::arg("table") = std::string(VorDB::DEFAULT_TABLE))
        .def("clear", [](ipc::VorClient& self) {
            py::gil_scoped_release release;
            return self.clear();
        })
        .def("contains", [](ipc::VorClient& self, const std::string& key,
                            const std::string& table) -> bool {
            py::gil_scoped_release release;
            return self.contains(key, table);
        }, py::arg("key"), py::arg("table") = std::string(VorDB::DEFAULT_TABLE))
        .def("keys", [](ipc::VorClient& self, const std::string& table) {
            py::gil_scoped_release release;
            return self.keys(table);
        }, py::arg("table") = std::string(VorDB::DEFAULT_TABLE))
        .def("size", [](ipc::VorClient& self, const std::string& table) {
            py::gil_scoped_release release;
            return self.size(table);
        }, py::arg("table") = std::string(VorDB::DEFAULT_TABLE))
        .def("total_records", [](ipc::VorClient& self) {
            py::gil_scoped_release release;
            return self.totalRecords();
        })
        .def("scan_prefix", [](ipc::VorClient& self, const std::string& prefix,
                               std::size_t limit, const std::string& table) {
            std::vector<VorDB::QueryResult> res;
            {
                py::gil_scoped_release release;
                res = self.scanPrefix(table, prefix, limit);
            }
            return resultsToPython(res);
        }, py::arg("prefix"), py::arg("limit") = 0,
           py::arg("table") = std::string(VorDB::DEFAULT_TABLE))
        .def("scan_range", [](ipc::VorClient& self, const std::string& start, const std::string& end,
                              std::size_t limit, const std::string& table) {
            std::vector<VorDB::QueryResult> res;
            {
                py::gil_scoped_release release;
                res = self.scanRange(table, start, end, limit);
            }
            return resultsToPython(res);
        }, py::arg("start"), py::arg("end") = "", py::arg("limit") = 0,
           py::arg("table") = std::string(VorDB::DEFAULT_TABLE))
        .def("last_n", [](ipc::VorClient& self, std::size_t n, const std::string& table) {
            std::vector<VorDB::QueryResult> res;
            {
                py::gil_scoped_release release;
                res = self.lastN(table, n);
            }
            return resultsToPython(res);
        }, py::arg("n"), py::arg("table") = std::string(VorDB::DEFAULT_TABLE))
        .def("purge_before", [](ipc::VorClient& self, int64_t timestamp_limit_ns,
                                const std::string& table) {
            py::gil_scoped_release release;
            return self.purgeBefore(table, timestamp_limit_ns);
        }, py::arg("timestamp_limit_ns"), py::arg("table") = std::string(VorDB::DEFAULT_TABLE))
        .def("__len__", [](ipc::VorClient& self) {
            py::gil_scoped_release release;
            return self.totalRecords();
        })
        .def("__contains__", [](ipc::VorClient& self, const std::string& key) {
            py::gil_scoped_release release;
            return self.contains(key, VorDB::DEFAULT_TABLE);
        });

    // 5. Atomic POSIX storage in .k files: KFileVault
    py::class_<fs::KFileVault>(m, "KFileVault")
        .def_static("save", [](const VorDB& db, const std::string& path) {
            py::gil_scoped_release release;
            return fs::KFileVault::saveDB(db, path);
        }, py::arg("db"), py::arg("path"))
        .def_static("load", [](VorDB& db, const std::string& path) {
            py::gil_scoped_release release;
            return fs::KFileVault::loadDB(db, path);
        }, py::arg("db"), py::arg("path"));
}
