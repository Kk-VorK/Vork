#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <random>
#include <sstream>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "memguard.hpp"
#include "traits.hpp"

namespace klib {

// ----------------------------------------------------------------------------
// 1. Enumeraciones de Geometría 3D (Bipirámide Triangular) y Matriz 3x3
// ----------------------------------------------------------------------------
enum class NodoBipiramide : std::size_t {
    Constructor = 0, // Polo Norte (+Z)
    Nuller      = 1, // Núcleo central (0, 0, 0)
    Setter      = 2, // Ecuador V1: Puerto único de entrada
    Aduana      = 3, // Ecuador V2: Formator (Sanitización) + Valor (Integridad)
    Getter      = 4, // Ecuador V3: Puerto único de salida
    Destructor  = 5  // Polo Sur (-Z)
};

enum class PuertoEntrada : std::size_t {
    IngestaBinaria = 0, // (0,0) Arriba-Izq
    Lector         = 1, // (0,1) Arriba
    PythonIn       = 2, // (0,2) Arriba-Der
    Digitor        = 3  // (1,0) Izquierda
};

enum class PuertoSalida : std::size_t {
    Visor                = 5, // (1,2) Derecha
    PythonOut            = 6, // (2,0) Abajo-Izq
    Impresor             = 7, // (2,1) Abajo
    ExportacionAuditoria = 8  // (2,2) Abajo-Der
};

// ----------------------------------------------------------------------------
// 2. Utilidades de Seguridad en Memoria (Secure Zeroing, Ofuscación y Checksum)
// ----------------------------------------------------------------------------
namespace seguridad {

    // Sobrescribe físicamente bytes en RAM evitando que el compilador lo optimice
    inline void borradoFisicoRAM(void* ptr, std::size_t tamano) noexcept {
        if (!ptr || tamano == 0) return;
        volatile unsigned char* p = static_cast<volatile unsigned char*>(ptr);
        for (std::size_t i = 0; i < tamano; ++i) {
            p[i] = 0;
        }
    }

    // Genera una clave de sesión aleatoria de 64 bits
    inline uint64_t generarClaveSesion() {
        std::random_device rd;
        std::mt19937_64 gen(rd());
        uint64_t clave = gen();
        return (clave == 0) ? 0x9E3779B97F4A7C15ULL : clave;
    }

    // Cifrado/Descifrado de flujo en RAM (XOR rotativo con clave de sesión)
    inline void aplicarFlujoXOR(std::vector<uint8_t>& buffer, uint64_t clave) noexcept {
        if (buffer.empty()) return;
        uint64_t estado = clave;
        for (std::size_t i = 0; i < buffer.size(); ++i) {
            estado ^= (estado << 13);
            estado ^= (estado >> 7);
            estado ^= (estado << 17);
            buffer[i] ^= static_cast<uint8_t>(estado & 0xFF);
        }
    }

    // Hash FNV-1a de 64 bits para integridad en Aduana
    inline uint64_t calcularIntegridad(const std::vector<uint8_t>& buffer) noexcept {
        uint64_t hash = 14695981039346656037ULL;
        for (uint8_t b : buffer) {
            hash ^= static_cast<uint64_t>(b);
            hash *= 1099511628211ULL;
        }
        return hash;
    }

} // namespace seguridad

// ----------------------------------------------------------------------------
// 3. Clase Principal: VorticeDato<T> (Gobernada por el contrato VortexCompatible)
// ----------------------------------------------------------------------------
template <VortexCompatible T>
class VorticeDato {
private:
    std::vector<uint8_t> payload_cifrado_{};
    seguridad::EstadoBlindaje blindaje_payload_{};
    uint64_t clave_sesion_{0};
    uint64_t checksum_integridad_{0};
    bool valido_{false};
    NodoBipiramide nodo_actual_{NodoBipiramide::Constructor};

    // Registro de actividad del macro-tablero 3x3 (9 celdas: 0-3 Entrada, 4 Núcleo, 5-8 Salida)
    std::array<uint64_t, 9> telemetria_tablero_{};

    // Transición interna hacia la Aduana (Formator + Valor) - Optimizado C++23 (Zero-Copy)
    bool procesarBytesEnAduana(std::vector<uint8_t>&& crudo) {
        nodo_actual_ = NodoBipiramide::Aduana;

        if (crudo.empty()) {
            anulacionNucleo();
            return false;
        }

        // 1. Cálculo de firma de integridad antes de cifrar
        checksum_integridad_ = seguridad::calcularIntegridad(crudo);

        // 2. Desblindaje y limpieza previa de RAM antes de reescribir
        if (!payload_cifrado_.empty()) {
            seguridad::borradoFisicoRAM(payload_cifrado_.data(), payload_cifrado_.size());
            seguridad::desblindarRegionRAM(payload_cifrado_.data(), payload_cifrado_.size(), blindaje_payload_);
            blindaje_payload_ = {};
        }

        clave_sesion_ = seguridad::generarClaveSesion();
        seguridad::aplicarFlujoXOR(crudo, clave_sesion_);

        payload_cifrado_ = std::move(crudo);
        // 3. Blindaje de página en kernel Linux (MADV_DONTDUMP + mlock con degradacion elegante)
        blindaje_payload_ = seguridad::blindarRegionRAM(payload_cifrado_.data(), payload_cifrado_.size());

        valido_ = true;
        telemetria_tablero_[4]++; // Celda central (1,1): Núcleo activo
        return true;
    }

    bool procesarEnAduana(const T& candidato) {
        nodo_actual_ = NodoBipiramide::Aduana;

        // 1. Validación semántica delegada al contrato VortexTraits<T>
        if (!VortexTraits<T>::validar(candidato)) {
            anulacionNucleo();
            return false;
        }

        // 2. Serialización a bytes mediante contrato (evitando copia si ya es vector<uint8_t>)
        if constexpr (std::is_same_v<T, std::vector<uint8_t>>) {
            std::vector<uint8_t> copia = candidato;
            return procesarBytesEnAduana(std::move(copia));
        } else {
            return procesarBytesEnAduana(VortexTraits<T>::toBytes(candidato));
        }
    }

    // Descifra temporalmente en memoria local y verifica integridad antes de entregar
    bool extraerDesdeGetter(T& destino) const {
        if (!valido_ || payload_cifrado_.empty()) return false;

        std::vector<uint8_t> copia = payload_cifrado_;
        // Blindar temporalmente el buffer en claro en RAM durante el descifrado
        auto blindaje_tmp = seguridad::blindarRegionRAM(copia.data(), copia.size());
        seguridad::aplicarFlujoXOR(copia, clave_sesion_);

        // Comprobación de integridad en el paso por Getter
        if (seguridad::calcularIntegridad(copia) != checksum_integridad_) {
            seguridad::borradoFisicoRAM(copia.data(), copia.size());
            seguridad::desblindarRegionRAM(copia.data(), copia.size(), blindaje_tmp);
            return false;
        }

        if constexpr (std::is_same_v<T, std::vector<uint8_t>>) {
            destino = std::move(copia);
            seguridad::desblindarRegionRAM(destino.data(), destino.size(), blindaje_tmp);
        } else {
            destino = VortexTraits<T>::fromBytes(copia);
            seguridad::borradoFisicoRAM(copia.data(), copia.size());
            seguridad::desblindarRegionRAM(copia.data(), copia.size(), blindaje_tmp);
        }
        return true;
    }

public:
    // --- POLO NORTE (+Z): Constructor ---
    VorticeDato() : nodo_actual_(NodoBipiramide::Constructor) {
        telemetria_tablero_.fill(0);
    }

    explicit VorticeDato(const T& inicial) : VorticeDato() {
        setter(inicial, PuertoEntrada::Digitor);
    }

    // Evitar copias accidentales de memoria cifrada sin control
    VorticeDato(const VorticeDato&) = delete;
    VorticeDato& operator=(const VorticeDato&) = delete;

    // Permitir movimiento seguro
    VorticeDato(VorticeDato&& otro) noexcept {
        *this = std::move(otro);
    }

    VorticeDato& operator=(VorticeDato&& otro) noexcept {
        if (this != &otro) {
            destructorSeguro();
            payload_cifrado_ = std::move(otro.payload_cifrado_);
            blindaje_payload_ = otro.blindaje_payload_;
            otro.blindaje_payload_ = {};
            clave_sesion_ = otro.clave_sesion_;
            checksum_integridad_ = otro.checksum_integridad_;
            valido_ = otro.valido_;
            nodo_actual_ = otro.nodo_actual_;
            telemetria_tablero_ = otro.telemetria_tablero_;
            otro.anulacionNucleo();
        }
        return *this;
    }

    // --- NÚCLEO CENTRAL (0,0,0): Nuller ---
    void anulacionNucleo() noexcept {
        nodo_actual_ = NodoBipiramide::Nuller;
        if (!payload_cifrado_.empty()) {
            seguridad::borradoFisicoRAM(payload_cifrado_.data(), payload_cifrado_.size());
            seguridad::desblindarRegionRAM(payload_cifrado_.data(), payload_cifrado_.size(), blindaje_payload_);
            blindaje_payload_ = {};
            payload_cifrado_.clear();
        }
        seguridad::borradoFisicoRAM(&clave_sesion_, sizeof(clave_sesion_));
        seguridad::borradoFisicoRAM(&checksum_integridad_, sizeof(checksum_integridad_));
        valido_ = false;
    }

    // --- ECUADOR V1: Setter (Puerto único de entrada con 4 canales del tablero) ---
    bool setter(const T& dato, PuertoEntrada puerto = PuertoEntrada::Digitor) {
        nodo_actual_ = NodoBipiramide::Setter;
        telemetria_tablero_[static_cast<std::size_t>(puerto)]++;
        return procesarEnAduana(dato);
    }

    // Ingesta directa desde flujo binario (Puerto IngestaBinaria / PythonIn)
    bool ingestarBinario(const std::vector<uint8_t>& bytes,
                         PuertoEntrada puerto = PuertoEntrada::IngestaBinaria) {
        nodo_actual_ = NodoBipiramide::Setter;
        telemetria_tablero_[static_cast<std::size_t>(puerto)]++;

        if constexpr (std::is_same_v<T, std::vector<uint8_t>>) {
            if (!VortexTraits<T>::validar(bytes)) {
                anulacionNucleo();
                return false;
            }
            std::vector<uint8_t> copia = bytes;
            return procesarBytesEnAduana(std::move(copia));
        } else {
            T candidato = VortexTraits<T>::fromBytes(bytes);
            return procesarEnAduana(candidato);
        }
    }

    // --- ECUADOR V3: Getter (Puerto único de salida con 4 canales del tablero) ---
    bool getter(T& salida, PuertoSalida puerto = PuertoSalida::Visor) const {
        const_cast<VorticeDato*>(this)->nodo_actual_ = NodoBipiramide::Getter;
        const_cast<VorticeDato*>(this)->telemetria_tablero_[static_cast<std::size_t>(puerto)]++;
        return extraerDesdeGetter(salida);
    }

    // Exportación directa a bytes (Puerto PythonOut / ExportacionAuditoria)
    std::vector<uint8_t> exportarBinario(PuertoSalida puerto = PuertoSalida::PythonOut) const {
        const_cast<VorticeDato*>(this)->nodo_actual_ = NodoBipiramide::Getter;
        const_cast<VorticeDato*>(this)->telemetria_tablero_[static_cast<std::size_t>(puerto)]++;

        if constexpr (std::is_same_v<T, std::vector<uint8_t>>) {
            std::vector<uint8_t> temp;
            if (!extraerDesdeGetter(temp)) return {};
            return temp;
        } else {
            T temp{};
            if (!extraerDesdeGetter(temp)) return {};
            return VortexTraits<T>::toBytes(temp);
        }
    }

    // --- CONSULTAS DE ESTADO ---
    bool esValido() const noexcept { return valido_; }
    NodoBipiramide nodoActual() const noexcept { return nodo_actual_; }
    std::size_t bytesEnRAM() const noexcept { return payload_cifrado_.size(); }
    const std::array<uint64_t, 9>& telemetriaTablero() const noexcept { return telemetria_tablero_; }
    seguridad::EstadoBlindaje estadoBlindaje() const noexcept { return blindaje_payload_; }

    // --- POLO SUR (-Z): Destructor ---
    void destructorSeguro() noexcept {
        anulacionNucleo();
        nodo_actual_ = NodoBipiramide::Destructor;
        telemetria_tablero_.fill(0);
    }

    ~VorticeDato() {
        destructorSeguro();
    }
};

} // namespace klib
