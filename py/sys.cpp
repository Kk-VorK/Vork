#include <pybind11/pybind11.h>
#include <pybind11/stl.h>
#include "vork/sys/instant.hpp"
#include "vork/sys/hardware.hpp"
#include "vork/sys/moment.hpp"

namespace py = pybind11;

void init_sys_bindings(py::module_& m) {
    m.doc() = "C++20 modular library: Time, Hardware and Moments";

    py::class_<vork::sys::Time>(m, "Time")
        .def(py::init<int, int, int>())
        .def_static("from_seconds", &vork::sys::Time::fromSeconds)
        .def_property_readonly("hours", &vork::sys::Time::hours)
        .def_property_readonly("minutes", &vork::sys::Time::minutes)
        .def_property_readonly("seconds", &vork::sys::Time::seconds)
        .def("__str__", &vork::sys::Time::toString);

    py::class_<vork::Date>(m, "Date")
        .def(py::init<int, int, int>())
        .def_property_readonly("day", &vork::Date::day)
        .def_property_readonly("month", &vork::Date::month)
        .def_property_readonly("year", &vork::Date::year)
        .def("__str__", &vork::Date::toString);

    py::class_<vork::Instant, vork::sys::Time, vork::Date>(m, "Instant")
        .def_static("now", &vork::Instant::now, py::arg("label") = "now")
        .def_property_readonly("compact", &vork::Instant::compact)
        .def_property_readonly("label", &vork::Instant::label)
        .def("__str__", &vork::Instant::toString);

    py::class_<vork::MemoryInfo>(m, "MemoryInfo")
        .def_readonly("total_mb", &vork::MemoryInfo::total_mb)
        .def_readonly("available_mb", &vork::MemoryInfo::available_mb)
        .def_readonly("used_mb", &vork::MemoryInfo::used_mb)
        .def_readonly("usage_percent", &vork::MemoryInfo::usage_percent);

    py::class_<vork::DiskInfo>(m, "DiskInfo")
        .def_readonly("total_gb", &vork::DiskInfo::total_gb)
        .def_readonly("used_gb", &vork::DiskInfo::used_gb)
        .def_readonly("usage_percent", &vork::DiskInfo::usage_percent);

    py::class_<vork::HardwareMonitor>(m, "HardwareMonitor")
        .def_static("cpu_temperature", &vork::HardwareMonitor::cpuTemperature)
        .def_static("cpu_frequency_mhz", &vork::HardwareMonitor::cpuFrequencyMhz)
        .def_static("memory", &vork::HardwareMonitor::memory)
        .def_static("load_average_1m", &vork::HardwareMonitor::loadAverage1m)
        .def_static("root_disk", &vork::HardwareMonitor::rootDisk)
        .def_static("uptime_formatted", &vork::HardwareMonitor::uptimeFormatted);

    py::class_<vork::Moment>(m, "Moment")
        .def_static("capture", &vork::Moment::capture, py::arg("label") = "snapshot")
        .def_property_readonly("timestamp", &vork::Moment::timestamp)
        .def_property_readonly("cpu_temp", &vork::Moment::cpuTemp)
        .def_property_readonly("cpu_freq_mhz", &vork::Moment::cpuFreqMhz)
        .def_property_readonly("memory", &vork::Moment::memory)
        .def_property_readonly("load_1m", &vork::Moment::load1m)
        .def_property_readonly("disk", &vork::Moment::disk)
        .def_property_readonly("uptime", &vork::Moment::uptime)
        .def("__str__", &vork::Moment::summary);
}
