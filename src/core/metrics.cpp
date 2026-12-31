#include "vork/core/metrics.hpp"

#include <mutex>

namespace vork::core {

MetricsRegistry& MetricsRegistry::global() {
    static MetricsRegistry registry;
    return registry;
}

LatencyMetric& MetricsRegistry::metric(std::string_view name) {
    {
        std::shared_lock lock(mtx_);
        auto it = metrics_.find(name);
        if (it != metrics_.end()) return *it->second;
    }
    std::unique_lock lock(mtx_);
    auto [it, inserted] = metrics_.try_emplace(std::string(name), nullptr);
    if (inserted || !it->second) it->second = std::make_unique<LatencyMetric>();
    return *it->second;
}

void MetricsRegistry::observe(std::string_view name,
                              std::uint64_t elapsed_us,
                              bool success) {
    metric(name).observe(elapsed_us, success);
}

MetricSnapshot MetricsRegistry::snapshot(std::string_view name) const {
    std::shared_lock lock(mtx_);
    auto it = metrics_.find(name);
    if (it == metrics_.end()) {
        MetricSnapshot empty;
        empty.name = std::string(name);
        return empty;
    }
    return it->second->snapshot(name);
}

std::map<std::string, MetricSnapshot> MetricsRegistry::snapshotAll() const {
    std::shared_lock lock(mtx_);
    std::map<std::string, MetricSnapshot> out;
    for (const auto& [name, metric] : metrics_) {
        out.emplace(name, metric->snapshot(name));
    }
    return out;
}

void MetricsRegistry::reset() {
    std::unique_lock lock(mtx_);
    metrics_.clear();
}

} // namespace vork::core
