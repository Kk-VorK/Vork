#pragma once
#include "../core/platform.hpp"

#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <system_error>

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
    // Returns std::nullopt if the sensor is not available on the current platform.
    static std::optional<double> cpuTemperature() {
        return platform::hardware_cpu_temperature_c();
    }

    static std::optional<int> cpuFrequencyMhz() {
        return platform::hardware_cpu_frequency_mhz();
    }

    static std::optional<MemoryInfo> memory() {
        const auto bytes = platform::hardware_memory_bytes();
        if (!bytes) return std::nullopt;
        MemoryInfo info;
        constexpr std::uint64_t mb = 1024ULL * 1024ULL;
        info.total_mb = static_cast<long>(bytes->total / mb);
        info.available_mb = static_cast<long>(bytes->available / mb);
        if (info.available_mb > info.total_mb) info.available_mb = info.total_mb;
        info.used_mb = info.total_mb - info.available_mb;
        if (info.total_mb > 0) {
            info.usage_percent =
                (static_cast<double>(info.used_mb) / static_cast<double>(info.total_mb)) * 100.0;
        }
        return info;
    }

    // Returns std::nullopt if the platform does not expose a native load average.
    static std::optional<double> loadAverage1m() {
        return platform::hardware_load_average_1m();
    }

    static std::optional<DiskInfo> rootDisk() {
        std::error_code ec;
        const auto root = platform::hardware_root_path();
        const std::filesystem::space_info si = std::filesystem::space(root, ec);
        if (ec) return std::nullopt;
        DiskInfo info;
        constexpr double bytes_per_gb = 1024.0 * 1024.0 * 1024.0;
        info.total_gb = static_cast<double>(si.capacity) / bytes_per_gb;
        const double free_gb = static_cast<double>(si.available) / bytes_per_gb;
        info.used_gb = info.total_gb - free_gb;
        if (info.total_gb > 0.0) {
            info.usage_percent = (info.used_gb / info.total_gb) * 100.0;
        }
        return info;
    }

    static std::optional<std::string> uptimeFormatted() {
        const auto uptime_sec = platform::hardware_uptime_seconds();
        if (!uptime_sec) return std::nullopt;
        if (*uptime_sec <= 0.0) return std::string("0m");
        const long total_mins = static_cast<long>(*uptime_sec) / 60;
        const long days = total_mins / (60 * 24);
        const long hours = (total_mins % (60 * 24)) / 60;
        const long mins = total_mins % 60;
        if (days > 0) return std::format("{}d {}h {}m", days, hours, mins);
        return std::format("{}h {}m", hours, mins);
    }
};

} // namespace klib
