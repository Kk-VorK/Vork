#pragma once
#include "klib/sys/instant.hpp"
#include "klib/sys/hardware.hpp"
#include "klib/core/traits.hpp"
#include <cmath>
#include <cstring>
#include <format>
#include <limits>
#include <optional>
#include <string>
#include <vector>
#include <ostream>

namespace klib {

class Moment {
private:
    Instant timestamp_;
    std::optional<double> cpu_temp_;
    std::optional<int> cpu_freq_mhz_;
    std::optional<MemoryInfo> memory_;
    std::optional<double> load_1m_;
    std::optional<DiskInfo> disk_;
    std::optional<std::string> uptime_;

public:
    Moment() : timestamp_(Instant::now("empty")) {}

    Moment(Instant ts,
           std::optional<double> temp,
           std::optional<int> freq,
           std::optional<MemoryInfo> mem,
           std::optional<double> load,
           std::optional<DiskInfo> disk,
           std::optional<std::string> up)
        : timestamp_(std::move(ts)), cpu_temp_(temp), cpu_freq_mhz_(freq),
          memory_(std::move(mem)), load_1m_(load), disk_(std::move(disk)),
          uptime_(std::move(up)) {}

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
    std::optional<double> cpuTemp() const { return cpu_temp_; }
    std::optional<int> cpuFreqMhz() const { return cpu_freq_mhz_; }
    const std::optional<MemoryInfo>& memory() const { return memory_; }
    std::optional<double> load1m() const { return load_1m_; }
    const std::optional<DiskInfo>& disk() const { return disk_; }
    const std::optional<std::string>& uptime() const { return uptime_; }

    std::string summary() const {
        const std::string cpu = cpu_temp_
            ? std::format("{:.1f}°C", *cpu_temp_)
            : std::string("N/D");
        const std::string freq = cpu_freq_mhz_
            ? std::format("{} MHz", *cpu_freq_mhz_)
            : std::string("N/D");
        const std::string ram = memory_
            ? std::format("{}/{} MB ({:.1f}%)", memory_->used_mb, memory_->total_mb,
                          memory_->usage_percent)
            : std::string("N/D");
        const std::string load = load_1m_
            ? std::format("{:.2f}", *load_1m_)
            : std::string("N/D");
        const std::string disk_txt = disk_
            ? std::format("{:.1f}/{:.1f} GB ({:.1f}%)", disk_->used_gb, disk_->total_gb,
                          disk_->usage_percent)
            : std::string("N/D");
        return std::format(
            "[:: {} ::]\n"
            "  CPU: {} ({}) | RAM: {} | Load: {}\n"
            "  Disk (/): {} | Uptime: {}",
            timestamp_.label(),
            cpu, freq, ram, load, disk_txt,
            uptime_ ? *uptime_ : std::string("N/D")
        );
    }
};

// ============================================================================
// Especialización de VortexTraits para Moment (datos crudos + formato al salir)
// ============================================================================
template <>
struct VortexTraits<Moment> {
    static bool validar(const Moment& m) {
        if (m.cpuTemp() && (*m.cpuTemp() <= -50.0 || *m.cpuTemp() >= 150.0)) {
            return false;
        }
        if (m.memory() && m.memory()->total_mb < 0) return false;
        return true;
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
        const double nan = std::numeric_limits<double>::quiet_NaN();
        const double temp = m.cpuTemp().value_or(nan);
        const int freq = m.cpuFreqMhz().value_or(0);
        const MemoryInfo mem = m.memory().value_or(MemoryInfo{});
        const double load = m.load1m().value_or(nan);
        const DiskInfo disk = m.disk().value_or(DiskInfo{});
        const std::string uptime = m.uptime().value_or(std::string{});

        appendPod(temp);
        appendPod(freq);
        appendPod(mem);
        appendPod(load);
        appendPod(disk);
        appendPod(ts.seconds());
        appendPod(ts.minutes());
        appendPod(ts.hours());
        appendPod(ts.day());
        appendPod(ts.month());
        appendPod(ts.year());
        appendStr(uptime);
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

        std::optional<double> opt_temp;
        if (!std::isnan(temp)) opt_temp = temp;
        std::optional<int> opt_freq;
        if (freq != 0) opt_freq = freq;
        std::optional<MemoryInfo> opt_mem;
        if (mem.total_mb > 0) opt_mem = mem;
        std::optional<double> opt_load;
        if (!std::isnan(load)) opt_load = load;
        std::optional<DiskInfo> opt_disk;
        if (disk.total_gb > 0.0) opt_disk = disk;
        std::optional<std::string> opt_uptime;
        if (!uptime.empty()) opt_uptime = std::move(uptime);

        return Moment(Instant(sec, min, hour, day, mon, year, std::move(ts_label)),
                      opt_temp, opt_freq, std::move(opt_mem), opt_load,
                      std::move(opt_disk), std::move(opt_uptime));
    }
};

inline std::ostream& operator<<(std::ostream& os, const Moment& m) {
    os << "Moment[" << m.timestamp().toString();
    if (m.cpuTemp()) os << " | CPU: " << *m.cpuTemp() << "°C";
    else os << " | CPU: N/D";
    if (m.cpuFreqMhz()) os << " @ " << *m.cpuFreqMhz() << "MHz";
    else os << " @ N/D";
    if (m.load1m()) os << " | Load: " << *m.load1m();
    else os << " | Load: N/D";
    if (m.memory()) {
        os << " | RAM: " << m.memory()->used_mb << "/" << m.memory()->total_mb << "MB";
    } else {
        os << " | RAM: N/D";
    }
    os << " | Uptime: " << (m.uptime() ? *m.uptime() : std::string("N/D")) << "]";
    return os;
}

} // namespace klib
