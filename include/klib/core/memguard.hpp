#pragma once

#include "platform.hpp"

#include <atomic>
#include <cstdint>
#include <cstring>

namespace klib::security {

// Global telemetry state for protected memory (ready for IPC in klibd)
struct MemoryTelemetry {
    std::size_t page_size_bytes{4096};
    uint64_t mlock_locked_blocks{0};
    uint64_t dump_excluded_blocks{0};
    uint64_t mlock_degradations{0}; // Number of times the kernel denied mlock/VirtualLock
    bool posix_support_active{platform::kHasMemoryLock};
};

namespace detail {
    inline std::atomic<uint64_t> g_locked_blocks{0};
    inline std::atomic<uint64_t> g_dump_excluded_blocks{0};
    inline std::atomic<uint64_t> g_mlock_degradations{0};

    [[nodiscard]] inline std::size_t getPageSize() noexcept {
        static const std::size_t page_sz = platform::page_size();
        return page_sz;
    }

    // Aligns a range [ptr, ptr + len) to exact kernel page boundaries
    // (4 KB / 16 KB on RPi5 / 64 KB on some architectures).
    inline bool alignToPage(const void* ptr, std::size_t len,
                            uintptr_t& aligned_base, std::size_t& aligned_len) noexcept {
        if (!ptr || len == 0) return false;
        const std::size_t page_sz = getPageSize();
        const uintptr_t addr = reinterpret_cast<uintptr_t>(ptr);
        const uintptr_t mask = static_cast<uintptr_t>(page_sz - 1);

        aligned_base = addr & ~mask;
        const uintptr_t end = (addr + len + mask) & ~mask;
        aligned_len = static_cast<std::size_t>(end - aligned_base);
        return aligned_len > 0;
    }
} // namespace detail

// Individual lock result per block
struct MemoryLockStatus {
    bool ram_locked{false};         // Step 2: mlock/VirtualLock active (no swap)
    bool coredump_excluded{false};  // Step 1: MADV_DONTDUMP active
    bool degraded{false};           // True if locking failed and degraded gracefully
};

// Locks a RAM block by excluding it from dumps and physically locking it with
// graceful degradation. MADV_DONTDUMP dump exclusion is only available on Linux.
[[nodiscard]] inline MemoryLockStatus lockMemoryRegion(void* ptr, std::size_t len) noexcept {
    MemoryLockStatus status{};
    uintptr_t base = 0;
    std::size_t page_len = 0;
    if (!detail::alignToPage(ptr, len, base, page_len)) return status;

    void* addr = reinterpret_cast<void*>(base);

    // Step 1: Exclude pages from core dumps (no privileges required)
    if (platform::kHasDumpExclusion && platform::exclude_from_core_dumps(addr, page_len)) {
        status.coredump_excluded = true;
        detail::g_dump_excluded_blocks.fetch_add(1, std::memory_order_relaxed);
    }

    // Step 2: Lock into physical RAM to prevent swapping to disk
    if (platform::lock_memory(addr, page_len)) {
        status.ram_locked = true;
        detail::g_locked_blocks.fetch_add(1, std::memory_order_relaxed);
    } else {
        // Graceful degradation: record in telemetry but do not abort
        status.degraded = true;
        detail::g_mlock_degradations.fetch_add(1, std::memory_order_relaxed);
    }
    return status;
}

// Releases page locking and restores normal behavior before freeing memory
inline void unlockMemoryRegion(void* ptr, std::size_t len, const MemoryLockStatus& status) noexcept {
    uintptr_t base = 0;
    std::size_t page_len = 0;
    if (!detail::alignToPage(ptr, len, base, page_len)) return;

    void* addr = reinterpret_cast<void*>(base);

    if (status.ram_locked && platform::unlock_memory(addr, page_len)) {
        detail::g_locked_blocks.fetch_sub(1, std::memory_order_relaxed);
    }
    if (status.coredump_excluded && platform::kHasDumpExclusion &&
        platform::restore_core_dumps(addr, page_len)) {
        detail::g_dump_excluded_blocks.fetch_sub(1, std::memory_order_relaxed);
    }
}

// Atomic telemetry snapshot for klibd and Python IPC reports
[[nodiscard]] inline MemoryTelemetry getMemoryTelemetry() noexcept {
    MemoryTelemetry tm{};
    tm.page_size_bytes = detail::getPageSize();
    tm.mlock_locked_blocks = detail::g_locked_blocks.load(std::memory_order_relaxed);
    tm.dump_excluded_blocks = detail::g_dump_excluded_blocks.load(std::memory_order_relaxed);
    tm.mlock_degradations = detail::g_mlock_degradations.load(std::memory_order_relaxed);
    return tm;
}

} // namespace klib::security
