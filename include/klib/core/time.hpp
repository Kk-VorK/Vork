#pragma once

#include <atomic>
#include <chrono>
#include <compare>
#include <cstdint>
#include <limits>
#include <span>
#include <vector>

namespace klib::core {

inline constexpr uint32_t NODO_NULO = std::numeric_limits<uint32_t>::max();

// Reloj de núcleo: nanosegundos UTC y monotónicos con secuencia atómica
struct RelojCore {
    [[nodiscard]] static int64_t ahoraNs() noexcept {
        const auto ahora = std::chrono::system_clock::now().time_since_epoch();
        return std::chrono::duration_cast<std::chrono::nanoseconds>(ahora).count();
    }

    [[nodiscard]] static uint64_t siguienteSecuencia() noexcept {
        static std::atomic<uint64_t> contador{1};
        return contador.fetch_add(1, std::memory_order_relaxed);
    }
};

// Nodo temporal compacto (24 bytes): sin punteros crudos, 100% serializable y mlock-friendly
struct alignas(8) NodoTemporal {
    int64_t timestamp_ns{0};      // Marca temporal exacta en nanosegundos
    uint64_t secuencia{0};        // Orden estricto si hay colisión en el mismo nanosegundo
    uint32_t prev{NODO_NULO};     // Índice del nodo anterior en la arena
    uint32_t next{NODO_NULO};     // Índice del nodo siguiente en la arena

    [[nodiscard]] constexpr auto operator<=>(const NodoTemporal& other) const noexcept {
        if (auto cmp = timestamp_ns <=> other.timestamp_ns; cmp != 0) return cmp;
        return secuencia <=> other.secuencia;
    }

    [[nodiscard]] constexpr bool operator==(const NodoTemporal& other) const noexcept {
        return timestamp_ns == other.timestamp_ns && secuencia == other.secuencia;
    }
};

static_assert(sizeof(NodoTemporal) == 24, "NodoTemporal debe medir exactamente 24 bytes");

// Línea temporal contigua (lista doblemente enlazada sobre arena indexada)
class LineaTemporal {
private:
    std::vector<NodoTemporal> arena_;
    std::vector<uint32_t> huecos_libres_; // Reutilización O(1) de nodos borrados
    uint32_t head_{NODO_NULO};
    uint32_t tail_{NODO_NULO};
    uint32_t activos_{0};

public:
    LineaTemporal() = default;

    explicit LineaTemporal(size_t capacidad_inicial) {
        arena_.reserve(capacidad_inicial);
    }

    // Inserta un nuevo evento al final de la línea temporal en O(1)
    [[nodiscard]] uint32_t registrar(int64_t ts_ns = RelojCore::ahoraNs()) {
        NodoTemporal nuevo{
            .timestamp_ns = ts_ns,
            .secuencia = RelojCore::siguienteSecuencia(),
            .prev = tail_,
            .next = NODO_NULO
        };

        uint32_t idx = NODO_NULO;
        if (!huecos_libres_.empty()) {
            idx = huecos_libres_.back();
            huecos_libres_.pop_back();
            arena_[idx] = nuevo;
        } else {
            idx = static_cast<uint32_t>(arena_.size());
            arena_.push_back(nuevo);
        }

        if (tail_ != NODO_NULO) {
            arena_[tail_].next = idx;
        } else {
            head_ = idx;
        }
        tail_ = idx;
        ++activos_;
        return idx;
    }

    // Desenlaza un nodo en O(1) cuando se borra o actualiza una celda en VorDB
    void desenlazar(uint32_t idx) noexcept {
        if (idx >= arena_.size()) return;
        auto& nodo = arena_[idx];

        if (nodo.prev != NODO_NULO) {
            arena_[nodo.prev].next = nodo.next;
        } else {
            head_ = nodo.next;
        }

        if (nodo.next != NODO_NULO) {
            arena_[nodo.next].prev = nodo.prev;
        } else {
            tail_ = nodo.prev;
        }

        // Limpieza explícita estilo Nuller antes de reciclar el hueco
        nodo = NodoTemporal{};
        huecos_libres_.push_back(idx);
        --activos_;
    }

    // Acceso directo a memoria contigua (útil para mlock() o volcado binario KFileVault)
    [[nodiscard]] std::span<const NodoTemporal> bufferCrudo() const noexcept {
        return arena_;
    }

    [[nodiscard]] const NodoTemporal& obtener(uint32_t idx) const noexcept {
        return arena_[idx];
    }

    [[nodiscard]] uint32_t masAntiguo() const noexcept { return head_; }
    [[nodiscard]] uint32_t masReciente() const noexcept { return tail_; }
    [[nodiscard]] uint32_t totalActivos() const noexcept { return activos_; }
};

} // namespace klib::core
