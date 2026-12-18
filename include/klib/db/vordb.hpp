#pragma once
#include "../core/vorcore.hpp"
#include "../math/space.hpp"
#include "../sys/moment.hpp"

#include <cstdint>
#include <cstring>
#include <random>
#include <string>
#include <unordered_map>
#include <variant>
#include <vector>

namespace klib {

using VorCelda = std::variant<
    int64_t,
    double,
    bool,
    std::string,
    R3,
    Moment,
    std::vector<uint8_t>
>;

class VorDB {
private:
    struct RegistroSellado {
        uint8_t tipo_id = 0;
        VorticeDato<std::vector<uint8_t>> vortice_blob;
    };

    std::unordered_map<std::string, RegistroSellado> tabla_;

    template <typename T>
    static std::vector<uint8_t> empaquetarValor(const T& val) {
        return VortexTraits<T>::toBytes(val);
    }

    template <typename T>
    static T desempaquetarValor(const std::vector<uint8_t>& buf) {
        return VortexTraits<T>::fromBytes(buf);
    }

    // Cifrado de bóveda en reposo para disco (.k) usando flujo XOR derivado (Xorshift64)
    static void aplicarCifradoBoveda(std::vector<uint8_t>& datos, uint64_t semilla) {
        uint64_t estado = semilla ^ 0x9E3779B97F4A7C15ULL;
        for (std::size_t i = 0; i < datos.size(); ++i) {
            estado ^= estado << 13;
            estado ^= estado >> 7;
            estado ^= estado << 17;
            datos[i] ^= static_cast<uint8_t>((estado >> ((i % 8) * 8)) & 0xFF);
        }
    }

    // Huella de integridad FNV-1a de 64 bits
    static uint64_t calcularChecksum(const std::vector<uint8_t>& datos) {
        uint64_t hash = 14695981039346656037ULL;
        for (uint8_t b : datos) {
            hash ^= b;
            hash *= 1099511628211ULL;
        }
        return hash;
    }

public:
    VorDB() = default;

    bool put(const std::string& clave, const VorCelda& valor, PuertoEntrada puerto = PuertoEntrada::PythonIn) {
        if (clave.empty()) return false;

        RegistroSellado reg;
        reg.tipo_id = static_cast<uint8_t>(valor.index());

        std::vector<uint8_t> bytes_crudos;
        bool valido = std::visit([&](const auto& v) -> bool {
            using T = std::decay_t<decltype(v)>;
            if (!VortexTraits<T>::validar(v)) return false;
            bytes_crudos = empaquetarValor(v);
            return true;
        }, valor);

        if (!valido || !reg.vortice_blob.setter(bytes_crudos, puerto)) {
            return false;
        }

        auto it = tabla_.find(clave);
        if (it != tabla_.end()) {
            it->second.vortice_blob.destructorSeguro();
        }
        tabla_[clave] = std::move(reg);
        return true;
    }

    bool get(const std::string& clave, VorCelda& salida, PuertoSalida puerto = PuertoSalida::PythonOut) const {
        auto it = tabla_.find(clave);
        if (it == tabla_.end() || !it->second.vortice_blob.esValido()) return false;

        std::vector<uint8_t> buf;
        if (!it->second.vortice_blob.getter(buf, puerto)) return false;

        switch (it->second.tipo_id) {
            case 0: salida = desempaquetarValor<int64_t>(buf); return true;
            case 1: salida = desempaquetarValor<double>(buf); return true;
            case 2: salida = desempaquetarValor<bool>(buf); return true;
            case 3: salida = desempaquetarValor<std::string>(buf); return true;
            case 4: salida = desempaquetarValor<R3>(buf); return true;
            case 5: salida = desempaquetarValor<Moment>(buf); return true;
            case 6: salida = desempaquetarValor<std::vector<uint8_t>>(buf); return true;
            default: return false;
        }
    }

    bool erase(const std::string& clave) {
        auto it = tabla_.find(clave);
        if (it == tabla_.end()) return false;
        it->second.vortice_blob.destructorSeguro();
        tabla_.erase(it);
        return true;
    }

    void clear() {
        for (auto& [k, reg] : tabla_) {
            reg.vortice_blob.destructorSeguro();
        }
        tabla_.clear();
    }

    std::size_t size() const noexcept { return tabla_.size(); }
    bool contains(const std::string& clave) const { return tabla_.contains(clave); }

    std::vector<std::string> keys() const {
        std::vector<std::string> lista;
        lista.reserve(tabla_.size());
        for (const auto& [k, _] : tabla_) lista.push_back(k);
        return lista;
    }

    // ------------------------------------------------------------------------
    // Serialización 100% cifrada en reposo + Checksum para archivo .k
    // Cabecera (24B): [MAGIC "VORDB001" (8B)] [SEMILLA (8B)] [CHECKSUM (8B)] [CARGA_CIFRADA]
    // ------------------------------------------------------------------------
    std::vector<uint8_t> empaquetarDB() const {
        std::vector<uint8_t> cuerpo;
        uint32_t count = static_cast<uint32_t>(tabla_.size());
        cuerpo.resize(sizeof(uint32_t));
        std::memcpy(cuerpo.data(), &count, sizeof(uint32_t));

        for (const auto& [clave, reg] : tabla_) {
            auto blob_sellado = reg.vortice_blob.exportarBinario(PuertoSalida::ExportacionAuditoria);
            uint32_t klen = static_cast<uint32_t>(clave.size());
            uint32_t blen = static_cast<uint32_t>(blob_sellado.size());

            std::size_t pos = cuerpo.size();
            cuerpo.resize(pos + sizeof(uint32_t) + klen + 1 + sizeof(uint32_t) + blen);
            uint8_t* ptr = cuerpo.data() + pos;

            std::memcpy(ptr, &klen, sizeof(uint32_t)); ptr += sizeof(uint32_t);
            std::memcpy(ptr, clave.data(), klen);       ptr += klen;
            *ptr = reg.tipo_id;                         ptr += 1;
            std::memcpy(ptr, &blen, sizeof(uint32_t)); ptr += sizeof(uint32_t);
            std::memcpy(ptr, blob_sellado.data(), blen);
        }

        // Generar semilla aleatoria de 64 bits y calcular checksum antes de cifrar
        std::random_device rd;
        uint64_t semilla = (static_cast<uint64_t>(rd()) << 32) | static_cast<uint64_t>(rd());
        if (semilla == 0) semilla = 0x123456789ABCDEF0ULL;

        uint64_t checksum = calcularChecksum(cuerpo);
        aplicarCifradoBoveda(cuerpo, semilla);

        // Ensamblar cabecera de 24 bytes + cuerpo cifrado
        std::vector<uint8_t> out(24 + cuerpo.size());
        const char magic[8] = { 'V', 'O', 'R', 'D', 'B', '0', '0', '1' };
        std::memcpy(out.data(),      magic,     8);
        std::memcpy(out.data() + 8,  &semilla,  8);
        std::memcpy(out.data() + 16, &checksum, 8);
        std::memcpy(out.data() + 24, cuerpo.data(), cuerpo.size());
        return out;
    }

    bool desempaquetarDB(const std::vector<uint8_t>& raw) {
        if (raw.size() < 24 || std::memcmp(raw.data(), "VORDB001", 8) != 0) return false;

        uint64_t semilla = 0, checksum_esperado = 0;
        std::memcpy(&semilla,           raw.data() + 8,  8);
        std::memcpy(&checksum_esperado, raw.data() + 16, 8);

        std::vector<uint8_t> cuerpo(raw.begin() + 24, raw.end());
        aplicarCifradoBoveda(cuerpo, semilla);

        // Verificar que nadie haya alterado ni un solo bit del archivo .k
        if (calcularChecksum(cuerpo) != checksum_esperado) return false;
        if (cuerpo.size() < sizeof(uint32_t)) return false;

        clear();
        uint32_t count = 0;
        std::memcpy(&count, cuerpo.data(), sizeof(uint32_t));
        const uint8_t* ptr = cuerpo.data() + sizeof(uint32_t);
        const uint8_t* fin = cuerpo.data() + cuerpo.size();

        for (uint32_t i = 0; i < count; ++i) {
            if (ptr + sizeof(uint32_t) > fin) { clear(); return false; }
            uint32_t klen = 0;
            std::memcpy(&klen, ptr, sizeof(uint32_t)); ptr += sizeof(uint32_t);

            if (ptr + klen + 1 + sizeof(uint32_t) > fin) { clear(); return false; }
            std::string clave(reinterpret_cast<const char*>(ptr), klen); ptr += klen;
            uint8_t tipo = *ptr; ptr += 1;

            uint32_t blen = 0;
            std::memcpy(&blen, ptr, sizeof(uint32_t)); ptr += sizeof(uint32_t);
            if (ptr + blen > fin) { clear(); return false; }

            std::vector<uint8_t> blob_sellado(ptr, ptr + blen);
            ptr += blen;

            RegistroSellado reg;
            reg.tipo_id = tipo;
            if (!reg.vortice_blob.ingestarBinario(blob_sellado, PuertoEntrada::IngestaBinaria)) {
                clear();
                return false;
            }
            tabla_[std::move(clave)] = std::move(reg);
        }
        return true;
    }
};

} // namespace klib
