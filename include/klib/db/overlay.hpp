#pragma once

#include "vordb.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace klib {

// Read-write overlay view composed of an immutable base VorDB and a writable
// upper VorDB. All mutations are directed to the upper layer (including
// tombstones that hide base keys/tables). The base is only accessed through
// const APIs and is never modified.
class OverlayDB {
private:
    VorDB& upper_;
    const VorDB& base_;

    [[nodiscard]] static std::set<std::string> toSet(const std::vector<std::string>& items) {
        return {items.begin(), items.end()};
    }

    [[nodiscard]] bool upperMode(std::string_view table, VorDB::TableMode& mode) const {
        return upper_.hasTableEntry(table, mode);
    }

    [[nodiscard]] bool baseVisibleForTable(std::string_view table) const {
        VorDB::TableMode mode{};
        if (!upperMode(table, mode)) return base_.hasTable(table);
        if (mode == VorDB::TableMode::Deleted || mode == VorDB::TableMode::Detached) return false;
        return base_.hasTable(table);
    }

    [[nodiscard]] std::vector<VorDB::QueryResult> scanMerged(
        std::string_view table,
        std::string_view prefix,
        std::string_view inclusive_start,
        std::string_view exclusive_end,
        bool use_prefix,
        std::size_t limit,
        OutputPort port) const {

        VorDB::TableMode mode{};
        const bool has_upper = upperMode(table, mode);
        if (has_upper && mode == VorDB::TableMode::Deleted) return {};

        auto upper_rows = use_prefix
            ? upper_.scanPrefix(table, prefix, 0, port)
            : upper_.scanRange(table, inclusive_start, exclusive_end, 0, port);

        if (has_upper && mode == VorDB::TableMode::Detached) {
            if (limit > 0 && upper_rows.size() > limit) upper_rows.resize(limit);
            return upper_rows;
        }

        auto base_rows = use_prefix
            ? base_.scanPrefix(table, prefix, 0, port)
            : base_.scanRange(table, inclusive_start, exclusive_end, 0, port);
        auto tomb_set = toSet(upper_.tombstones(table));
        auto upper_keys = toSet(upper_.keys(table));

        std::map<std::string, VorDB::QueryResult, std::less<>> merged;
        for (auto& row : base_rows) {
            if (tomb_set.contains(row.key) || upper_keys.contains(row.key)) continue;
            merged.emplace(row.key, std::move(row));
        }
        for (auto& row : upper_rows) {
            merged.insert_or_assign(row.key, std::move(row));
        }

        std::vector<VorDB::QueryResult> out;
        out.reserve(merged.size());
        for (auto& [_, row] : merged) {
            out.push_back(std::move(row));
            if (limit > 0 && out.size() >= limit) break;
        }
        return out;
    }

public:
    OverlayDB(VorDB& upper, const VorDB& base) : upper_(upper), base_(base) {}

    [[nodiscard]] VorDB& upper() noexcept { return upper_; }
    [[nodiscard]] const VorDB& base() const noexcept { return base_; }

    [[nodiscard]] bool hasTable(std::string_view table_name) const {
        if (upper_.isTableDeleted(table_name)) return false;
        if (upper_.hasTable(table_name)) return true;
        return base_.hasTable(table_name);
    }

    [[nodiscard]] std::vector<std::string> tables() const {
        std::set<std::string> names;
        for (const auto& name : upper_.tables()) names.insert(name);
        for (const auto& name : base_.tables()) {
            if (!upper_.isTableDeleted(name)) names.insert(name);
        }
        return {names.begin(), names.end()};
    }

    [[nodiscard]] VorDB::LookupState lookup(std::string_view table_name,
                                            std::string_view key,
                                            VorCell& output,
                                            OutputPort port = OutputPort::PythonOut) const {
        VorDB::TableMode mode{};
        const bool has_upper = upperMode(table_name, mode);
        if (has_upper && mode == VorDB::TableMode::Deleted) return VorDB::LookupState::Missing;

        auto upper_state = upper_.lookup(table_name, key, output, port);
        if (upper_state == VorDB::LookupState::Value) return VorDB::LookupState::Value;
        if (upper_state == VorDB::LookupState::Tombstone) return VorDB::LookupState::Tombstone;
        if (has_upper && mode == VorDB::TableMode::Detached) return VorDB::LookupState::Missing;

        VorCell base_value;
        if (base_.lookup(table_name, key, base_value, port) == VorDB::LookupState::Value) {
            output = std::move(base_value);
            return VorDB::LookupState::Value;
        }
        return VorDB::LookupState::Missing;
    }

    bool get(std::string_view table_name,
             std::string_view key,
             VorCell& output,
             OutputPort port = OutputPort::PythonOut) const {
        return lookup(table_name, key, output, port) == VorDB::LookupState::Value;
    }

    [[nodiscard]] bool contains(std::string_view key,
                                std::string_view table_name = VorDB::DEFAULT_TABLE) const {
        VorCell ignored;
        VorDB::TableMode mode{};
        const bool has_upper = upperMode(table_name, mode);
        if (has_upper && mode == VorDB::TableMode::Deleted) return false;
        if (upper_.lookup(table_name, key, ignored, OutputPort::AuditExport) ==
            VorDB::LookupState::Value) {
            return true;
        }
        if (upper_.hasTableEntry(table_name, mode) &&
            (mode == VorDB::TableMode::Deleted || mode == VorDB::TableMode::Detached)) {
            return false;
        }
        if (upper_.lookup(table_name, key, ignored, OutputPort::AuditExport) ==
            VorDB::LookupState::Tombstone) {
            return false;
        }
        return base_.contains(key, table_name);
    }

    [[nodiscard]] std::vector<std::string> keys(
        std::string_view table_name = VorDB::DEFAULT_TABLE) const {
        VorDB::TableMode mode{};
        const bool has_upper = upperMode(table_name, mode);
        if (has_upper && mode == VorDB::TableMode::Deleted) return {};

        std::set<std::string> merged;
        for (auto& key : upper_.keys(table_name)) merged.insert(key);
        if (has_upper && mode == VorDB::TableMode::Detached) {
            return {merged.begin(), merged.end()};
        }
        auto tomb_set = toSet(upper_.tombstones(table_name));
        auto upper_keys = toSet(upper_.keys(table_name));
        for (auto& key : base_.keys(table_name)) {
            if (tomb_set.contains(key) || upper_keys.contains(key)) continue;
            merged.insert(key);
        }
        return {merged.begin(), merged.end()};
    }

    [[nodiscard]] std::size_t size(
        std::string_view table_name = VorDB::DEFAULT_TABLE) const {
        return keys(table_name).size();
    }

    [[nodiscard]] std::size_t totalRecords() const {
        std::size_t total = 0;
        for (const auto& table : tables()) total += size(table);
        return total;
    }

    [[nodiscard]] std::vector<VorDB::QueryResult> scanPrefix(
        std::string_view table_name,
        std::string_view prefix,
        std::size_t limit = 0,
        OutputPort port = OutputPort::PythonOut) const {
        return scanMerged(table_name, prefix, {}, {}, true, limit, port);
    }

    [[nodiscard]] std::vector<VorDB::QueryResult> scanRange(
        std::string_view table_name,
        std::string_view inclusive_start,
        std::string_view exclusive_end,
        std::size_t limit = 0,
        OutputPort port = OutputPort::PythonOut) const {
        return scanMerged(table_name, {}, inclusive_start, exclusive_end, false, limit, port);
    }

    [[nodiscard]] std::vector<VorDB::QueryResult> lastN(
        std::string_view table_name,
        std::size_t n,
        OutputPort port = OutputPort::PythonOut) const {
        if (n == 0) return {};
        auto rows = scanRange(table_name, {}, {}, 0, port);
        std::stable_sort(rows.begin(), rows.end(),
                         [](const VorDB::QueryResult& a, const VorDB::QueryResult& b) {
                             return a.timestamp_ns > b.timestamp_ns;
                         });
        if (rows.size() > n) rows.resize(n);
        return rows;
    }

    bool put(std::string_view table_name,
             std::string_view key,
             const VorCell& value,
             InputPort port = InputPort::PythonIn) {
        return upper_.put(table_name, key, value, port);
    }

    bool erase(std::string_view table_name, std::string_view key) {
        VorDB::TableMode mode{};
        if (upperMode(table_name, mode) && mode == VorDB::TableMode::Deleted) return false;

        VorCell ignored;
        auto upt_state = upper_.lookup(table_name, key, ignored, OutputPort::AuditExport);
        if (upt_state == VorDB::LookupState::Tombstone) return false;

        const bool base_hidden = upperMode(table_name, mode) &&
                                 mode == VorDB::TableMode::Detached;
        const bool base_key = !base_hidden && base_.contains(key, table_name);

        if (upt_state == VorDB::LookupState::Value) {
            if (base_key) return upper_.markKeyTombstone(table_name, key);
            return upper_.erase(table_name, key);
        }
        if (base_hidden) return false;
        if (base_key) return upper_.markKeyTombstone(table_name, key);
        return false;
    }

    bool dropTable(std::string_view table_name) {
        if (upper_.isTableDeleted(table_name)) return false;
        const bool base_table = base_.hasTable(table_name);
        if (base_table) return upper_.markTableDeleted(table_name);
        if (!upper_.hasTable(table_name)) return false;
        return upper_.dropTable(table_name);
    }

    bool createTable(std::string_view table_name) {
        if (hasTable(table_name)) return false;
        return upper_.createTable(table_name);
    }

    void clear() noexcept {
        const auto base_tables = base_.tables();
        upper_.clear();
        for (const auto& table : base_tables) {
            (void)upper_.markTableDeleted(table);
        }
    }

    std::size_t purgeBefore(std::string_view table_name, int64_t timestamp_limit_ns) {
        auto rows = scanRange(table_name, {}, {}, 0, OutputPort::AuditExport);
        std::size_t removed = 0;
        for (const auto& row : rows) {
            if (row.timestamp_ns >= timestamp_limit_ns) continue;
            if (erase(table_name, row.key)) removed++;
        }
        return removed;
    }

    std::size_t purgeExpired(std::string_view table_name, int64_t ttl_seconds) {
        if (ttl_seconds <= 0) return 0;
        const auto now = std::chrono::system_clock::now().time_since_epoch();
        const int64_t now_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(now).count();
        return purgeBefore(table_name, now_ns - ttl_seconds * 1'000'000'000LL);
    }

    // Materializes the merged view into a clean standalone VorDB (no tombstones,
    // no table metadata). Active values and timestamps are preserved.
    void materialize(VorDB& out) const {
        out.clear();
        for (const auto& table : tables()) {
            auto rows = scanRange(table, {}, {}, 0, OutputPort::AuditExport);
            if (rows.empty()) {
                (void)out.createTable(table);
                continue;
            }
            for (const auto& row : rows) {
                (void)out.putWithTimestamp(table, row.key, row.value,
                                           row.timestamp_ns, InputPort::IngestBinary);
            }
        }
    }
};

} // namespace klib
