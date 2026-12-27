#pragma once
#include "klib/sys/instant.hpp"
#include "klib/sys/hardware.hpp"
#include "klib/core/traits.hpp"
#include <cstring>
#include <format>
#include <string>
#include <vector>
#include <ostream>

namespace klib {

class Moment {
private:
    Instant timestamp_;
    double cpu_temp_{0.0};
    int cpu_freq_mhz_{0};
    MemoryInfo memory_{};
    double load_1m_{0.0};
    DiskInfo disk_{};
    std::string uptime_;

public:
    Moment() : timestamp_(Instant::now("empty")) {}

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
            timestamp_.label(),
            cpu_temp_, cpu_freq_mhz_,
            memory_.used_mb, memory_.total_mb, memory_.usage_percent,
            load_1m_,
            disk_.used_gb, disk_.total_gb, disk_.usage_percent,
            uptime_
        );
    }
};

// ============================================================================
// Especialización de VortexTraits para Moment (datos crudos + formato al salir)
// ============================================================================
template <>
struct VortexTraits<Moment> {
    static bool validar(const Moment& m) {
        const double temp = m.cpuTemp();
        const bool temp_valida = (temp == 0.0) || (temp > -50.0 && temp < 150.0);
        return temp_valida && m.memory().total_mb >= 0;
    }

    static std::vector<uint8_t> toBytes(const Moment& m) {
        std::vector<uint8_t> buf;

        auto appendPod = [&](const auto& val) {
            std::size_t pos = buf.size();
            buf.resize(pos + sizeof(val));
            std::memcpy(buf.data() + pos, &val, sizeof(val));
        };

        auto appendStr = [&](const std::string& s) {
            uint32_t len = static_cast<uint32_t>(s.size());
            appendPod(len);
            if (len > 0) {
                std::size_t pos = buf.size();
                buf.resize(pos + len);
                std::memcpy(buf.data() + pos, s.data(), len);
            }
        };

        const auto& ts = m.timestamp();
        appendPod(m.cpuTemp());
        appendPod(m.cpuFreqMhz());
        appendPod(m.memory());
        appendPod(m.load1m());
        appendPod(m.disk());
        appendPod(ts.seconds());
        appendPod(ts.minutes());
        appendPod(ts.hours());
        appendPod(ts.day());
        appendPod(ts.month());
        appendPod(ts.year());
        appendStr(m.uptime());
        appendStr(ts.label());

        return buf;
    }

    static Moment fromBytes(const std::vector<uint8_t>& buf) {
        std::size_t pos = 0;

        auto readPod = [&](auto& val) -> bool {
            if (pos + sizeof(val) > buf.size()) return false;
            std::memcpy(&val, buf.data() + pos, sizeof(val));
            pos += sizeof(val);
            return true;
        };

        auto readStr = [&](std::string& s) -> bool {
            uint32_t len = 0;
            if (!readPod(len) || pos + len > buf.size()) return false;
            s.assign(reinterpret_cast<const char*>(buf.data() + pos), len);
            pos += len;
            return true;
        };

        double temp = 0.0, load = 0.0;
        int freq = 0, sec = 0, min = 0, hour = 0, day = 1, mon = 1, year = 1970;
        MemoryInfo mem{};
        DiskInfo disk{};
        std::string uptime, ts_label;

        if (!readPod(temp) || !readPod(freq) || !readPod(mem) ||
            !readPod(load) || !readPod(disk) ||
            !readPod(sec) || !readPod(min) || !readPod(hour) ||
            !readPod(day) || !readPod(mon) || !readPod(year) ||
            !readStr(uptime) || !readStr(ts_label)) {
            return Moment{};
        }

        return Moment(Instant(sec, min, hour, day, mon, year, std::move(ts_label)),
                      temp, freq, mem, load, disk, std::move(uptime));
    }
};

inline std::ostream& operator<<(std::ostream& os, const Moment& m) {
    return os << "Moment[" << m.timestamp().toString()
              << " | CPU: " << m.cpuTemp() << "°C @ " << m.cpuFreqMhz() << "MHz"
              << " | Load: " << m.load1m()
              << " | RAM: " << m.memory().used_mb << "/" << m.memory().total_mb << "MB"
              << " | Uptime: " << m.uptime() << "]";
}

} // namespace klib
