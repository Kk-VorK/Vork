#include <pybind11/pybind11.h>
#include <pybind11/stl.h>
#include "klib/sys/instant.hpp"
#include "klib/sys/hardware.hpp"
#include "klib/sys/moment.hpp"

namespace py = pybind11;

void init_sys_bindings(py::module_& m) {
    m.doc() = "Libreria modular C++20: Tiempo, Hardware y Momentos";

    py::class_<klib::Time>(m, "Time")
        .def(py::init<int, int, int>())
        .def_static("from_seconds", &klib::Time::fromSeconds)
        .def_property_readonly("hours", &klib::Time::hours)
        .def_property_readonly("minutes", &klib::Time::minutes)
        .def_property_readonly("seconds", &klib::Time::seconds)
        .def("__str__", &klib::Time::toString);

    py::class_<klib::Date>(m, "Date")
        .def(py::init<int, int, int>())
        .def_property_readonly("day", &klib::Date::day)
        .def_property_readonly("month", &klib::Date::month)
        .def_property_readonly("year", &klib::Date::year)
        .def("__str__", &klib::Date::toString);

    py::class_<klib::Instant, klib::Time, klib::Date>(m, "Instant")
        .def_static("now", &klib::Instant::now, py::arg("label") = "ahora")
        .def_property_readonly("compact", &klib::Instant::compact)
        .def_property_readonly("label", &klib::Instant::label)
        .def("__str__", &klib::Instant::toString);

    py::class_<klib::MemoryInfo>(m, "MemoryInfo")
        .def_readonly("total_mb", &klib::MemoryInfo::total_mb)
        .def_readonly("available_mb", &klib::MemoryInfo::available_mb)
        .def_readonly("used_mb", &klib::MemoryInfo::used_mb)
        .def_readonly("usage_percent", &klib::MemoryInfo::usage_percent);

    py::class_<klib::DiskInfo>(m, "DiskInfo")
        .def_readonly("total_gb", &klib::DiskInfo::total_gb)
        .def_readonly("used_gb", &klib::DiskInfo::used_gb)
        .def_readonly("usage_percent", &klib::DiskInfo::usage_percent);

    py::class_<klib::HardwareMonitor>(m, "HardwareMonitor")
        .def_static("cpu_temperature", &klib::HardwareMonitor::cpuTemperature)
        .def_static("cpu_frequency_mhz", &klib::HardwareMonitor::cpuFrequencyMhz)
        .def_static("memory", &klib::HardwareMonitor::memory)
        .def_static("load_average_1m", &klib::HardwareMonitor::loadAverage1m)
        .def_static("root_disk", &klib::HardwareMonitor::rootDisk)
        .def_static("uptime_formatted", &klib::HardwareMonitor::uptimeFormatted);

    py::class_<klib::Moment>(m, "Moment")
        .def_static("capture", &klib::Moment::capture, py::arg("label") = "snapshot")
        .def_property_readonly("timestamp", &klib::Moment::timestamp)
        .def_property_readonly("cpu_temp", &klib::Moment::cpuTemp)
        .def_property_readonly("cpu_freq_mhz", &klib::Moment::cpuFreqMhz)
        .def_property_readonly("memory", &klib::Moment::memory)
        .def_property_readonly("load_1m", &klib::Moment::load1m)
        .def_property_readonly("disk", &klib::Moment::disk)
        .def_property_readonly("uptime", &klib::Moment::uptime)
        .def("__str__", &klib::Moment::summary);
}
