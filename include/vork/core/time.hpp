#pragma once

#include <atomic>
#include <chrono>
#include <compare>
#include <cstdint>
#include <limits>
#include <span>
#include <vector>

namespace vork::core {

inline constexpr uint32_t NULL_NODE = std::numeric_limits<uint32_t>::max();

// Core clock: UTC and monotonic nanoseconds with atomic sequence
struct CoreClock {
    [[nodiscard]] static int64_t nowNs() noexcept {
        const auto now = std::chrono::system_clock::now().time_since_epoch();
        return std::chrono::duration_cast<std::chrono::nanoseconds>(now).count();
    }

    [[nodiscard]] static uint64_t nextSequence() noexcept {
        static std::atomic<uint64_t> counter{1};
        return counter.fetch_add(1, std::memory_order_relaxed);
    }
};

// Compact time node (24 bytes): no raw pointers, 100% serializable and mlock-friendly
struct alignas(8) TimeNode {
    int64_t timestamp_ns{0};      // Exact timestamp in nanoseconds
    uint64_t sequence{0};         // Strict ordering on collisions within the same nanosecond
    uint32_t prev{NULL_NODE};     // Index of the previous node in the arena
    uint32_t next{NULL_NODE};     // Index of the next node in the arena

    [[nodiscard]] constexpr auto operator<=>(const TimeNode& other) const noexcept {
        if (auto cmp = timestamp_ns <=> other.timestamp_ns; cmp != 0) return cmp;
        return sequence <=> other.sequence;
    }

    [[nodiscard]] constexpr bool operator==(const TimeNode& other) const noexcept {
        return timestamp_ns == other.timestamp_ns && sequence == other.sequence;
    }
};

static_assert(sizeof(TimeNode) == 24, "TimeNode must be exactly 24 bytes");

// Contiguous timeline (doubly linked list over an indexed arena)
class Timeline {
private:
    std::vector<TimeNode> arena_;
    std::vector<uint32_t> free_slots_; // O(1) reuse of deleted nodes
    uint32_t head_{NULL_NODE};
    uint32_t tail_{NULL_NODE};
    uint32_t active_count_{0};

public:
    Timeline() = default;

    explicit Timeline(size_t initial_capacity) {
        arena_.reserve(initial_capacity);
    }

    // Inserts a new event at the end of the timeline in O(1)
    [[nodiscard]] uint32_t record(int64_t ts_ns = CoreClock::nowNs()) {
        TimeNode node{
            .timestamp_ns = ts_ns,
            .sequence = CoreClock::nextSequence(),
            .prev = tail_,
            .next = NULL_NODE
        };

        uint32_t idx = NULL_NODE;
        if (!free_slots_.empty()) {
            idx = free_slots_.back();
            free_slots_.pop_back();
            arena_[idx] = node;
        } else {
            idx = static_cast<uint32_t>(arena_.size());
            arena_.push_back(node);
        }

        if (tail_ != NULL_NODE) {
            arena_[tail_].next = idx;
        } else {
            head_ = idx;
        }
        tail_ = idx;
        ++active_count_;
        return idx;
    }

    // Unlinks a node in O(1) when a cell is deleted or updated in VorDB
    void unlink(uint32_t idx) noexcept {
        if (idx >= arena_.size()) return;
        auto& node = arena_[idx];

        if (node.prev != NULL_NODE) {
            arena_[node.prev].next = node.next;
        } else {
            head_ = node.next;
        }

        if (node.next != NULL_NODE) {
            arena_[node.next].prev = node.prev;
        } else {
            tail_ = node.prev;
        }

        // Explicit Nuller-style cleanup before recycling the slot
        node = TimeNode{};
        free_slots_.push_back(idx);
        --active_count_;
    }

    // Direct access to contiguous memory (useful for mlock() or KFileVault binary dump)
    [[nodiscard]] std::span<const TimeNode> rawBuffer() const noexcept {
        return arena_;
    }

    [[nodiscard]] const TimeNode& get(uint32_t idx) const noexcept {
        return arena_[idx];
    }

    [[nodiscard]] uint32_t oldest() const noexcept { return head_; }
    [[nodiscard]] uint32_t newest() const noexcept { return tail_; }
    [[nodiscard]] uint32_t activeCount() const noexcept { return active_count_; }
};

} // namespace vork::core
