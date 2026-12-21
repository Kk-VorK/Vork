#pragma once

#include "../db/vordb.hpp"
#include "protocol.hpp"

#include <array>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace klib::ipc {

struct TelemetriaRemota {
    std::size_t tamano_pagina_bytes{0};
    uint64_t bloques_anclados_mlock{0};
    uint64_t bloques_excluidos_dump{0};
    uint64_t degradaciones_mlock{0};
    uint64_t bovedas_activas{0};
};

// Cliente proxy thread-safe para comunicarse con klibd vía Unix Domain Socket.
// Imita exactamente la interfaz de VorDB para que las aplicaciones sean agnósticas al transporte.
class VorClient {
private:
    std::string ruta_socket_;
    std::string boveda_;
    mutable std::mutex mtx_sock_;
    int sock_fd_{-1};
    uint32_t seq_counter_{1};

    void cerrarConexionLocked() noexcept {
        if (sock_fd_ >= 0) {
            ::close(sock_fd_);
            sock_fd_ = -1;
        }
    }

    bool asegurarConexionLocked() noexcept {
        if (sock_fd_ >= 0) return true;
        if (ruta_socket_.size() >= sizeof(sockaddr_un::sun_path)) return false;

        int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd < 0) return false;

        struct sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        std::strncpy(addr.sun_path, ruta_socket_.c_str(), sizeof(addr.sun_path) - 1);

        if (::connect(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) != 0) {
            ::close(fd);
            return false;
        }

        sock_fd_ = fd;
        return true;
    }

    static bool leerExacto(int fd, void* dst, std::size_t len) noexcept {
        std::size_t leidos = 0;
        auto* ptr = static_cast<uint8_t*>(dst);
        while (leidos < len) {
            ssize_t n = ::recv(fd, ptr + leidos, len - leidos, 0);
            if (n <= 0) return false;
            leidos += static_cast<std::size_t>(n);
        }
        return true;
    }

    static bool escribirExacto(int fd, const void* src, std::size_t len) noexcept {
        std::size_t escritos = 0;
        const auto* ptr = static_cast<const uint8_t*>(src);
        while (escritos < len) {
            ssize_t n = ::send(fd, ptr + escritos, len - escritos, MSG_NOSIGNAL);
            if (n <= 0) return false;
            escritos += static_cast<std::size_t>(n);
        }
        return true;
    }

    bool transaccion(OpCode op,
                     const std::vector<uint8_t>& req_payload,
                     OpCode& resp_op,
                     std::vector<uint8_t>& resp_payload) {
        std::lock_guard lock(mtx_sock_);

        // Reintento automático único si el socket se cerró por inactividad o reinicio del demonio
        for (int intento = 0; intento < 2; ++intento) {
            if (!asegurarConexionLocked()) return false;

            const uint32_t seq = seq_counter_++;
            CabeceraKIPC cab_req;
            cab_req.opcode = op;
            cab_req.payload_len = static_cast<uint32_t>(req_payload.size());
            cab_req.secuencia_id = seq;
            auto hdr_out = cab_req.serializar();

            if (!escribirExacto(sock_fd_, hdr_out.data(), hdr_out.size()) ||
                (!req_payload.empty() && !escribirExacto(sock_fd_, req_payload.data(), req_payload.size()))) {
                cerrarConexionLocked();
                continue;
            }

            std::array<uint8_t, HEADER_SIZE> hdr_in{};
            if (!leerExacto(sock_fd_, hdr_in.data(), HEADER_SIZE)) {
                cerrarConexionLocked();
                continue;
            }

            CabeceraKIPC cab_resp;
            if (!CabeceraKIPC::deserializar(hdr_in, cab_resp) || cab_resp.secuencia_id != seq) {
                cerrarConexionLocked();
                return false;
            }

            resp_payload.resize(cab_resp.payload_len);
            if (cab_resp.payload_len > 0 &&
                !leerExacto(sock_fd_, resp_payload.data(), cab_resp.payload_len)) {
                cerrarConexionLocked();
                return false;
            }

            resp_op = cab_resp.opcode;
            return true;
        }
        return false;
    }

    static bool parsearResultadosConsulta(BufferReader& reader,
                                          std::vector<VorDB::ResultadoConsulta>& out) {
        uint32_t count = 0;
        if (!reader.readU32(count)) return false;
        out.clear();
        out.reserve(count);

        for (uint32_t i = 0; i < count; ++i) {
            VorDB::ResultadoConsulta item;
            if (!reader.readString(item.clave) ||
                !reader.readCelda(item.valor) ||
                !reader.readI64(item.timestamp_ns)) {
                return false;
            }
            out.push_back(std::move(item));
        }
        return true;
    }

public:
    explicit VorClient(std::string boveda = "default",
                       std::string ruta_socket = "/run/klibd/vortex.sock")
        : ruta_socket_(std::move(ruta_socket)), boveda_(std::move(boveda)) {}

    ~VorClient() {
        std::lock_guard lock(mtx_sock_);
        cerrarConexionLocked();
    }

    VorClient(const VorClient&) = delete;
    VorClient& operator=(const VorClient&) = delete;

    [[nodiscard]] const std::string& boveda() const noexcept { return boveda_; }
    [[nodiscard]] const std::string& rutaSocket() const noexcept { return ruta_socket_; }

    [[nodiscard]] bool ping() {
        OpCode resp_op{};
        std::vector<uint8_t> resp;
        if (!transaccion(OpCode::PING, {}, resp_op, resp) || resp_op != OpCode::OK) return false;
        BufferReader reader(resp);
        std::string saludo;
        return reader.readString(saludo) && saludo == "PONG_KLIBD_V2";
    }

    [[nodiscard]] bool telemetria(TelemetriaRemota& out) {
        OpCode resp_op{};
        std::vector<uint8_t> resp;
        if (!transaccion(OpCode::TELEMETRIA, {}, resp_op, resp) || resp_op != OpCode::OK) return false;

        BufferReader reader(resp);
        uint64_t pag = 0;
        if (!reader.readU64(pag) ||
            !reader.readU64(out.bloques_anclados_mlock) ||
            !reader.readU64(out.bloques_excluidos_dump) ||
            !reader.readU64(out.degradaciones_mlock) ||
            !reader.readU64(out.bovedas_activas)) {
            return false;
        }
        out.tamano_pagina_bytes = static_cast<std::size_t>(pag);
        return true;
    }

    bool saveNow() {
        BufferWriter w;
        w.writeString(boveda_);
        OpCode resp_op{};
        std::vector<uint8_t> resp;
        return transaccion(OpCode::SAVE_NOW, std::move(w).extraer(), resp_op, resp) && resp_op == OpCode::OK;
    }

    // ------------------------------------------------------------------------
    // Gestión de Tablas
    // ------------------------------------------------------------------------
    bool createTable(std::string_view tabla) {
        BufferWriter w;
        w.writeString(boveda_);
        w.writeString(tabla);
        OpCode resp_op{};
        std::vector<uint8_t> resp;
        if (!transaccion(OpCode::CREATE_TABLE, std::move(w).extraer(), resp_op, resp) || resp_op != OpCode::OK) {
            return false;
        }
        BufferReader r(resp);
        uint8_t ok = 0;
        return r.readU8(ok) && ok == 1;
    }

    bool dropTable(std::string_view tabla) {
        BufferWriter w;
        w.writeString(boveda_);
        w.writeString(tabla);
        OpCode resp_op{};
        std::vector<uint8_t> resp;
        if (!transaccion(OpCode::DROP_TABLE, std::move(w).extraer(), resp_op, resp) || resp_op != OpCode::OK) {
            return false;
        }
        BufferReader r(resp);
        uint8_t ok = 0;
        return r.readU8(ok) && ok == 1;
    }

    [[nodiscard]] bool hasTable(std::string_view tabla) {
        BufferWriter w;
        w.writeString(boveda_);
        w.writeString(tabla);
        OpCode resp_op{};
        std::vector<uint8_t> resp;
        if (!transaccion(OpCode::HAS_TABLE, std::move(w).extraer(), resp_op, resp) || resp_op != OpCode::OK) {
            return false;
        }
        BufferReader r(resp);
        uint8_t ok = 0;
        return r.readU8(ok) && ok == 1;
    }

    [[nodiscard]] std::vector<std::string> tables() {
        BufferWriter w;
        w.writeString(boveda_);
        OpCode resp_op{};
        std::vector<uint8_t> resp;
        std::vector<std::string> lista;
        if (!transaccion(OpCode::TABLES, std::move(w).extraer(), resp_op, resp) || resp_op != OpCode::OK) {
            return lista;
        }
        BufferReader r(resp);
        uint32_t count = 0;
        if (!r.readU32(count)) return lista;
        lista.reserve(count);
        for (uint32_t i = 0; i < count; ++i) {
            std::string t;
            if (!r.readString(t)) break;
            lista.push_back(std::move(t));
        }
        return lista;
    }

    // ------------------------------------------------------------------------
    // Operaciones CRUD Multi-Tabla (Idéntica firma a VorDB)
    // ------------------------------------------------------------------------
    bool put(std::string_view tabla, std::string_view clave, const VorCelda& valor) {
        BufferWriter w;
        w.writeString(boveda_);
        w.writeString(tabla);
        w.writeString(clave);
        w.writeCelda(valor);
        OpCode resp_op{};
        std::vector<uint8_t> resp;
        return transaccion(OpCode::PUT, std::move(w).extraer(), resp_op, resp) && resp_op == OpCode::OK;
    }

    bool get(std::string_view tabla, std::string_view clave, VorCelda& salida) {
        BufferWriter w;
        w.writeString(boveda_);
        w.writeString(tabla);
        w.writeString(clave);
        OpCode resp_op{};
        std::vector<uint8_t> resp;
        if (!transaccion(OpCode::GET, std::move(w).extraer(), resp_op, resp) || resp_op != OpCode::OK) {
            return false;
        }
        BufferReader r(resp);
        return r.readCelda(salida);
    }

    bool erase(std::string_view tabla, std::string_view clave) {
        BufferWriter w;
        w.writeString(boveda_);
        w.writeString(tabla);
        w.writeString(clave);
        OpCode resp_op{};
        std::vector<uint8_t> resp;
        return transaccion(OpCode::ERASE, std::move(w).extraer(), resp_op, resp) && resp_op == OpCode::OK;
    }

    [[nodiscard]] bool contains(std::string_view clave, std::string_view tabla = VorDB::TABLA_DEFAULT) {
        BufferWriter w;
        w.writeString(boveda_);
        w.writeString(tabla);
        w.writeString(clave);
        OpCode resp_op{};
        std::vector<uint8_t> resp;
        if (!transaccion(OpCode::CONTAINS, std::move(w).extraer(), resp_op, resp) || resp_op != OpCode::OK) {
            return false;
        }
        BufferReader r(resp);
        uint8_t ok = 0;
        return r.readU8(ok) && ok == 1;
    }

    [[nodiscard]] std::vector<std::string> keys(std::string_view tabla = VorDB::TABLA_DEFAULT) {
        BufferWriter w;
        w.writeString(boveda_);
        w.writeString(tabla);
        OpCode resp_op{};
        std::vector<uint8_t> resp;
        std::vector<std::string> lista;
        if (!transaccion(OpCode::KEYS, std::move(w).extraer(), resp_op, resp) || resp_op != OpCode::OK) {
            return lista;
        }
        BufferReader r(resp);
        uint32_t count = 0;
        if (!r.readU32(count)) return lista;
        lista.reserve(count);
        for (uint32_t i = 0; i < count; ++i) {
            std::string k;
            if (!r.readString(k)) break;
            lista.push_back(std::move(k));
        }
        return lista;
    }

    [[nodiscard]] std::size_t size(std::string_view tabla = VorDB::TABLA_DEFAULT) {
        BufferWriter w;
        w.writeString(boveda_);
        w.writeString(tabla);
        OpCode resp_op{};
        std::vector<uint8_t> resp;
        if (!transaccion(OpCode::SIZE, std::move(w).extraer(), resp_op, resp) || resp_op != OpCode::OK) {
            return 0;
        }
        BufferReader r(resp);
        uint64_t n = 0;
        return r.readU64(n) ? static_cast<std::size_t>(n) : 0;
    }

    [[nodiscard]] std::size_t totalRecords() {
        return size("");
    }

    bool clear() {
        BufferWriter w;
        w.writeString(boveda_);
        OpCode resp_op{};
        std::vector<uint8_t> resp;
        return transaccion(OpCode::CLEAR_VAULT, std::move(w).extraer(), resp_op, resp) && resp_op == OpCode::OK;
    }

    // ------------------------------------------------------------------------
    // Consultas por Prefijo, Rango y Línea Temporal
    // ------------------------------------------------------------------------
    [[nodiscard]] std::vector<VorDB::ResultadoConsulta> scanPrefix(
        std::string_view tabla,
        std::string_view prefijo,
        std::size_t limite = 0) {
        BufferWriter w;
        w.writeString(boveda_);
        w.writeString(tabla);
        w.writeString(prefijo);
        w.writeU32(static_cast<uint32_t>(limite));

        OpCode resp_op{};
        std::vector<uint8_t> resp;
        std::vector<VorDB::ResultadoConsulta> out;
        if (!transaccion(OpCode::SCAN_PREFIX, std::move(w).extraer(), resp_op, resp) || resp_op != OpCode::OK) {
            return out;
        }
        BufferReader r(resp);
        parsearResultadosConsulta(r, out);
        return out;
    }

    [[nodiscard]] std::vector<VorDB::ResultadoConsulta> scanRange(
        std::string_view tabla,
        std::string_view inicio_inclusivo,
        std::string_view fin_exclusivo,
        std::size_t limite = 0) {
        BufferWriter w;
        w.writeString(boveda_);
        w.writeString(tabla);
        w.writeString(inicio_inclusivo);
        w.writeString(fin_exclusivo);
        w.writeU32(static_cast<uint32_t>(limite));

        OpCode resp_op{};
        std::vector<uint8_t> resp;
        std::vector<VorDB::ResultadoConsulta> out;
        if (!transaccion(OpCode::SCAN_RANGE, std::move(w).extraer(), resp_op, resp) || resp_op != OpCode::OK) {
            return out;
        }
        BufferReader r(resp);
        parsearResultadosConsulta(r, out);
        return out;
    }

    [[nodiscard]] std::vector<VorDB::ResultadoConsulta> ultimosN(
        std::string_view tabla,
        std::size_t n) {
        BufferWriter w;
        w.writeString(boveda_);
        w.writeString(tabla);
        w.writeU32(static_cast<uint32_t>(n));

        OpCode resp_op{};
        std::vector<uint8_t> resp;
        std::vector<VorDB::ResultadoConsulta> out;
        if (!transaccion(OpCode::ULTIMOS_N, std::move(w).extraer(), resp_op, resp) || resp_op != OpCode::OK) {
            return out;
        }
        BufferReader r(resp);
        parsearResultadosConsulta(r, out);
        return out;
    }

    std::size_t purgarAnterioresA(std::string_view tabla, int64_t limite_timestamp_ns) {
        BufferWriter w;
        w.writeString(boveda_);
        w.writeString(tabla);
        w.writeI64(limite_timestamp_ns);

        OpCode resp_op{};
        std::vector<uint8_t> resp;
        if (!transaccion(OpCode::PURGAR_TTL, std::move(w).extraer(), resp_op, resp) || resp_op != OpCode::OK) {
            return 0;
        }
        BufferReader r(resp);
        uint64_t n = 0;
        return r.readU64(n) ? static_cast<std::size_t>(n) : 0;
    }

    // Sobrecargas de conveniencia sobre TABLA_DEFAULT
    bool put(const std::string& clave, const VorCelda& valor) {
        return put(VorDB::TABLA_DEFAULT, clave, valor);
    }

    bool get(const std::string& clave, VorCelda& salida) {
        return get(VorDB::TABLA_DEFAULT, clave, salida);
    }

    bool erase(const std::string& clave) {
        return erase(VorDB::TABLA_DEFAULT, clave);
    }
};

} // namespace klib::ipc
