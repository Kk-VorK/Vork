#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <vector>

namespace vork::core {

struct MetricSnapshot {
    std::string name;
    std::uint64_t requests{0};
    std::uint64_t errors{0};
    std::uint64_t mean_us{0};
    std::uint64_t p50_us{0};
    std::uint64_t p95_us{0};
    std::uint64_t p99_us{0};
    std::uint64_t max_us{0};
};

// Fixed-size lock-free latency reservoir. Writers only perform relaxed atomic
// increments/stores plus a CAS for the maximum; readers take a copy without
// stopping traffic. Percentiles are computed with nearest-rank.
class LatencyMetric {
public:
    static constexpr std::size_t kReservoirCapacity = 2048;

    LatencyMetric() noexcept {
        for (auto& slot : samples_) slot.store(0, std::memory_order_relaxed);
    }

    void observe(std::uint64_t elapsed_us, bool success = true) noexcept {
        requests_.fetch_add(1, std::memory_order_relaxed);
        if (!success) errors_.fetch_add(1, std::memory_order_relaxed);
        total_us_.fetch_add(elapsed_us, std::memory_order_relaxed);

        std::uint64_t current = max_us_.load(std::memory_order_relaxed);
        while (elapsed_us > current &&
               !max_us_.compare_exchange_weak(current, elapsed_us,
                                              std::memory_order_relaxed,
                                              std::memory_order_relaxed)) {
        }

        const std::uint64_t sequence = sequence_.fetch_add(1, std::memory_order_relaxed);
        samples_[sequence % kReservoirCapacity].store(elapsed_us, std::memory_order_relaxed);
    }

    [[nodiscard]] MetricSnapshot snapshot(std::string_view name = {}) const {
        MetricSnapshot out;
        out.name = std::string(name);
        out.requests = requests_.load(std::memory_order_relaxed);
        out.errors = errors_.load(std::memory_order_relaxed);
        out.max_us = max_us_.load(std::memory_order_relaxed);
        const std::uint64_t total = total_us_.load(std::memory_order_relaxed);
        if (out.requests > 0) out.mean_us = total / out.requests;

        const std::uint64_t written = sequence_.load(std::memory_order_relaxed);
        const std::size_t count = static_cast<std::size_t>(
            written < kReservoirCapacity ? written : kReservoirCapacity);
        if (count == 0) return out;

        std::vector<std::uint64_t> values;
        values.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            values.push_back(samples_[i].load(std::memory_order_relaxed));
        }
        std::sort(values.begin(), values.end());
        auto percentile = [&](std::uint32_t p) -> std::uint64_t {
            if (values.empty()) return 0;
            const std::size_t rank = (static_cast<std::size_t>(p) * values.size() + 99) / 100;
            const std::size_t index = rank == 0 ? 0 : std::min(rank - 1, values.size() - 1);
            return values[index];
        };
        out.p50_us = percentile(50);
        out.p95_us = percentile(95);
        out.p99_us = percentile(99);
        return out;
    }

private:
    std::atomic<std::uint64_t> requests_{0};
    std::atomic<std::uint64_t> errors_{0};
    std::atomic<std::uint64_t> total_us_{0};
    std::atomic<std::uint64_t> max_us_{0};
    std::atomic<std::uint64_t> sequence_{0};
    std::array<std::atomic<std::uint64_t>, kReservoirCapacity> samples_{};
};

class MetricsRegistry {
public:
    MetricsRegistry() = default;

    [[nodiscard]] static MetricsRegistry& global();

    LatencyMetric& metric(std::string_view name);
    void observe(std::string_view name, std::uint64_t elapsed_us, bool success = true);
    [[nodiscard]] MetricSnapshot snapshot(std::string_view name) const;
    [[nodiscard]] std::map<std::string, MetricSnapshot> snapshotAll() const;
    void reset();

private:
    mutable std::shared_mutex mtx_;
    std::map<std::string, std::unique_ptr<LatencyMetric>, std::less<>> metrics_;
};

class ScopedMetricTimer {
public:
    ScopedMetricTimer(std::string_view name,
                      MetricsRegistry& registry = MetricsRegistry::global())
        : name_(name), registry_(&registry),
          start_(std::chrono::steady_clock::now()) {}

    ~ScopedMetricTimer() { finish(); }

    ScopedMetricTimer(const ScopedMetricTimer&) = delete;
    ScopedMetricTimer& operator=(const ScopedMetricTimer&) = delete;

    void markError() noexcept { success_ = false; }
    void setSuccess(bool success) noexcept { success_ = success; }

    void finish() {
        if (!enabled_) return;
        enabled_ = false;
        const auto elapsed = std::chrono::steady_clock::now() - start_;
        const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count();
        const std::uint64_t us = static_cast<std::uint64_t>(ns <= 0 ? 1 : (ns + 999) / 1000);
        registry_->observe(name_, us, success_);
    }

private:
    std::string name_;
    MetricsRegistry* registry_;
    std::chrono::steady_clock::time_point start_;
    bool success_{true};
    bool enabled_{true};
};

} // namespace vork::core
