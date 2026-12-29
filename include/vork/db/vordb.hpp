#pragma once

#include "../core/memguard.hpp"
#include "../core/time.hpp"
#include "../core/vor.hpp"
#include <vork/math/space.hpp>
#include "../sys/moment.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <shared_mutex>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace vork {

using VorCell = std::variant<
    int64_t,
    double,
    bool,
    std::string,
    R3,
    Moment,
    std::vector<uint8_t>
>;

struct VorKey {
    [[nodiscard]] static std::string fromUint64(uint64_t id) {
        uint64_t be = (std::endian::native == std::endian::little) ? std::byteswap(id) : id;
        std::string key(sizeof(uint64_t), '\0');
        std::memcpy(key.data(), &be, sizeof(uint64_t));
        return key;
    }

    [[nodiscard]] static std::string composite(std::string_view prefix, uint64_t id) {
        std::string key;
        key.reserve(prefix.size() + sizeof(uint64_t));
        key.append(prefix);
        key.append(fromUint64(id));
        return key;
    }
};

// Shared on-disk vault envelope primitives (used by VorDB and cold inspector).
namespace vault_format {

inline constexpr std::array<char, 8> MAGIC_V1 = {
    'V', 'O', 'R', 'D', 'B', '0', '0', '1'
};
inline constexpr std::array<char, 8> MAGIC_V2 = {
    'V', 'O', 'R', 'D', 'B', '0', '0', '2'
};
inline constexpr std::array<char, 8> MAGIC_V3 = {
    'V', 'O', 'R', 'D', 'B', '0', '0', '3'
};
inline constexpr std::size_t HEADER_SIZE = 24;

inline void applyCipher(std::vector<uint8_t>& data, uint64_t seed) noexcept {
    uint64_t state = seed ^ 0x9E3779B97F4A7C15ULL;
    for (std::size_t i = 0; i < data.size(); ++i) {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        data[i] ^= static_cast<uint8_t>((state >> ((i % 8) * 8)) & 0xFF);
    }
}

[[nodiscard]] inline uint64_t checksum(const std::vector<uint8_t>& data) noexcept {
    return security::computeIntegrity(data);
}

} // namespace vault_format

class VorDB {
public:
    static constexpr std::string_view DEFAULT_TABLE = "default";

    enum class TableMode : uint8_t {
        Merged   = 0,
        Detached = 1,
        Deleted  = 2
    };

    enum class LookupState : uint8_t {
        Missing,
        Value,
        Tombstone
    };

    struct QueryResult {
        std::string key;
        VorCell value;
        int64_t timestamp_ns{0};
    };

private:
    struct SealedRecord {
        uint8_t type_id{0};
        uint32_t time_node{core::NULL_NODE};
        VorData<std::vector<uint8_t>> vor_blob;
    };

    struct VorTable {
        std::map<std::string, SealedRecord, std::less<>> records;
        std::set<std::string, std::less<>> tombstones;
        TableMode mode{TableMode::Merged};
        core::Timeline timeline;
        std::unordered_map<uint32_t, std::string> chronological_index;

        void clearRecordsSafe() noexcept {
            for (auto& [_, rec] : records) {
                rec.vor_blob.safeDestructor();
            }
            records.clear();
            tombstones.clear();
            chronological_index.clear();
            timeline = core::Timeline{};
        }

        void clearSafe() noexcept {
            clearRecordsSafe();
            mode = TableMode::Merged;
        }
    };

    mutable std::shared_mutex mtx_;
    std::unordered_map<std::string, VorTable> tables_;

    template <typename T>
    [[nodiscard]] static std::vector<uint8_t> packValue(const T& val) {
        return VorTraits<T>::toBytes(val);
    }

    template <typename T>
    [[nodiscard]] static T unpackValue(const std::vector<uint8_t>& buf) {
        return VorTraits<T>::fromBytes(buf);
    }

    [[nodiscard]] static bool extractCell(const SealedRecord& rec,
                                          VorCell& output,
                                          OutputPort port) {
        if (!rec.vor_blob.isValid()) return false;
        std::vector<uint8_t> buf;
        if (!rec.vor_blob.getter(buf, port)) return false;

        switch (rec.type_id) {
            case 0: output = unpackValue<int64_t>(buf); return true;
            case 1: output = unpackValue<double>(buf); return true;
            case 2: output = unpackValue<bool>(buf); return true;
            case 3: output = unpackValue<std::string>(buf); return true;
            case 4: output = unpackValue<R3>(buf); return true;
            case 5: output = unpackValue<Moment>(buf); return true;
            case 6: output = unpackValue<std::vector<uint8_t>>(buf); return true;
            default: return false;
        }
    }

    void clearWithoutLock() noexcept {
        for (auto& [_, table] : tables_) {
            table.clearSafe();
        }
        tables_.clear();
    }

    static void applyVaultCipher(std::vector<uint8_t>& data, uint64_t seed) noexcept {
        vault_format::applyCipher(data, seed);
    }

    [[nodiscard]] static uint64_t computeChecksum(const std::vector<uint8_t>& data) noexcept {
        return vault_format::checksum(data);
    }

    bool loadSchemaV1(const std::vector<uint8_t>& body) {
        if (body.size() < sizeof(uint32_t)) return false;
        uint32_t count = 0;
        std::memcpy(&count, body.data(), sizeof(uint32_t));
        const uint8_t* ptr = body.data() + sizeof(uint32_t);
        const uint8_t* end = body.data() + body.size();

        auto& default_table = tables_[std::string(DEFAULT_TABLE)];

        for (uint32_t i = 0; i < count; ++i) {
            if (ptr + sizeof(uint32_t) > end) return false;
            uint32_t klen = 0;
            std::memcpy(&klen, ptr, sizeof(uint32_t)); ptr += sizeof(uint32_t);

            if (ptr + klen + 1 + sizeof(uint32_t) > end) return false;
            std::string key(reinterpret_cast<const char*>(ptr), klen); ptr += klen;
            uint8_t type = *ptr; ptr += 1;

            uint32_t blen = 0;
            std::memcpy(&blen, ptr, sizeof(uint32_t)); ptr += sizeof(uint32_t);
            if (ptr + blen > end) return false;

            const std::span<const uint8_t> sealed_blob(ptr, blen);
            ptr += blen;

            uint32_t node_ts = default_table.timeline.record();
            SealedRecord rec;
            rec.type_id = type;
            rec.time_node = node_ts;
            if (!rec.vor_blob.ingestBinary(sealed_blob, InputPort::IngestBinary)) {
                return false;
            }
            default_table.chronological_index[node_ts] = key;
            default_table.records[std::move(key)] = std::move(rec);
        }
        return true;
    }

    bool loadSchemaV2(const std::vector<uint8_t>& body) {
        if (body.size() < sizeof(uint32_t)) return false;
        uint32_t num_tables = 0;
        std::memcpy(&num_tables, body.data(), sizeof(uint32_t));
        const uint8_t* ptr = body.data() + sizeof(uint32_t);
        const uint8_t* end = body.data() + body.size();

        for (uint32_t t = 0; t < num_tables; ++t) {
            if (ptr + sizeof(uint32_t) > end) return false;
            uint32_t tlen = 0;
            std::memcpy(&tlen, ptr, sizeof(uint32_t)); ptr += sizeof(uint32_t);

            if (ptr + tlen + sizeof(uint32_t) > end) return false;
            std::string table_name(reinterpret_cast<const char*>(ptr), tlen); ptr += tlen;

            uint32_t count = 0;
            std::memcpy(&count, ptr, sizeof(uint32_t)); ptr += sizeof(uint32_t);

            auto& table = tables_[std::move(table_name)];

            for (uint32_t i = 0; i < count; ++i) {
                if (ptr + sizeof(uint32_t) > end) return false;
                uint32_t klen = 0;
                std::memcpy(&klen, ptr, sizeof(uint32_t)); ptr += sizeof(uint32_t);

                if (ptr + klen + 1 + sizeof(int64_t) + sizeof(uint32_t) > end) return false;
                std::string key(reinterpret_cast<const char*>(ptr), klen); ptr += klen;
                uint8_t type = *ptr; ptr += 1;

                int64_t ts_ns = 0;
                std::memcpy(&ts_ns, ptr, sizeof(int64_t)); ptr += sizeof(int64_t);

                uint32_t blen = 0;
                std::memcpy(&blen, ptr, sizeof(uint32_t)); ptr += sizeof(uint32_t);
                if (ptr + blen > end) return false;

                const std::span<const uint8_t> sealed_blob(ptr, blen);
                ptr += blen;

                uint32_t node_ts = table.timeline.record(ts_ns);
                SealedRecord rec;
                rec.type_id = type;
                rec.time_node = node_ts;
                if (!rec.vor_blob.ingestBinary(sealed_blob, InputPort::IngestBinary)) {
                    return false;
                }
                table.chronological_index[node_ts] = key;
                table.records[std::move(key)] = std::move(rec);
            }
        }
        return true;
    }

    bool loadSchemaV3(const std::vector<uint8_t>& body) {
        if (body.size() < sizeof(uint32_t)) return false;
        uint32_t num_tables = 0;
        std::memcpy(&num_tables, body.data(), sizeof(uint32_t));
        const uint8_t* ptr = body.data() + sizeof(uint32_t);
        const uint8_t* end = body.data() + body.size();

        for (uint32_t t = 0; t < num_tables; ++t) {
            if (ptr + sizeof(uint32_t) > end) return false;
            uint32_t tlen = 0;
            std::memcpy(&tlen, ptr, sizeof(uint32_t)); ptr += sizeof(uint32_t);
            if (ptr + tlen + 1 + sizeof(uint32_t) > end) return false;
            std::string table_name(reinterpret_cast<const char*>(ptr), tlen); ptr += tlen;
            const uint8_t mode_raw = *ptr; ptr += 1;
            if (mode_raw > static_cast<uint8_t>(TableMode::Deleted)) return false;
            uint32_t count = 0;
            std::memcpy(&count, ptr, sizeof(uint32_t)); ptr += sizeof(uint32_t);

            auto& table = tables_[std::move(table_name)];
            table.mode = static_cast<TableMode>(mode_raw);

            for (uint32_t i = 0; i < count; ++i) {
                if (ptr + sizeof(uint32_t) > end) return false;
                uint32_t klen = 0;
                std::memcpy(&klen, ptr, sizeof(uint32_t)); ptr += sizeof(uint32_t);
                if (ptr + klen + 1 + sizeof(int64_t) + sizeof(uint32_t) > end) return false;
                std::string key(reinterpret_cast<const char*>(ptr), klen); ptr += klen;
                uint8_t type = *ptr; ptr += 1;
                if (type > 6) return false;

                int64_t ts_ns = 0;
                std::memcpy(&ts_ns, ptr, sizeof(int64_t)); ptr += sizeof(int64_t);

                uint32_t blen = 0;
                std::memcpy(&blen, ptr, sizeof(uint32_t)); ptr += sizeof(uint32_t);
                if (ptr + blen > end) return false;

                const std::span<const uint8_t> sealed_blob(ptr, blen);
                ptr += blen;

                uint32_t node_ts = table.timeline.record(ts_ns);
                SealedRecord rec;
                rec.type_id = type;
                rec.time_node = node_ts;
                if (!rec.vor_blob.ingestBinary(sealed_blob, InputPort::IngestBinary)) {
                    return false;
                }
                table.chronological_index[node_ts] = key;
                table.records[std::move(key)] = std::move(rec);
            }

            if (ptr + sizeof(uint32_t) > end) return false;
            uint32_t tombstone_count = 0;
            std::memcpy(&tombstone_count, ptr, sizeof(uint32_t)); ptr += sizeof(uint32_t);
            for (uint32_t i = 0; i < tombstone_count; ++i) {
                if (ptr + sizeof(uint32_t) > end) return false;
                uint32_t klen = 0;
                std::memcpy(&klen, ptr, sizeof(uint32_t)); ptr += sizeof(uint32_t);
                if (ptr + klen > end) return false;
                table.tombstones.emplace(reinterpret_cast<const char*>(ptr), klen);
                ptr += klen;
            }
        }
        return true;
    }

    [[nodiscard]] bool hasOverlayMetadataLocked() const noexcept {
        for (const auto& [_, table] : tables_) {
            if (table.mode != TableMode::Merged || !table.tombstones.empty()) return true;
        }
        return false;
    }

public:
    VorDB() = default;

    [[nodiscard]] static security::MemoryTelemetry ramSecurityStatus() noexcept {
        return security::getMemoryTelemetry();
    }

    bool createTable(std::string_view table_name) {
        if (table_name.empty()) return false;
        std::unique_lock lock(mtx_);
        auto [it, inserted] = tables_.try_emplace(std::string(table_name));
        if (inserted) return true;
        if (it->second.mode == TableMode::Deleted) {
            it->second.clearRecordsSafe();
            it->second.mode = TableMode::Detached;
            return true;
        }
        return false;
    }

    bool dropTable(std::string_view table_name) {
        std::unique_lock lock(mtx_);
        auto it = tables_.find(std::string(table_name));
        if (it == tables_.end() || it->second.mode == TableMode::Deleted) return false;
        it->second.clearSafe();
        tables_.erase(it);
        return true;
    }

    [[nodiscard]] bool hasTable(std::string_view table_name) const {
        std::shared_lock lock(mtx_);
        auto it = tables_.find(std::string(table_name));
        return it != tables_.end() && it->second.mode != TableMode::Deleted;
    }

    [[nodiscard]] bool hasTableEntry(std::string_view table_name, TableMode& mode) const {
        std::shared_lock lock(mtx_);
        auto it = tables_.find(std::string(table_name));
        if (it == tables_.end()) return false;
        mode = it->second.mode;
        return true;
    }

    [[nodiscard]] bool isTableDeleted(std::string_view table_name) const {
        std::shared_lock lock(mtx_);
        auto it = tables_.find(std::string(table_name));
        return it != tables_.end() && it->second.mode == TableMode::Deleted;
    }

    [[nodiscard]] bool hasOverlayMetadata() const {
        std::shared_lock lock(mtx_);
        return hasOverlayMetadataLocked();
    }

    [[nodiscard]] std::vector<std::string> tables() const {
        std::shared_lock lock(mtx_);
        std::vector<std::string> names;
        names.reserve(tables_.size());
        for (const auto& [name, table] : tables_) {
            if (table.mode != TableMode::Deleted) names.push_back(name);
        }
        return names;
    }

    [[nodiscard]] std::vector<std::string> tombstones(std::string_view table_name) const {
        std::shared_lock lock(mtx_);
        auto it = tables_.find(std::string(table_name));
        if (it == tables_.end()) return {};
        return {it->second.tombstones.begin(), it->second.tombstones.end()};
    }

    bool put(std::string_view table_name,
             std::string_view key,
             const VorCell& value,
             InputPort port = InputPort::PythonIn) {
        if (table_name.empty() || key.empty()) return false;

        std::vector<uint8_t> raw_bytes;
        bool valid = std::visit([&](const auto& v) -> bool {
            using T = std::decay_t<decltype(v)>;
            if (!VorTraits<T>::validate(v)) return false;
            raw_bytes = packValue(v);
            return true;
        }, value);

        if (!valid) return false;

        std::unique_lock lock(mtx_);
        auto& table = tables_[std::string(table_name)];
        if (table.mode == TableMode::Deleted) {
            table.clearRecordsSafe();
            table.mode = TableMode::Detached;
        }
        std::string key_str(key);
        table.tombstones.erase(key_str);

        if (auto it = table.records.find(key_str); it != table.records.end()) {
            table.chronological_index.erase(it->second.time_node);
            table.timeline.unlink(it->second.time_node);
            it->second.vor_blob.safeDestructor();
        }

        uint32_t new_node = table.timeline.record();
        auto& rec = table.records[key_str];
        rec.type_id = static_cast<uint8_t>(value.index());
        rec.time_node = new_node;

        if (!rec.vor_blob.setter(raw_bytes, port)) {
            table.timeline.unlink(new_node);
            table.records.erase(key_str);
            return false;
        }

        table.chronological_index[new_node] = std::move(key_str);
        return true;
    }

    bool putWithTimestamp(std::string_view table_name,
                          std::string_view key,
                          const VorCell& value,
                          int64_t timestamp_ns,
                          InputPort port = InputPort::PythonIn) {
        if (table_name.empty() || key.empty()) return false;

        std::vector<uint8_t> raw_bytes;
        bool valid = std::visit([&](const auto& v) -> bool {
            using T = std::decay_t<decltype(v)>;
            if (!VorTraits<T>::validate(v)) return false;
            raw_bytes = packValue(v);
            return true;
        }, value);
        if (!valid) return false;

        std::unique_lock lock(mtx_);
        auto& table = tables_[std::string(table_name)];
        if (table.mode == TableMode::Deleted) {
            table.clearRecordsSafe();
            table.mode = TableMode::Detached;
        }
        std::string key_str(key);
        table.tombstones.erase(key_str);
        if (auto it = table.records.find(key_str); it != table.records.end()) {
            table.chronological_index.erase(it->second.time_node);
            table.timeline.unlink(it->second.time_node);
            it->second.vor_blob.safeDestructor();
        }
        uint32_t new_node = table.timeline.record(timestamp_ns);
        auto& rec = table.records[key_str];
        rec.type_id = static_cast<uint8_t>(value.index());
        rec.time_node = new_node;
        if (!rec.vor_blob.setter(raw_bytes, port)) {
            table.timeline.unlink(new_node);
            table.records.erase(key_str);
            return false;
        }
        table.chronological_index[new_node] = std::move(key_str);
        return true;
    }

    bool get(std::string_view table_name,
             std::string_view key,
             VorCell& output,
             OutputPort port = OutputPort::PythonOut) const {
        std::shared_lock lock(mtx_);
        auto it_table = tables_.find(std::string(table_name));
        if (it_table == tables_.end() || it_table->second.mode == TableMode::Deleted) return false;

        auto it_rec = it_table->second.records.find(key);
        if (it_rec == it_table->second.records.end()) return false;

        return extractCell(it_rec->second, output, port);
    }

    [[nodiscard]] LookupState lookup(std::string_view table_name,
                                     std::string_view key,
                                     VorCell& output,
                                     OutputPort port = OutputPort::PythonOut) const {
        std::shared_lock lock(mtx_);
        auto it_table = tables_.find(std::string(table_name));
        if (it_table == tables_.end() || it_table->second.mode == TableMode::Deleted) {
            return LookupState::Missing;
        }
        if (auto it_rec = it_table->second.records.find(key);
            it_rec != it_table->second.records.end()) {
            return extractCell(it_rec->second, output, port)
                       ? LookupState::Value
                       : LookupState::Missing;
        }
        if (it_table->second.tombstones.contains(key)) return LookupState::Tombstone;
        return LookupState::Missing;
    }

    bool markKeyTombstone(std::string_view table_name, std::string_view key) {
        if (table_name.empty() || key.empty()) return false;
        std::unique_lock lock(mtx_);
        auto& table = tables_[std::string(table_name)];
        if (table.mode == TableMode::Deleted) return false;
        std::string key_str(key);
        if (auto it = table.records.find(key_str); it != table.records.end()) {
            table.chronological_index.erase(it->second.time_node);
            table.timeline.unlink(it->second.time_node);
            it->second.vor_blob.safeDestructor();
            table.records.erase(it);
        }
        table.tombstones.insert(std::move(key_str));
        return true;
    }

    bool clearKeyTombstone(std::string_view table_name, std::string_view key) {
        std::unique_lock lock(mtx_);
        auto it = tables_.find(std::string(table_name));
        if (it == tables_.end()) return false;
        return it->second.tombstones.erase(std::string(key)) > 0;
    }

    bool markTableDeleted(std::string_view table_name) {
        if (table_name.empty()) return false;
        std::unique_lock lock(mtx_);
        auto& table = tables_[std::string(table_name)];
        table.clearRecordsSafe();
        table.mode = TableMode::Deleted;
        return true;
    }

    bool erase(std::string_view table_name, std::string_view key) {
        std::unique_lock lock(mtx_);
        auto it_table = tables_.find(std::string(table_name));
        if (it_table == tables_.end() || it_table->second.mode == TableMode::Deleted) return false;

        auto& table = it_table->second;
        auto it_rec = table.records.find(key);
        if (it_rec == table.records.end()) return false;

        table.chronological_index.erase(it_rec->second.time_node);
        table.timeline.unlink(it_rec->second.time_node);
        it_rec->second.vor_blob.safeDestructor();
        table.records.erase(it_rec);
        return true;
    }

    [[nodiscard]] std::vector<QueryResult> scanPrefix(
        std::string_view table_name,
        std::string_view prefix,
        std::size_t limit = 0,
        OutputPort port = OutputPort::PythonOut) const {

        std::shared_lock lock(mtx_);
        std::vector<QueryResult> results;
        auto it_table = tables_.find(std::string(table_name));
        if (it_table == tables_.end() || it_table->second.mode == TableMode::Deleted) return results;

        const auto& table = it_table->second;
        for (auto it = table.records.lower_bound(prefix); it != table.records.end(); ++it) {
            if (!it->first.starts_with(prefix)) break;

            VorCell val;
            if (extractCell(it->second, val, port)) {
                int64_t ts = (it->second.time_node != core::NULL_NODE)
                                 ? table.timeline.get(it->second.time_node).timestamp_ns
                                 : 0;
                results.push_back({it->first, std::move(val), ts});
                if (limit > 0 && results.size() >= limit) break;
            }
        }
        return results;
    }

    [[nodiscard]] std::vector<QueryResult> scanRange(
        std::string_view table_name,
        std::string_view inclusive_start,
        std::string_view exclusive_end,
        std::size_t limit = 0,
        OutputPort port = OutputPort::PythonOut) const {

        std::shared_lock lock(mtx_);
        std::vector<QueryResult> results;
        auto it_table = tables_.find(std::string(table_name));
        if (it_table == tables_.end() || it_table->second.mode == TableMode::Deleted) return results;

        const auto& table = it_table->second;
        for (auto it = table.records.lower_bound(inclusive_start); it != table.records.end(); ++it) {
            if (!exclusive_end.empty() && it->first >= exclusive_end) break;

            VorCell val;
            if (extractCell(it->second, val, port)) {
                int64_t ts = (it->second.time_node != core::NULL_NODE)
                                 ? table.timeline.get(it->second.time_node).timestamp_ns
                                 : 0;
                results.push_back({it->first, std::move(val), ts});
                if (limit > 0 && results.size() >= limit) break;
            }
        }
        return results;
    }

    [[nodiscard]] std::vector<QueryResult> lastN(
        std::string_view table_name,
        std::size_t n,
        OutputPort port = OutputPort::PythonOut) const {

        std::shared_lock lock(mtx_);
        std::vector<QueryResult> results;
        if (n == 0) return results;

        auto it_table = tables_.find(std::string(table_name));
        if (it_table == tables_.end() || it_table->second.mode == TableMode::Deleted) return results;

        const auto& table = it_table->second;
        uint32_t curr = table.timeline.newest();

        while (curr != core::NULL_NODE && results.size() < n) {
            const auto& node = table.timeline.get(curr);
            if (auto it_key = table.chronological_index.find(curr);
                it_key != table.chronological_index.end()) {
                if (auto it_rec = table.records.find(it_key->second);
                    it_rec != table.records.end()) {
                    VorCell val;
                    if (extractCell(it_rec->second, val, port)) {
                        results.push_back({it_key->second, std::move(val), node.timestamp_ns});
                    }
                }
            }
            curr = node.prev;
        }
        return results;
    }

    std::size_t purgeBefore(std::string_view table_name, int64_t timestamp_limit_ns) {
        std::unique_lock lock(mtx_);
        auto it_table = tables_.find(std::string(table_name));
        if (it_table == tables_.end() || it_table->second.mode == TableMode::Deleted) return 0;

        auto& table = it_table->second;
        std::size_t removed = 0;
        uint32_t curr = table.timeline.oldest();

        while (curr != core::NULL_NODE) {
            const auto& node = table.timeline.get(curr);
            if (node.timestamp_ns >= timestamp_limit_ns) {
                break;
            }

            uint32_t next = node.next;

            if (auto it_key = table.chronological_index.find(curr);
                it_key != table.chronological_index.end()) {
                if (auto it_rec = table.records.find(it_key->second);
                    it_rec != table.records.end()) {
                    it_rec->second.vor_blob.safeDestructor();
                    table.records.erase(it_rec);
                }
                table.chronological_index.erase(it_key);
            }

            table.timeline.unlink(curr);
            removed++;
            curr = next;
        }

        return removed;
    }

    std::size_t purgeExpired(std::string_view table_name, int64_t ttl_seconds) {
        if (ttl_seconds <= 0) return 0;
        const auto now = std::chrono::system_clock::now().time_since_epoch();
        const int64_t now_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(now).count();
        const int64_t ttl_ns = ttl_seconds * 1'000'000'000LL;
        return purgeBefore(table_name, now_ns - ttl_ns);
    }

    bool put(const std::string& key, const VorCell& value, InputPort port = InputPort::PythonIn) {
        return put(DEFAULT_TABLE, key, value, port);
    }

    bool get(const std::string& key, VorCell& output, OutputPort port = OutputPort::PythonOut) const {
        return get(DEFAULT_TABLE, key, output, port);
    }

    bool erase(const std::string& key) {
        return erase(DEFAULT_TABLE, key);
    }

    void clear() noexcept {
        std::unique_lock lock(mtx_);
        clearWithoutLock();
    }

    [[nodiscard]] std::size_t size(std::string_view table_name = DEFAULT_TABLE) const {
        std::shared_lock lock(mtx_);
        auto it = tables_.find(std::string(table_name));
        return (it != tables_.end() && it->second.mode != TableMode::Deleted)
                   ? it->second.records.size()
                   : 0;
    }

    [[nodiscard]] std::size_t totalRecords() const noexcept {
        std::shared_lock lock(mtx_);
        std::size_t total = 0;
        for (const auto& [_, table] : tables_) {
            if (table.mode != TableMode::Deleted) total += table.records.size();
        }
        return total;
    }

    [[nodiscard]] bool contains(std::string_view key, std::string_view table_name = DEFAULT_TABLE) const {
        std::shared_lock lock(mtx_);
        auto it = tables_.find(std::string(table_name));
        return (it != tables_.end()) && it->second.mode != TableMode::Deleted &&
               it->second.records.contains(key);
    }

    [[nodiscard]] std::vector<std::string> keys(std::string_view table_name = DEFAULT_TABLE) const {
        std::shared_lock lock(mtx_);
        std::vector<std::string> keys_list;
        auto it = tables_.find(std::string(table_name));
        if (it == tables_.end() || it->second.mode == TableMode::Deleted) return keys_list;

        keys_list.reserve(it->second.records.size());
        for (const auto& [k, _] : it->second.records) keys_list.push_back(k);
        return keys_list;
    }

    [[nodiscard]] std::vector<uint8_t> packDB() const {
        std::shared_lock lock(mtx_);
        const bool use_v3 = hasOverlayMetadataLocked();
        std::vector<uint8_t> body;
        uint32_t num_tables = static_cast<uint32_t>(tables_.size());
        body.resize(sizeof(uint32_t));
        std::memcpy(body.data(), &num_tables, sizeof(uint32_t));

        for (const auto& [table_name, table] : tables_) {
            uint32_t tlen = static_cast<uint32_t>(table_name.size());
            uint32_t count = static_cast<uint32_t>(table.records.size());

            std::size_t table_pos = body.size();
            if (use_v3) {
                body.resize(table_pos + sizeof(uint32_t) + tlen + 1 + sizeof(uint32_t));
            } else {
                body.resize(table_pos + sizeof(uint32_t) + tlen + sizeof(uint32_t));
            }
            uint8_t* table_ptr = body.data() + table_pos;

            std::memcpy(table_ptr, &tlen, sizeof(uint32_t));         table_ptr += sizeof(uint32_t);
            std::memcpy(table_ptr, table_name.data(), tlen);         table_ptr += tlen;
            if (use_v3) {
                *table_ptr = static_cast<uint8_t>(table.mode);       table_ptr += 1;
            }
            std::memcpy(table_ptr, &count, sizeof(uint32_t));

            for (const auto& [key, rec] : table.records) {
                auto sealed_blob = rec.vor_blob.exportBinary(OutputPort::AuditExport);
                uint32_t klen = static_cast<uint32_t>(key.size());
                uint32_t blen = static_cast<uint32_t>(sealed_blob.size());
                int64_t ts_ns = (rec.time_node != core::NULL_NODE)
                                    ? table.timeline.get(rec.time_node).timestamp_ns
                                    : 0;

                std::size_t pos = body.size();
                body.resize(pos + sizeof(uint32_t) + klen + 1 + sizeof(int64_t) + sizeof(uint32_t) + blen);
                uint8_t* ptr = body.data() + pos;

                std::memcpy(ptr, &klen, sizeof(uint32_t));   ptr += sizeof(uint32_t);
                std::memcpy(ptr, key.data(), klen);          ptr += klen;
                *ptr = rec.type_id;                          ptr += 1;
                std::memcpy(ptr, &ts_ns, sizeof(int64_t));   ptr += sizeof(int64_t);
                std::memcpy(ptr, &blen, sizeof(uint32_t));   ptr += sizeof(uint32_t);
                std::memcpy(ptr, sealed_blob.data(), blen);
            }

            if (use_v3) {
                uint32_t tombstone_count = static_cast<uint32_t>(table.tombstones.size());
                std::size_t tpos = body.size();
                body.resize(tpos + sizeof(uint32_t));
                std::memcpy(body.data() + tpos, &tombstone_count, sizeof(uint32_t));
                for (const auto& tk : table.tombstones) {
                    uint32_t klen = static_cast<uint32_t>(tk.size());
                    std::size_t pos = body.size();
                    body.resize(pos + sizeof(uint32_t) + klen);
                    uint8_t* ptr = body.data() + pos;
                    std::memcpy(ptr, &klen, sizeof(uint32_t)); ptr += sizeof(uint32_t);
                    if (klen > 0) std::memcpy(ptr, tk.data(), klen);
                }
            }
        }

        lock.unlock();

        std::random_device rd;
        uint64_t seed = (static_cast<uint64_t>(rd()) << 32) | static_cast<uint64_t>(rd());
        if (seed == 0) seed = 0x123456789ABCDEF0ULL;

        uint64_t checksum = computeChecksum(body);
        applyVaultCipher(body, seed);

        std::vector<uint8_t> out(vault_format::HEADER_SIZE + body.size());
        std::memcpy(out.data(),      (use_v3 ? vault_format::MAGIC_V3.data()
                                             : vault_format::MAGIC_V2.data()), 8);
        std::memcpy(out.data() + 8,  &seed,     8);
        std::memcpy(out.data() + 16, &checksum, 8);
        std::memcpy(out.data() + 24, body.data(), body.size());
        return out;
    }

    bool unpackDB(const std::vector<uint8_t>& raw) {
        if (raw.size() < 24) return false;

        const bool is_v1 = (std::memcmp(raw.data(), vault_format::MAGIC_V1.data(), 8) == 0);
        const bool is_v2 = (std::memcmp(raw.data(), vault_format::MAGIC_V2.data(), 8) == 0);
        const bool is_v3 = (std::memcmp(raw.data(), vault_format::MAGIC_V3.data(), 8) == 0);
        if (!is_v1 && !is_v2 && !is_v3) return false;

        uint64_t seed = 0, expected_checksum = 0;
        std::memcpy(&seed,              raw.data() + 8,  8);
        std::memcpy(&expected_checksum, raw.data() + 16, 8);

        std::vector<uint8_t> body(raw.begin() + 24, raw.end());
        applyVaultCipher(body, seed);

        if (computeChecksum(body) != expected_checksum) return false;

        std::unique_lock lock(mtx_);
        clearWithoutLock();
        const bool ok = is_v3 ? loadSchemaV3(body)
                              : (is_v2 ? loadSchemaV2(body) : loadSchemaV1(body));
        if (!ok) {
            clearWithoutLock();
            return false;
        }
        return true;
    }
};

} // namespace vork
