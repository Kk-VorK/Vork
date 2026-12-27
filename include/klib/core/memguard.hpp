#pragma once

#include "platform.hpp"

#include <atomic>
#include <cstdint>
#include <cstring>

namespace klib::seguridad {

// Estado telemetrico global de la memoria protegida (listo para IPC en klibd)
struct TelemetriaMemoria {
    std::size_t tamano_pagina_bytes{4096};
    uint64_t bloques_anclados_mlock{0};
    uint64_t bloques_excluidos_dump{0};
    uint64_t degradaciones_mlock{0}; // Veces que el kernel denego mlock/VirtualLock
    bool soporte_posix_activo{platform::kHasMemoryLock};
};

namespace detail {
    inline std::atomic<uint64_t> g_bloques_anclados{0};
    inline std::atomic<uint64_t> g_bloques_dump_excluidos{0};
    inline std::atomic<uint64_t> g_degradaciones_mlock{0};

    [[nodiscard]] inline std::size_t obtenerTamanoPagina() noexcept {
        static const std::size_t page_sz = platform::page_size();
        return page_sz;
    }

    // Alinea un rango [ptr, ptr + len) a fronteras exactas de pagina del kernel
    // (4 KB / 16 KB en RPi5 / 64 KB en algunas arquitecturas).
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
    bool anclado_ram{false};      // Escalon 2: mlock/VirtualLock activo (sin swap)
    bool excluido_coredump{false}; // Escalon 1: MADV_DONTDUMP activo
    bool degradado{false};         // True si el anclaje fallo y se degrado elegantemente
};

// Blinda un bloque de RAM aplicando exclusion de volcado y anclaje fisico con
// degradacion elegante. La exclusion MADV_DONTDUMP solo esta disponible en Linux.
[[nodiscard]] inline EstadoBlindaje blindarRegionRAM(void* ptr, std::size_t len) noexcept {
    EstadoBlindaje estado{};
    uintptr_t base = 0;
    std::size_t len_pag = 0;
    if (!detail::alinearAPagina(ptr, len, base, len_pag)) return estado;

    void* addr = reinterpret_cast<void*>(base);

    // Escalon 1: Excluir paginas de volcados core dump (no requiere privilegios)
    if (platform::kHasDumpExclusion && platform::exclude_from_core_dumps(addr, len_pag)) {
        estado.excluido_coredump = true;
        detail::g_bloques_dump_excluidos.fetch_add(1, std::memory_order_relaxed);
    }

    // Escalon 2: Anclar en RAM fisica para impedir volcado a swap
    if (platform::lock_memory(addr, len_pag)) {
        estado.anclado_ram = true;
        detail::g_bloques_anclados.fetch_add(1, std::memory_order_relaxed);
    } else {
        // Degradacion elegante: registramos en telemetria pero no abortamos
        estado.degradado = true;
        detail::g_degradaciones_mlock.fetch_add(1, std::memory_order_relaxed);
    }
    return estado;
}

// Libera el anclaje de pagina y restaura el comportamiento normal antes de liberar memoria
inline void desblindarRegionRAM(void* ptr, std::size_t len, const EstadoBlindaje& estado) noexcept {
    uintptr_t base = 0;
    std::size_t len_pag = 0;
    if (!detail::alinearAPagina(ptr, len, base, len_pag)) return;

    void* addr = reinterpret_cast<void*>(base);

    if (estado.anclado_ram && platform::unlock_memory(addr, len_pag)) {
        detail::g_bloques_anclados.fetch_sub(1, std::memory_order_relaxed);
    }
    if (estado.excluido_coredump && platform::kHasDumpExclusion &&
        platform::restore_core_dumps(addr, len_pag)) {
        detail::g_bloques_dump_excluidos.fetch_sub(1, std::memory_order_relaxed);
    }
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
