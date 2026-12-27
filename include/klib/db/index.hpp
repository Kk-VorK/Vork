#pragma once

#include "../core/vor.hpp"
#include "vordb.hpp"

#include <cstdint>
#include <cstring>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <variant>
#include <vector>
#include <sstream>

namespace klib::db {

// In-memory inverted secondary index for O(1) exact-value queries
// without needing to know the primary key or scanning the entire table.
class VorIndex {
private:
    // table -> (field -> (canonical_value -> set of primary keys))
    using ValueMap = std::unordered_map<std::string, std::unordered_set<std::string>>;
    using FieldMap = std::unordered_map<std::string, ValueMap>;

    mutable std::shared_mutex mtx_;
    std::unordered_map<std::string, FieldMap> indices_;

    // Converts any VorCell to a unique canonical binary/textual representation
    [[nodiscard]] static std::string canonicalizeCell(const VorCell& cell) {
        std::string out;
        out.push_back(static_cast<char>('0' + cell.index()));
        out.push_back(':');

        std::visit([&out](const auto& v) {
            using T = std::decay_t<decltype(v)>;
            if constexpr (std::is_same_v<T, int64_t>) {
                out += std::to_string(v);
            } else if constexpr (std::is_same_v<T, double>) {
                uint64_t bits = 0;
                std::memcpy(&bits, &v, sizeof(double));
                out += std::to_string(bits);
            } else if constexpr (std::is_same_v<T, bool>) {
                out += (v ? "1" : "0");
            } else if constexpr (std::is_same_v<T, std::string>) {
                out += v;
            } else if constexpr (std::is_same_v<T, R3>) {
                out += std::to_string(v.x()) + "," + std::to_string(v.y()) + "," + std::to_string(v.z());
            } else if constexpr (std::is_same_v<T, Moment>) {
                std::ostringstream oss;
                oss << v;
                out += oss.str();
            } else if constexpr (std::is_same_v<T, std::vector<uint8_t>>) {
                out.append(reinterpret_cast<const char*>(v.data()), v.size());
            }
        }, cell);

        return out;
    }

public:
    VorIndex() = default;

    // Indexes or updates the (table, field, value) -> primary_key relation
    void indexEntry(std::string_view table,
                    std::string_view field,
                    const VorCell& value,
                    std::string_view primary_key) {
        std::string canonical_val = canonicalizeCell(value);
        std::unique_lock lock(mtx_);
        indices_[std::string(table)][std::string(field)][std::move(canonical_val)]
            .emplace(primary_key);
    }

    // Removes a primary key from a specific value (useful on update or delete)
    void unindexEntry(std::string_view table,
                      std::string_view field,
                      const VorCell& value,
                      std::string_view primary_key) {
        std::string canonical_val = canonicalizeCell(value);
        std::unique_lock lock(mtx_);

        auto it_t = indices_.find(std::string(table));
        if (it_t == indices_.end()) return;

        auto it_f = it_t->second.find(std::string(field));
        if (it_f == it_t->second.end()) return;

        auto it_v = it_f->second.find(canonical_val);
        if (it_v == it_f->second.end()) return;

        it_v->second.erase(std::string(primary_key));
        if (it_v->second.empty()) {
            it_f->second.erase(it_v);
        }
    }

    // Removes all references to a primary key within a table
    void removeKey(std::string_view table, std::string_view primary_key) {
        std::unique_lock lock(mtx_);
        auto it_t = indices_.find(std::string(table));
        if (it_t == indices_.end()) return;

        std::string key_str(primary_key);
        for (auto& [_, value_map] : it_t->second) {
            for (auto it_v = value_map.begin(); it_v != value_map.end(); ) {
                it_v->second.erase(key_str);
                if (it_v->second.empty()) {
                    it_v = value_map.erase(it_v);
                } else {
                    ++it_v;
                }
            }
        }
    }

    // Finds all primary keys matching (table, field, value) in O(1)
    [[nodiscard]] std::vector<std::string> lookup(std::string_view table,
                                                  std::string_view field,
                                                  const VorCell& value) const {
        std::string canonical_val = canonicalizeCell(value);
        std::shared_lock lock(mtx_);

        std::vector<std::string> result;
        auto it_t = indices_.find(std::string(table));
        if (it_t == indices_.end()) return result;

        auto it_f = it_t->second.find(std::string(field));
        if (it_f == it_t->second.end()) return result;

        auto it_v = it_f->second.find(canonical_val);
        if (it_v == it_f->second.end()) return result;

        result.reserve(it_v->second.size());
        for (const auto& k : it_v->second) {
            result.push_back(k);
        }
        return result;
    }

    // Rebuilds a complete index by scanning a key prefix in a VorDB
    std::size_t rebuildFromPrefix(const VorDB& db,
                                  std::string_view table,
                                  std::string_view field,
                                  std::string_view key_prefix) {
        auto rows = db.scanPrefix(table, key_prefix, 0, OutputPort::AuditExport);
        std::unique_lock lock(mtx_);
        auto& value_map = indices_[std::string(table)][std::string(field)];
        value_map.clear();

        for (const auto& row : rows) {
            value_map[canonicalizeCell(row.value)].insert(row.key);
        }
        return rows.size();
    }

    void clearTable(std::string_view table) {
        std::unique_lock lock(mtx_);
        indices_.erase(std::string(table));
    }

    void clear() {
        std::unique_lock lock(mtx_);
        indices_.clear();
    }
};

} // namespace klib::db
