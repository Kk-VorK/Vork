#pragma once

#include <atomic>
#include <cstdint>
#include <cstring>

#if defined(__linux__) || defined(__unix__)
#include <sys/mman.h>
#include <unistd.h>
#define KLIB_HAS_POSIX_MMAN 1
#else
#define KLIB_HAS_POSIX_MMAN 0
#endif

namespace klib::seguridad {

// Estado telemetrico global de la memoria protegida (listo para IPC en klibd)
struct TelemetriaMemoria {
    std::size_t tamano_pagina_bytes{4096};
    uint64_t bloques_anclados_mlock{0};
    uint64_t bloques_excluidos_dump{0};
    uint64_t degradaciones_mlock{0}; // Veces que el kernel denego mlock (ulimit -l / EPERM)
    bool soporte_posix_activo{KLIB_HAS_POSIX_MMAN == 1};
};

namespace detail {
    inline std::atomic<uint64_t> g_bloques_anclados{0};
    inline std::atomic<uint64_t> g_bloques_dump_excluidos{0};
    inline std::atomic<uint64_t> g_degradaciones_mlock{0};

    [[nodiscard]] inline std::size_t obtenerTamanoPagina() noexcept {
#if KLIB_HAS_POSIX_MMAN
        static const std::size_t page_sz = []() noexcept -> std::size_t {
            long sz = ::sysconf(_SC_PAGESIZE);
            return (sz > 0) ? static_cast<std::size_t>(sz) : 4096;
        }();
        return page_sz;
#else
        return 4096;
#endif
    }

    // Alinea un rango [ptr, ptr + len) a fronteras exactas de pagina del kernel (4KB / 16KB en RPi5)
    inline bool alinearAPagina(const void* ptr, std::size_t len,
                               uintptr_t& base_alineada, std::size_t& len_alineada) noexcept {
        if (!ptr || len == 0) return false;
        const std::size_t page_sz = obtenerTamanoPagina();
        const uintptr_t addr = reinterpret_cast<uintptr_t>(ptr);
        const uintptr_t mask = static_cast<uintptr_t>(page_sz - 1);

        base_alineada = addr & ~mask;
        const uintptr_t fin = (addr + len + mask) & ~mask;
        len_alineada = static_cast<std::size_t>(fin - base_alineada);
        return len_alineada > 0;
    }
} // namespace detail

// Resultado individual de blindaje por bloque
struct EstadoBlindaje {
    bool anclado_ram{false};      // Escalon 2: mlock() activo (sin swap)
    bool excluido_coredump{false}; // Escalon 1: MADV_DONTDUMP activo
    bool degradado{false};         // True si mlock() fallo y se degrado elegantemente
};

// Blinda un bloque de RAM aplicando MADV_DONTDUMP y mlock() con degradacion elegante
[[nodiscard]] inline EstadoBlindaje blindarRegionRAM(void* ptr, std::size_t len) noexcept {
    EstadoBlindaje estado{};
#if KLIB_HAS_POSIX_MMAN
    uintptr_t base = 0;
    std::size_t len_pag = 0;
    if (!detail::alinearAPagina(ptr, len, base, len_pag)) return estado;

    void* addr = reinterpret_cast<void*>(base);

#if defined(MADV_DONTDUMP)
    // Escalon 1: Excluir paginas de volcados core dump (no requiere privilegios)
    if (::madvise(addr, len_pag, MADV_DONTDUMP) == 0) {
        estado.excluido_coredump = true;
        detail::g_bloques_dump_excluidos.fetch_add(1, std::memory_order_relaxed);
    }
#endif

    // Escalon 2: Anclar en RAM fisica para impedir volcado a swap
    if (::mlock(addr, len_pag) == 0) {
        estado.anclado_ram = true;
        detail::g_bloques_anclados.fetch_add(1, std::memory_order_relaxed);
    } else {
        // Degradacion elegante: registramos en telemetria pero no abortamos
        estado.degradado = true;
        detail::g_degradaciones_mlock.fetch_add(1, std::memory_order_relaxed);
    }
#else
    (void)ptr;
    (void)len;
    estado.degradado = true;
#endif
    return estado;
}

// Libera el anclaje de pagina y restaura el comportamiento normal antes de liberar memoria
inline void desblindarRegionRAM(void* ptr, std::size_t len, const EstadoBlindaje& estado) noexcept {
#if KLIB_HAS_POSIX_MMAN
    uintptr_t base = 0;
    std::size_t len_pag = 0;
    if (!detail::alinearAPagina(ptr, len, base, len_pag)) return;

    void* addr = reinterpret_cast<void*>(base);

    if (estado.anclado_ram) {
        ::munlock(addr, len_pag);
        detail::g_bloques_anclados.fetch_sub(1, std::memory_order_relaxed);
    }
#if defined(MADV_DODUMP)
    if (estado.excluido_coredump) {
        ::madvise(addr, len_pag, MADV_DODUMP);
        detail::g_bloques_dump_excluidos.fetch_sub(1, std::memory_order_relaxed);
    }
#endif
#else
    (void)ptr;
    (void)len;
    (void)estado;
#endif
}

// Instantanea atomica de telemetria para reportes IPC de klibd y Python
[[nodiscard]] inline TelemetriaMemoria obtenerTelemetriaMemoria() noexcept {
    TelemetriaMemoria tm{};
    tm.tamano_pagina_bytes = detail::obtenerTamanoPagina();
    tm.bloques_anclados_mlock = detail::g_bloques_anclados.load(std::memory_order_relaxed);
    tm.bloques_excluidos_dump = detail::g_bloques_dump_excluidos.load(std::memory_order_relaxed);
    tm.degradaciones_mlock = detail::g_degradaciones_mlock.load(std::memory_order_relaxed);
    return tm;
}

} // namespace klib::seguridad
