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

// Índice secundario invertido en memoria para consultas por valor exacto en O(1)
// sin necesidad de conocer la clave primaria ni escanear toda la tabla.
class VorIndex {
private:
    // tabla -> (campo -> (valor_canonico -> conjunto de claves primarias))
    using MapaValores = std::unordered_map<std::string, std::unordered_set<std::string>>;
    using MapaCampos  = std::unordered_map<std::string, MapaValores>;

    mutable std::shared_mutex mtx_;
    std::unordered_map<std::string, MapaCampos> indices_;

    // Convierte cualquier VorCelda a una representación canónica binaria/textual única
    [[nodiscard]] static std::string canonizarCelda(const VorCelda& celda) {
        std::string out;
        out.push_back(static_cast<char>('0' + celda.index()));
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
        }, celda);

        return out;
    }

public:
    VorIndex() = default;

    // Indexa o actualiza la relación (tabla, campo, valor) -> clave_primaria
    void indexar(std::string_view tabla,
                 std::string_view campo,
                 const VorCelda& valor,
                 std::string_view clave_primaria) {
        std::string val_canon = canonizarCelda(valor);
        std::unique_lock lock(mtx_);
        indices_[std::string(tabla)][std::string(campo)][std::move(val_canon)]
            .emplace(clave_primaria);
    }

    // Elimina una clave primaria de un valor concreto (útil al actualizar o borrar)
    void desindexar(std::string_view tabla,
                    std::string_view campo,
                    const VorCelda& valor,
                    std::string_view clave_primaria) {
        std::string val_canon = canonizarCelda(valor);
        std::unique_lock lock(mtx_);

        auto it_t = indices_.find(std::string(tabla));
        if (it_t == indices_.end()) return;

        auto it_c = it_t->second.find(std::string(campo));
        if (it_c == it_t->second.end()) return;

        auto it_v = it_c->second.find(val_canon);
        if (it_v == it_c->second.end()) return;

        it_v->second.erase(std::string(clave_primaria));
        if (it_v->second.empty()) {
            it_c->second.erase(it_v);
        }
    }

    // Elimina por completo todas las referencias a una clave primaria dentro de una tabla
    void eliminarClave(std::string_view tabla, std::string_view clave_primaria) {
        std::unique_lock lock(mtx_);
        auto it_t = indices_.find(std::string(tabla));
        if (it_t == indices_.end()) return;

        std::string clave_str(clave_primaria);
        for (auto& [_, mapa_valores] : it_t->second) {
            for (auto it_v = mapa_valores.begin(); it_v != mapa_valores.end(); ) {
                it_v->second.erase(clave_str);
                if (it_v->second.empty()) {
                    it_v = mapa_valores.erase(it_v);
                } else {
                    ++it_v;
                }
            }
        }
    }

    // Busca todas las claves primarias que coincidan con (tabla, campo, valor) en O(1)
    [[nodiscard]] std::vector<std::string> buscar(std::string_view tabla,
                                                  std::string_view campo,
                                                  const VorCelda& valor) const {
        std::string val_canon = canonizarCelda(valor);
        std::shared_lock lock(mtx_);

        std::vector<std::string> resultado;
        auto it_t = indices_.find(std::string(tabla));
        if (it_t == indices_.end()) return resultado;

        auto it_c = it_t->second.find(std::string(campo));
        if (it_c == it_t->second.end()) return resultado;

        auto it_v = it_c->second.find(val_canon);
        if (it_v == it_c->second.end()) return resultado;

        resultado.reserve(it_v->second.size());
        for (const auto& k : it_v->second) {
            resultado.push_back(k);
        }
        return resultado;
    }

    // Reconstruye un índice completo escaneando un prefijo de claves en una VorDB
    std::size_t reconstruirDesdePrefijo(const VorDB& db,
                                        std::string_view tabla,
                                        std::string_view campo,
                                        std::string_view prefijo_clave) {
        auto filas = db.scanPrefix(tabla, prefijo_clave, 0, PuertoSalida::ExportacionAuditoria);
        std::unique_lock lock(mtx_);
        auto& mapa_valores = indices_[std::string(tabla)][std::string(campo)];
        mapa_valores.clear();

        for (const auto& fila : filas) {
            mapa_valores[canonizarCelda(fila.valor)].insert(fila.clave);
        }
        return filas.size();
    }

    void limpiarTabla(std::string_view tabla) {
        std::unique_lock lock(mtx_);
        indices_.erase(std::string(tabla));
    }

    void clear() {
        std::unique_lock lock(mtx_);
        indices_.clear();
    }
};

} // namespace klib::db
