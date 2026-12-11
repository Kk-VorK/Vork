#pragma once
#include <filesystem>
#include <format>
#include <fstream>
#include <stdexcept>
#include <string>

namespace klib {

struct MemoryInfo {
    long total_mb{0};
    long available_mb{0};
    long used_mb{0};
    double usage_percent{0.0};
};

struct DiskInfo {
    double total_gb{0.0};
    double used_gb{0.0};
    double usage_percent{0.0};
};

class HardwareMonitor {
public:
    static double cpuTemperature() {
        std::ifstream file("/sys/class/thermal/thermal_zone0/temp");
        if (!file.is_open()) throw std::runtime_error("No se pudo leer el sensor termico");
        double millidegrees{0.0};
        file >> millidegrees;
        return millidegrees / 1000.0;
    }

    static int cpuFrequencyMhz() {
        std::ifstream file("/sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq");
        if (!file.is_open()) return 0;
        long khz{0};
        file >> khz;
        return static_cast<int>(khz / 1000);
    }

    static MemoryInfo memory() {
        std::ifstream file("/proc/meminfo");
        if (!file.is_open()) throw std::runtime_error("No se pudo abrir /proc/meminfo");
        MemoryInfo info;
        std::string key, unit;
        long value_kb{0};
        while (file >> key >> value_kb >> unit) {
            if (key == "MemTotal:") info.total_mb = value_kb / 1024;
            else if (key == "MemAvailable:") info.available_mb = value_kb / 1024;
            if (info.total_mb > 0 && info.available_mb > 0) break;
        }
        info.used_mb = info.total_mb - info.available_mb;
        if (info.total_mb > 0) info.usage_percent = (static_cast<double>(info.used_mb) / info.total_mb) * 100.0;
        return info;
    }

    static double loadAverage1m() {
        std::ifstream file("/proc/loadavg");
        if (!file.is_open()) throw std::runtime_error("No se pudo abrir /proc/loadavg");
        double load1{0.0};
        file >> load1;
        return load1;
    }

    static DiskInfo rootDisk() {
        std::filesystem::space_info si = std::filesystem::space("/");
        DiskInfo info;
        constexpr double bytes_per_gb = 1024.0 * 1024.0 * 1024.0;
        info.total_gb = static_cast<double>(si.capacity) / bytes_per_gb;
        double free_gb = static_cast<double>(si.available) / bytes_per_gb;
        info.used_gb = info.total_gb - free_gb;
        if (info.total_gb > 0.0) info.usage_percent = (info.used_gb / info.total_gb) * 100.0;
        return info;
    }

    static std::string uptimeFormatted() {
        std::ifstream file("/proc/uptime");
        if (!file.is_open()) return "0m";
        double uptime_sec{0.0};
        file >> uptime_sec;
        long total_mins = static_cast<long>(uptime_sec) / 60;
        long days = total_mins / (60 * 24);
        long hours = (total_mins % (60 * 24)) / 60;
        long mins = total_mins % 60;
        if (days > 0) return std::format("{}d {}h {}m", days, hours, mins);
        return std::format("{}h {}m", hours, mins);
    }
};

} // namespace klib
