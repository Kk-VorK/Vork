#pragma once

#include "../core/memguard.hpp"
#include "../core/time.hpp"
#include "../core/vor.hpp"
#include "../math/space.hpp"
#include "../sys/moment.hpp"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <mutex>
#include <random>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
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

struct ClaveVortice {
    [[nodiscard]] static std::string desdeUint64(uint64_t id) {
        uint64_t be = (std::endian::native == std::endian::little) ? std::byteswap(id) : id;
        std::string key(sizeof(uint64_t), '\0');
        std::memcpy(key.data(), &be, sizeof(uint64_t));
        return key;
    }

    [[nodiscard]] static std::string compuesta(std::string_view prefijo, uint64_t id) {
        std::string key;
        key.reserve(prefijo.size() + sizeof(uint64_t));
        key.append(prefijo);
        key.append(desdeUint64(id));
        return key;
    }
};

class VorDB {
public:
    static constexpr std::string_view TABLA_DEFAULT = "default";

    struct ResultadoConsulta {
        std::string clave;
        VorCelda valor;
        int64_t timestamp_ns{0};
    };

private:
    struct RegistroSellado {
        uint8_t tipo_id{0};
        uint32_t nodo_tiempo{core::NODO_NULO};
        VorticeDato<std::vector<uint8_t>> vortice_blob;
    };

    struct TablaVortice {
        std::map<std::string, RegistroSellado, std::less<>> registros;
        core::LineaTemporal linea_tiempo;
        std::unordered_map<uint32_t, std::string> indice_cronologico;

        void limpiarSeguro() noexcept {
            for (auto& [_, reg] : registros) {
                reg.vortice_blob.destructorSeguro();
            }
            registros.clear();
            indice_cronologico.clear();
            linea_tiempo = core::LineaTemporal{};
        }
    };

    mutable std::shared_mutex mtx_;
    std::unordered_map<std::string, TablaVortice> tablas_;

    template <typename T>
    [[nodiscard]] static std::vector<uint8_t> empaquetarValor(const T& val) {
        return VortexTraits<T>::toBytes(val);
    }

    template <typename T>
    [[nodiscard]] static T desempaquetarValor(const std::vector<uint8_t>& buf) {
        return VortexTraits<T>::fromBytes(buf);
    }

    [[nodiscard]] static bool extraerCelda(const RegistroSellado& reg,
                                           VorCelda& salida,
                                           PuertoSalida puerto) {
        if (!reg.vortice_blob.esValido()) return false;
        std::vector<uint8_t> buf;
        if (!reg.vortice_blob.getter(buf, puerto)) return false;

        switch (reg.tipo_id) {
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

    void clearSinLock() noexcept {
        for (auto& [_, tabla] : tablas_) {
            tabla.limpiarSeguro();
        }
        tablas_.clear();
    }

    static void aplicarCifradoBoveda(std::vector<uint8_t>& datos, uint64_t semilla) noexcept {
        uint64_t estado = semilla ^ 0x9E3779B97F4A7C15ULL;
        for (std::size_t i = 0; i < datos.size(); ++i) {
            estado ^= estado << 13;
            estado ^= estado >> 7;
            estado ^= estado << 17;
            datos[i] ^= static_cast<uint8_t>((estado >> ((i % 8) * 8)) & 0xFF);
        }
    }

    [[nodiscard]] static uint64_t calcularChecksum(const std::vector<uint8_t>& datos) noexcept {
        uint64_t hash = 14695981039346656037ULL;
        for (uint8_t b : datos) {
            hash ^= b;
            hash *= 1099511628211ULL;
        }
        return hash;
    }

    bool cargarEsquemaV1(const std::vector<uint8_t>& cuerpo) {
        if (cuerpo.size() < sizeof(uint32_t)) return false;
        uint32_t count = 0;
        std::memcpy(&count, cuerpo.data(), sizeof(uint32_t));
        const uint8_t* ptr = cuerpo.data() + sizeof(uint32_t);
        const uint8_t* fin = cuerpo.data() + cuerpo.size();

        auto& tabla_def = tablas_[std::string(TABLA_DEFAULT)];

        for (uint32_t i = 0; i < count; ++i) {
            if (ptr + sizeof(uint32_t) > fin) return false;
            uint32_t klen = 0;
            std::memcpy(&klen, ptr, sizeof(uint32_t)); ptr += sizeof(uint32_t);

            if (ptr + klen + 1 + sizeof(uint32_t) > fin) return false;
            std::string clave(reinterpret_cast<const char*>(ptr), klen); ptr += klen;
            uint8_t tipo = *ptr; ptr += 1;

            uint32_t blen = 0;
            std::memcpy(&blen, ptr, sizeof(uint32_t)); ptr += sizeof(uint32_t);
            if (ptr + blen > fin) return false;

            std::vector<uint8_t> blob_sellado(ptr, ptr + blen);
            ptr += blen;

            uint32_t nodo_ts = tabla_def.linea_tiempo.registrar();
            RegistroSellado reg;
            reg.tipo_id = tipo;
            reg.nodo_tiempo = nodo_ts;
            if (!reg.vortice_blob.ingestarBinario(blob_sellado, PuertoEntrada::IngestaBinaria)) {
                return false;
            }
            tabla_def.indice_cronologico[nodo_ts] = clave;
            tabla_def.registros[std::move(clave)] = std::move(reg);
        }
        return true;
    }

    bool cargarEsquemaV2(const std::vector<uint8_t>& cuerpo) {
        if (cuerpo.size() < sizeof(uint32_t)) return false;
        uint32_t num_tablas = 0;
        std::memcpy(&num_tablas, cuerpo.data(), sizeof(uint32_t));
        const uint8_t* ptr = cuerpo.data() + sizeof(uint32_t);
        const uint8_t* fin = cuerpo.data() + cuerpo.size();

        for (uint32_t t = 0; t < num_tablas; ++t) {
            if (ptr + sizeof(uint32_t) > fin) return false;
            uint32_t tlen = 0;
            std::memcpy(&tlen, ptr, sizeof(uint32_t)); ptr += sizeof(uint32_t);

            if (ptr + tlen + sizeof(uint32_t) > fin) return false;
            std::string nombre_tabla(reinterpret_cast<const char*>(ptr), tlen); ptr += tlen;

            uint32_t count = 0;
            std::memcpy(&count, ptr, sizeof(uint32_t)); ptr += sizeof(uint32_t);

            auto& tabla = tablas_[std::move(nombre_tabla)];

            for (uint32_t i = 0; i < count; ++i) {
                if (ptr + sizeof(uint32_t) > fin) return false;
                uint32_t klen = 0;
                std::memcpy(&klen, ptr, sizeof(uint32_t)); ptr += sizeof(uint32_t);

                if (ptr + klen + 1 + sizeof(int64_t) + sizeof(uint32_t) > fin) return false;
                std::string clave(reinterpret_cast<const char*>(ptr), klen); ptr += klen;
                uint8_t tipo = *ptr; ptr += 1;

                int64_t ts_ns = 0;
                std::memcpy(&ts_ns, ptr, sizeof(int64_t)); ptr += sizeof(int64_t);

                uint32_t blen = 0;
                std::memcpy(&blen, ptr, sizeof(uint32_t)); ptr += sizeof(uint32_t);
                if (ptr + blen > fin) return false;

                std::vector<uint8_t> blob_sellado(ptr, ptr + blen);
                ptr += blen;

                uint32_t nodo_ts = tabla.linea_tiempo.registrar(ts_ns);
                RegistroSellado reg;
                reg.tipo_id = tipo;
                reg.nodo_tiempo = nodo_ts;
                if (!reg.vortice_blob.ingestarBinario(blob_sellado, PuertoEntrada::IngestaBinaria)) {
                    return false;
                }
                tabla.indice_cronologico[nodo_ts] = clave;
                tabla.registros[std::move(clave)] = std::move(reg);
            }
        }
        return true;
    }

public:
    VorDB() = default;

    [[nodiscard]] static seguridad::TelemetriaMemoria estadoSeguridadRAM() noexcept {
        return seguridad::obtenerTelemetriaMemoria();
    }

    bool createTable(std::string_view nombre_tabla) {
        if (nombre_tabla.empty()) return false;
        std::unique_lock lock(mtx_);
        auto [_, insertada] = tablas_.try_emplace(std::string(nombre_tabla));
        return insertada;
    }

    bool dropTable(std::string_view nombre_tabla) {
        std::unique_lock lock(mtx_);
        auto it = tablas_.find(std::string(nombre_tabla));
        if (it == tablas_.end()) return false;
        it->second.limpiarSeguro();
        tablas_.erase(it);
        return true;
    }

    [[nodiscard]] bool hasTable(std::string_view nombre_tabla) const {
        std::shared_lock lock(mtx_);
        return tablas_.contains(std::string(nombre_tabla));
    }

    [[nodiscard]] std::vector<std::string> tables() const {
        std::shared_lock lock(mtx_);
        std::vector<std::string> lista;
        lista.reserve(tablas_.size());
        for (const auto& [nombre, _] : tablas_) lista.push_back(nombre);
        return lista;
    }

    bool put(std::string_view nombre_tabla,
             std::string_view clave,
             const VorCelda& valor,
             PuertoEntrada puerto = PuertoEntrada::PythonIn) {
        if (nombre_tabla.empty() || clave.empty()) return false;

        std::vector<uint8_t> bytes_crudos;
        bool valido = std::visit([&](const auto& v) -> bool {
            using T = std::decay_t<decltype(v)>;
            if (!VortexTraits<T>::validar(v)) return false;
            bytes_crudos = empaquetarValor(v);
            return true;
        }, valor);

        if (!valido) return false;

        std::unique_lock lock(mtx_);
        auto& tabla = tablas_[std::string(nombre_tabla)];
        std::string clave_str(clave);

        if (auto it = tabla.registros.find(clave_str); it != tabla.registros.end()) {
            tabla.indice_cronologico.erase(it->second.nodo_tiempo);
            tabla.linea_tiempo.desenlazar(it->second.nodo_tiempo);
            it->second.vortice_blob.destructorSeguro();
        }

        uint32_t nuevo_nodo = tabla.linea_tiempo.registrar();
        auto& reg = tabla.registros[clave_str];
        reg.tipo_id = static_cast<uint8_t>(valor.index());
        reg.nodo_tiempo = nuevo_nodo;

        if (!reg.vortice_blob.setter(bytes_crudos, puerto)) {
            tabla.linea_tiempo.desenlazar(nuevo_nodo);
            tabla.registros.erase(clave_str);
            return false;
        }

        tabla.indice_cronologico[nuevo_nodo] = std::move(clave_str);
        return true;
    }

    bool get(std::string_view nombre_tabla,
             std::string_view clave,
             VorCelda& salida,
             PuertoSalida puerto = PuertoSalida::PythonOut) const {
        std::shared_lock lock(mtx_);
        auto it_tabla = tablas_.find(std::string(nombre_tabla));
        if (it_tabla == tablas_.end()) return false;

        auto it_reg = it_tabla->second.registros.find(clave);
        if (it_reg == it_tabla->second.registros.end()) return false;

        return extraerCelda(it_reg->second, salida, puerto);
    }

    bool erase(std::string_view nombre_tabla, std::string_view clave) {
        std::unique_lock lock(mtx_);
        auto it_tabla = tablas_.find(std::string(nombre_tabla));
        if (it_tabla == tablas_.end()) return false;

        auto& tabla = it_tabla->second;
        auto it_reg = tabla.registros.find(clave);
        if (it_reg == tabla.registros.end()) return false;

        tabla.indice_cronologico.erase(it_reg->second.nodo_tiempo);
        tabla.linea_tiempo.desenlazar(it_reg->second.nodo_tiempo);
        it_reg->second.vortice_blob.destructorSeguro();
        tabla.registros.erase(it_reg);
        return true;
    }

    [[nodiscard]] std::vector<ResultadoConsulta> scanPrefix(
        std::string_view nombre_tabla,
        std::string_view prefijo,
        std::size_t limite = 0,
        PuertoSalida puerto = PuertoSalida::PythonOut) const {

        std::shared_lock lock(mtx_);
        std::vector<ResultadoConsulta> resultados;
        auto it_tabla = tablas_.find(std::string(nombre_tabla));
        if (it_tabla == tablas_.end()) return resultados;

        const auto& tabla = it_tabla->second;
        for (auto it = tabla.registros.lower_bound(prefijo); it != tabla.registros.end(); ++it) {
            if (!it->first.starts_with(prefijo)) break;

            VorCelda val;
            if (extraerCelda(it->second, val, puerto)) {
                int64_t ts = (it->second.nodo_tiempo != core::NODO_NULO)
                                 ? tabla.linea_tiempo.obtener(it->second.nodo_tiempo).timestamp_ns
                                 : 0;
                resultados.push_back({it->first, std::move(val), ts});
                if (limite > 0 && resultados.size() >= limite) break;
            }
        }
        return resultados;
    }

    [[nodiscard]] std::vector<ResultadoConsulta> scanRange(
        std::string_view nombre_tabla,
        std::string_view inicio_inclusivo,
        std::string_view fin_exclusivo,
        std::size_t limite = 0,
        PuertoSalida puerto = PuertoSalida::PythonOut) const {

        std::shared_lock lock(mtx_);
        std::vector<ResultadoConsulta> resultados;
        auto it_tabla = tablas_.find(std::string(nombre_tabla));
        if (it_tabla == tablas_.end()) return resultados;

        const auto& tabla = it_tabla->second;
        for (auto it = tabla.registros.lower_bound(inicio_inclusivo); it != tabla.registros.end(); ++it) {
            if (!fin_exclusivo.empty() && it->first >= fin_exclusivo) break;

            VorCelda val;
            if (extraerCelda(it->second, val, puerto)) {
                int64_t ts = (it->second.nodo_tiempo != core::NODO_NULO)
                                 ? tabla.linea_tiempo.obtener(it->second.nodo_tiempo).timestamp_ns
                                 : 0;
                resultados.push_back({it->first, std::move(val), ts});
                if (limite > 0 && resultados.size() >= limite) break;
            }
        }
        return resultados;
    }

    [[nodiscard]] std::vector<ResultadoConsulta> ultimosN(
        std::string_view nombre_tabla,
        std::size_t n,
        PuertoSalida puerto = PuertoSalida::PythonOut) const {

        std::shared_lock lock(mtx_);
        std::vector<ResultadoConsulta> resultados;
        if (n == 0) return resultados;

        auto it_tabla = tablas_.find(std::string(nombre_tabla));
        if (it_tabla == tablas_.end()) return resultados;

        const auto& tabla = it_tabla->second;
        uint32_t curr = tabla.linea_tiempo.masReciente();

        while (curr != core::NODO_NULO && resultados.size() < n) {
            const auto& nodo = tabla.linea_tiempo.obtener(curr);
            if (auto it_clave = tabla.indice_cronologico.find(curr);
                it_clave != tabla.indice_cronologico.end()) {
                if (auto it_reg = tabla.registros.find(it_clave->second);
                    it_reg != tabla.registros.end()) {
                    VorCelda val;
                    if (extraerCelda(it_reg->second, val, puerto)) {
                        resultados.push_back({it_clave->second, std::move(val), nodo.timestamp_ns});
                    }
                }
            }
            curr = nodo.prev;
        }
        return resultados;
    }

    std::size_t purgarAnterioresA(std::string_view nombre_tabla, int64_t limite_timestamp_ns) {
        std::unique_lock lock(mtx_);
        auto it_tabla = tablas_.find(std::string(nombre_tabla));
        if (it_tabla == tablas_.end()) return 0;

        auto& tabla = it_tabla->second;
        std::size_t eliminados = 0;
        uint32_t curr = tabla.linea_tiempo.masAntiguo();

        while (curr != core::NODO_NULO) {
            const auto& nodo = tabla.linea_tiempo.obtener(curr);
            if (nodo.timestamp_ns >= limite_timestamp_ns) {
                break;
            }

            uint32_t siguiente = nodo.next;

            if (auto it_clave = tabla.indice_cronologico.find(curr);
                it_clave != tabla.indice_cronologico.end()) {
                if (auto it_reg = tabla.registros.find(it_clave->second);
                    it_reg != tabla.registros.end()) {
                    it_reg->second.vortice_blob.destructorSeguro();
                    tabla.registros.erase(it_reg);
                }
                tabla.indice_cronologico.erase(it_clave);
            }

            tabla.linea_tiempo.desenlazar(curr);
            eliminados++;
            curr = siguiente;
        }

        return eliminados;
    }

    std::size_t purgarExpirados(std::string_view nombre_tabla, int64_t ttl_segundos) {
        if (ttl_segundos <= 0) return 0;
        const auto ahora = std::chrono::system_clock::now().time_since_epoch();
        const int64_t ahora_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(ahora).count();
        const int64_t ttl_ns = ttl_segundos * 1'000'000'000LL;
        return purgarAnterioresA(nombre_tabla, ahora_ns - ttl_ns);
    }

    bool put(const std::string& clave, const VorCelda& valor, PuertoEntrada puerto = PuertoEntrada::PythonIn) {
        return put(TABLA_DEFAULT, clave, valor, puerto);
    }

    bool get(const std::string& clave, VorCelda& salida, PuertoSalida puerto = PuertoSalida::PythonOut) const {
        return get(TABLA_DEFAULT, clave, salida, puerto);
    }

    bool erase(const std::string& clave) {
        return erase(TABLA_DEFAULT, clave);
    }

    void clear() noexcept {
        std::unique_lock lock(mtx_);
        clearSinLock();
    }

    [[nodiscard]] std::size_t size(std::string_view nombre_tabla = TABLA_DEFAULT) const {
        std::shared_lock lock(mtx_);
        auto it = tablas_.find(std::string(nombre_tabla));
        return (it != tablas_.end()) ? it->second.registros.size() : 0;
    }

    [[nodiscard]] std::size_t totalRecords() const noexcept {
        std::shared_lock lock(mtx_);
        std::size_t total = 0;
        for (const auto& [_, tabla] : tablas_) total += tabla.registros.size();
        return total;
    }

    [[nodiscard]] bool contains(std::string_view clave, std::string_view nombre_tabla = TABLA_DEFAULT) const {
        std::shared_lock lock(mtx_);
        auto it = tablas_.find(std::string(nombre_tabla));
        return (it != tablas_.end()) && it->second.registros.contains(clave);
    }

    [[nodiscard]] std::vector<std::string> keys(std::string_view nombre_tabla = TABLA_DEFAULT) const {
        std::shared_lock lock(mtx_);
        std::vector<std::string> lista;
        auto it = tablas_.find(std::string(nombre_tabla));
        if (it == tablas_.end()) return lista;

        lista.reserve(it->second.registros.size());
        for (const auto& [k, _] : it->second.registros) lista.push_back(k);
        return lista;
    }

    [[nodiscard]] std::vector<uint8_t> empaquetarDB() const {
        std::shared_lock lock(mtx_);
        std::vector<uint8_t> cuerpo;
        uint32_t num_tablas = static_cast<uint32_t>(tablas_.size());
        cuerpo.resize(sizeof(uint32_t));
        std::memcpy(cuerpo.data(), &num_tablas, sizeof(uint32_t));

        for (const auto& [nombre_tabla, tabla] : tablas_) {
            uint32_t tlen = static_cast<uint32_t>(nombre_tabla.size());
            uint32_t count = static_cast<uint32_t>(tabla.registros.size());

            std::size_t pos_t = cuerpo.size();
            cuerpo.resize(pos_t + sizeof(uint32_t) + tlen + sizeof(uint32_t));
            uint8_t* ptr_t = cuerpo.data() + pos_t;

            std::memcpy(ptr_t, &tlen, sizeof(uint32_t));   ptr_t += sizeof(uint32_t);
            std::memcpy(ptr_t, nombre_tabla.data(), tlen); ptr_t += tlen;
            std::memcpy(ptr_t, &count, sizeof(uint32_t));

            for (const auto& [clave, reg] : tabla.registros) {
                auto blob_sellado = reg.vortice_blob.exportarBinario(PuertoSalida::ExportacionAuditoria);
                uint32_t klen = static_cast<uint32_t>(clave.size());
                uint32_t blen = static_cast<uint32_t>(blob_sellado.size());
                int64_t ts_ns = (reg.nodo_tiempo != core::NODO_NULO)
                                    ? tabla.linea_tiempo.obtener(reg.nodo_tiempo).timestamp_ns
                                    : 0;

                std::size_t pos = cuerpo.size();
                cuerpo.resize(pos + sizeof(uint32_t) + klen + 1 + sizeof(int64_t) + sizeof(uint32_t) + blen);
                uint8_t* ptr = cuerpo.data() + pos;

                std::memcpy(ptr, &klen, sizeof(uint32_t));   ptr += sizeof(uint32_t);
                std::memcpy(ptr, clave.data(), klen);        ptr += klen;
                *ptr = reg.tipo_id;                          ptr += 1;
                std::memcpy(ptr, &ts_ns, sizeof(int64_t));   ptr += sizeof(int64_t);
                std::memcpy(ptr, &blen, sizeof(uint32_t));   ptr += sizeof(uint32_t);
                std::memcpy(ptr, blob_sellado.data(), blen);
            }
        }

        lock.unlock();

        std::random_device rd;
        uint64_t semilla = (static_cast<uint64_t>(rd()) << 32) | static_cast<uint64_t>(rd());
        if (semilla == 0) semilla = 0x123456789ABCDEF0ULL;

        uint64_t checksum = calcularChecksum(cuerpo);
        aplicarCifradoBoveda(cuerpo, semilla);

        std::vector<uint8_t> out(24 + cuerpo.size());
        const char magic[8] = { 'V', 'O', 'R', 'D', 'B', '0', '0', '2' };
        std::memcpy(out.data(),      magic,     8);
        std::memcpy(out.data() + 8,  &semilla,  8);
        std::memcpy(out.data() + 16, &checksum, 8);
        std::memcpy(out.data() + 24, cuerpo.data(), cuerpo.size());
        return out;
    }

    bool desempaquetarDB(const std::vector<uint8_t>& raw) {
        if (raw.size() < 24) return false;

        const bool es_v1 = (std::memcmp(raw.data(), "VORDB001", 8) == 0);
        const bool es_v2 = (std::memcmp(raw.data(), "VORDB002", 8) == 0);
        if (!es_v1 && !es_v2) return false;

        uint64_t semilla = 0, checksum_esperado = 0;
        std::memcpy(&semilla,           raw.data() + 8,  8);
        std::memcpy(&checksum_esperado, raw.data() + 16, 8);

        std::vector<uint8_t> cuerpo(raw.begin() + 24, raw.end());
        aplicarCifradoBoveda(cuerpo, semilla);

        if (calcularChecksum(cuerpo) != checksum_esperado) return false;

        std::unique_lock lock(mtx_);
        clearSinLock();
        const bool ok = es_v2 ? cargarEsquemaV2(cuerpo) : cargarEsquemaV1(cuerpo);
        if (!ok) {
            clearSinLock();
            return false;
        }
        return true;
    }
};

} // namespace klib
