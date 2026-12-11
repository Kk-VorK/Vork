#pragma once
#include "klib/sys/time.hpp"
#include "klib/sys/hardware.hpp"
#include <format>
#include <string>

namespace klib {

class Moment {
private:
    Instant timestamp_;
    double cpu_temp_{0.0};
    int cpu_freq_mhz_{0};
    MemoryInfo memory_;
    double load_1m_{0.0};
    DiskInfo disk_;
    std::string uptime_;

public:
    Moment(Instant ts, double temp, int freq, MemoryInfo mem, double load, DiskInfo disk, std::string up)
        : timestamp_(std::move(ts)), cpu_temp_(temp), cpu_freq_mhz_(freq),
          memory_(mem), load_1m_(load), disk_(disk), uptime_(std::move(up)) {}

    static Moment capture(std::string label = "snapshot") {
        return Moment(
            Instant::now(std::move(label)),
            HardwareMonitor::cpuTemperature(),
            HardwareMonitor::cpuFrequencyMhz(),
            HardwareMonitor::memory(),
            HardwareMonitor::loadAverage1m(),
            HardwareMonitor::rootDisk(),
            HardwareMonitor::uptimeFormatted()
        );
    }

    const Instant& timestamp() const { return timestamp_; }
    double cpuTemp() const { return cpu_temp_; }
    int cpuFreqMhz() const { return cpu_freq_mhz_; }
    const MemoryInfo& memory() const { return memory_; }
    double load1m() const { return load_1m_; }
    const DiskInfo& disk() const { return disk_; }
    const std::string& uptime() const { return uptime_; }

    std::string summary() const {
        return std::format(
            "[:: {} ::]\n"
            "  CPU: {:.1f}°C ({} MHz) | RAM: {}/{} MB ({:.1f}%) | Load: {:.2f}\n"
            "  Disk (/): {:.1f}/{:.1f} GB ({:.1f}%) | Uptime: {}",
            timestamp_.toString(),
            cpu_temp_, cpu_freq_mhz_,
            memory_.used_mb, memory_.total_mb, memory_.usage_percent,
            load_1m_,
            disk_.used_gb, disk_.total_gb, disk_.usage_percent,
            uptime_
        );
    }
};

} // namespace klib
