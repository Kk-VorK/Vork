#include "klib/core/platform.hpp"
#include "klib/db/vordb.hpp"
#include "klib/db/wal.hpp"
#include "klib/fs/vault.hpp"
#include "klib/ipc/protocol.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <vector>

namespace fs_std = std::filesystem;
using namespace klib;
using namespace klib::ipc;

namespace {

constexpr int MAX_CLIENTES_ACTIVOS = 128;
constexpr std::chrono::milliseconds TIMEO_CLIENTE{15000};

std::atomic<bool> g_ejecutando{true};

void manejadorSenal() noexcept {
    g_ejecutando.store(false, std::memory_order_release);
}

struct BovedaGestionada {
    VorDB db;
    db::WriteAheadLog wal;
    fs_std::path ruta_archivo;
    fs_std::path ruta_wal;
    std::atomic<bool> sucia{false};
};

class GestorBovedas {
private:
    fs_std::path dir_datos_;
    mutable std::shared_mutex mtx_mapa_;
    std::unordered_map<std::string, std::shared_ptr<BovedaGestionada>> bovedas_;

    [[nodiscard]] static std::string construirClaveInterna([[maybe_unused]] std::string_view sujeto,
                                                          std::string_view nombre) {
        return std::string(nombre);
    }

public:
    explicit GestorBovedas(fs_std::path dir_datos) : dir_datos_(std::move(dir_datos)) {
        std::error_code ec;
        fs_std::create_directories(dir_datos_, ec);
        fs_std::permissions(dir_datos_,
                            fs_std::perms::owner_all | fs_std::perms::group_read | fs_std::perms::group_exec,
                            fs_std::perm_options::replace, ec);
    }

    // Obtiene (o carga/reconstruye .k + .w bajo demanda) la bóveda para una identidad y nombre
    [[nodiscard]] std::shared_ptr<BovedaGestionada> obtenerOCrear(std::string_view sujeto,
                                                                  std::string_view nombre) {
        if (!nombreBovedaValido(nombre)) return nullptr;
        std::string clave_interna = construirClaveInterna(sujeto, nombre);

        {
            std::shared_lock lock(mtx_mapa_);
            if (auto it = bovedas_.find(clave_interna); it != bovedas_.end()) {
                return it->second;
            }
        }

        std::unique_lock lock(mtx_mapa_);
        if (auto it = bovedas_.find(clave_interna); it != bovedas_.end()) {
            return it->second;
        }

        auto boveda = std::make_shared<BovedaGestionada>();
        boveda->ruta_archivo = dir_datos_ / (clave_interna + ".k");
        boveda->ruta_wal     = dir_datos_ / (clave_interna + ".w");

        if (fs_std::exists(boveda->ruta_archivo)) {
            if (!fs::KFileVault::cargarDB(boveda->db, boveda->ruta_archivo.string())) {
                std::cerr << "[klibd] Aviso: fallo al cargar " << boveda->ruta_archivo
                          << ", iniciando bóveda vacía.\n";
            } else {
                std::cout << "[klibd] Bóveda cargada: " << boveda->ruta_archivo.filename()
                          << " (" << boveda->db.totalRecords() << " registros)\n";
            }
        }

        // Recuperación ante corte de luz: reproducir operaciones del diario .w si existe
        if (fs_std::exists(boveda->ruta_wal)) {
            std::size_t recuperadas = db::WriteAheadLog::reproducir(boveda->ruta_wal, boveda->db);
            if (recuperadas > 0) {
                std::cout << "[klibd] WAL recuperado (" << boveda->ruta_wal.filename()
                          << "): " << recuperadas << " operación(es) aplicadas.\n";
                boveda->sucia.store(true, std::memory_order_release);
            }
        }

        boveda->wal.configurar(boveda->ruta_wal, true);
        bovedas_[clave_interna] = boveda;
        return boveda;
    }

    // Persiste en disco únicamente las bóvedas modificadas (dirty == true) y compacta su .w
    std::size_t guardarSucias(bool forzar_todas = false) {
        std::vector<std::shared_ptr<BovedaGestionada>> lista;
        {
            std::shared_lock lock(mtx_mapa_);
            lista.reserve(bovedas_.size());
            for (const auto& [_, ptr] : bovedas_) {
                lista.push_back(ptr);
            }
        }

        std::size_t guardadas = 0;
        for (const auto& b : lista) {
            bool estaba_sucia = b->sucia.exchange(false, std::memory_order_acq_rel);
            if (estaba_sucia || forzar_todas) {
                if (fs::KFileVault::guardarDB(b->db, b->ruta_archivo.string())) {
                    b->wal.truncar();
                    guardadas++;
                } else {
                    b->sucia.store(true, std::memory_order_release);
                    std::cerr << "[klibd] Error guardando " << b->ruta_archivo << "\n";
                }
            }
        }
        return guardadas;
    }

    [[nodiscard]] std::size_t cantidadBovedasActivas() const {
        std::shared_lock lock(mtx_mapa_);
        return bovedas_.size();
    }
};

// ACL opcional por identidad de peer (PeerIdentity::subject).
// POSIX: uid:<n> (se aceptan también líneas numéricas históricas <n>).
// Windows: sid:S-1-5-... (se rechazan líneas numéricas).
// Formato por línea: <sujeto> = <boveda>:rw|<boveda>:ro[, ...] o <sujeto> = * [:rw|:ro]
class AclBovedas {
public:
    struct Permiso {
        bool lectura{false};
        bool escritura{false};
    };

private:
    bool activa_{false};
    std::unordered_map<std::string, std::unordered_map<std::string, Permiso>> reglas_;
    std::unordered_map<std::string, Permiso> comodines_;

    static std::string_view recortar(std::string_view sv) noexcept {
        while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) sv.remove_prefix(1);
        while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) sv.remove_suffix(1);
        return sv;
    }

    static bool normalizarSujeto(std::string_view texto, std::string& salida) {
        if (texto.empty()) return false;
#if defined(_WIN32)
        // En Windows solo se admite el SID emitido por peer_identity; nunca un UID numérico.
        if (texto.size() <= 4 || texto.substr(0, 4) != "sid:") return false;
        salida = std::string(texto);
        return true;
#else
        if (texto.substr(0, 4) == "uid:") {
            const std::string_view numero = texto.substr(4);
            if (numero.empty()) return false;
            for (char c : numero) {
                if (!std::isdigit(static_cast<unsigned char>(c))) return false;
            }
            salida = std::string(texto);
            return true;
        }
        for (char c : texto) {
            if (!std::isdigit(static_cast<unsigned char>(c))) return false;
        }
        salida = "uid:" + std::string(texto);
        return true;
#endif
    }

    static bool parsearModo(std::string_view modo, Permiso& out) noexcept {
        if (modo == "rw" || modo == "*") {
            out = {true, true};
            return true;
        }
        if (modo == "ro") {
            out = {true, false};
            return true;
        }
        return false;
    }

    static void fusionar(Permiso& destino, Permiso origen) noexcept {
        destino.lectura = destino.lectura || origen.lectura;
        destino.escritura = destino.escritura || origen.escritura;
    }

public:
    [[nodiscard]] bool activa() const noexcept { return activa_; }
    [[nodiscard]] std::size_t cantidadIdentidades() const noexcept {
        return reglas_.size() + comodines_.size();
    }

    static std::optional<AclBovedas> cargar(const std::string& ruta) {
        std::ifstream ifs(ruta);
        if (!ifs.is_open()) {
            std::cerr << "[klibd] No se pudo abrir --acl-file: " << ruta << "\n";
            return std::nullopt;
        }

        AclBovedas acl;
        acl.activa_ = true;
        std::string linea;
        std::size_t num_linea = 0;
        while (std::getline(ifs, linea)) {
            ++num_linea;
            const std::string_view sv = recortar(linea);
            if (sv.empty() || sv.front() == '#') continue;

            const auto eq = sv.find('=');
            if (eq == std::string_view::npos) {
                std::cerr << "[klibd] ACL " << ruta << ":" << num_linea << " -> línea inválida\n";
                continue;
            }
            const std::string_view lhs = recortar(sv.substr(0, eq));
            std::string sujeto;
            if (!normalizarSujeto(lhs, sujeto)) {
                std::cerr << "[klibd] ACL " << ruta << ":" << num_linea
#if defined(_WIN32)
                          << " -> SID inválido (esperado sid:S-1-5-...)\n";
#else
                          << " -> UID inválido (esperado uid:<n> o <n>)\n";
#endif
                continue;
            }

            std::string_view rhs = recortar(sv.substr(eq + 1));
            if (rhs == "*") {
                fusionar(acl.comodines_[sujeto], {true, true});
                continue;
            }

            bool alguna_valida = false;
            std::size_t inicio = 0;
            while (inicio < rhs.size()) {
                std::size_t coma = rhs.find(',', inicio);
                if (coma == std::string_view::npos) coma = rhs.size();
                const std::string_view entrada = recortar(rhs.substr(inicio, coma - inicio));
                inicio = coma + 1;
                if (entrada.empty()) continue;

                const auto colon = entrada.find(':');
                const std::string_view nombre = recortar(entrada.substr(0, colon));
                const std::string_view modo = (colon == std::string_view::npos)
                                                  ? std::string_view("rw")
                                                  : recortar(entrada.substr(colon + 1));
                Permiso permiso{};
                if (!parsearModo(modo, permiso) || (nombre != "*" && !nombreBovedaValido(nombre))) {
                    std::cerr << "[klibd] ACL " << ruta << ":" << num_linea
                              << " -> entrada ignorada: " << entrada << "\n";
                    continue;
                }
                if (nombre == "*") {
                    fusionar(acl.comodines_[sujeto], permiso);
                } else {
                    fusionar(acl.reglas_[sujeto][std::string(nombre)], permiso);
                }
                alguna_valida = true;
            }
            if (!alguna_valida) {
                std::cerr << "[klibd] ACL " << ruta << ":" << num_linea
                          << " -> sin entradas válidas para identidad " << sujeto << "\n";
            }
        }
        return acl;
    }

    [[nodiscard]] bool permite(std::string_view sujeto, std::string_view boveda,
                               bool escritura) const noexcept {
        if (!activa_) return true;
        const auto it = reglas_.find(std::string(sujeto));
        if (it != reglas_.end()) {
            if (const auto b = it->second.find(std::string(boveda)); b != it->second.end()) {
                return escritura ? b->second.escritura : b->second.lectura;
            }
        }
        if (const auto wc = comodines_.find(std::string(sujeto)); wc != comodines_.end()) {
            return escritura ? wc->second.escritura : wc->second.lectura;
        }
        return false;
    }
};

[[nodiscard]] bool esOperacionEscritura(OpCode op) noexcept {
    switch (op) {
        case OpCode::PUT:
        case OpCode::ERASE:
        case OpCode::PURGAR_TTL:
        case OpCode::CREATE_TABLE:
        case OpCode::DROP_TABLE:
        case OpCode::CLEAR_VAULT:
        case OpCode::SAVE_NOW:
            return true;
        default:
            return false;
    }
}

bool leerExacto(platform::SocketHandle fd, void* dst, std::size_t len) noexcept {
    if (len == 0) return true;
    return platform::recv_all(
        fd, std::span<std::uint8_t>(static_cast<std::uint8_t*>(dst), len));
}

bool escribirExacto(platform::SocketHandle fd, const void* src, std::size_t len) noexcept {
    if (len == 0) return true;
    return platform::send_all(
        fd, std::span<const std::uint8_t>(static_cast<const std::uint8_t*>(src), len));
}

bool enviarRespuesta(platform::SocketHandle fd, OpCode estado, uint32_t seq_id,
                     const std::vector<uint8_t>& payload = {}) {
    CabeceraKIPC cab;
    cab.opcode = estado;
    cab.payload_len = static_cast<uint32_t>(payload.size());
    cab.secuencia_id = seq_id;
    auto hdr_bytes = cab.serializar();

    if (!escribirExacto(fd, hdr_bytes.data(), hdr_bytes.size())) return false;
    if (!payload.empty() && !escribirExacto(fd, payload.data(), payload.size())) return false;
    return true;
}

void atenderCliente(platform::SocketHandle client_fd, GestorBovedas& gestor, const AclBovedas& acl) {
    (void)platform::set_socket_timeouts(client_fd, TIMEO_CLIENTE, TIMEO_CLIENTE);

    // 1. Obtener credenciales reales del proceso cliente mediante la capa de plataforma
    const auto identidad = platform::peer_identity(client_fd);
    if (!identidad || !identidad->valid()) {
        platform::close_socket(client_fd);
        return;
    }
    const std::string& cliente_sujeto = identidad->subject;
    auto tablaValida = [](std::string_view t, bool permitir_vacia = false) {
        return (permitir_vacia && t.empty()) || nombreTablaValido(t);
    };

    std::array<uint8_t, HEADER_SIZE> hdr_raw{};
    std::vector<uint8_t> payload_in;

    while (g_ejecutando.load(std::memory_order_acquire)) {
        if (!leerExacto(client_fd, hdr_raw.data(), HEADER_SIZE)) break;

        CabeceraKIPC cab;
        if (!CabeceraKIPC::deserializar(hdr_raw, cab)) {
            enviarRespuesta(client_fd, OpCode::ERR_INVALID, 0);
            break;
        }

        payload_in.resize(cab.payload_len);
        if (cab.payload_len > 0 && !leerExacto(client_fd, payload_in.data(), cab.payload_len)) {
            break;
        }

        BufferReader reader(payload_in);
        BufferWriter writer;

        if (cab.opcode == OpCode::PING) {
            writer.writeString("PONG_KLIBD_V2");
            enviarRespuesta(client_fd, OpCode::OK, cab.secuencia_id, std::move(writer).extraer());
            continue;
        }

        if (cab.opcode == OpCode::TELEMETRIA) {
            auto tm = VorDB::estadoSeguridadRAM();
            writer.writeU64(static_cast<uint64_t>(tm.tamano_pagina_bytes));
            writer.writeU64(tm.bloques_anclados_mlock);
            writer.writeU64(tm.bloques_excluidos_dump);
            writer.writeU64(tm.degradaciones_mlock);
            writer.writeU64(static_cast<uint64_t>(gestor.cantidadBovedasActivas()));
            enviarRespuesta(client_fd, OpCode::OK, cab.secuencia_id, std::move(writer).extraer());
            continue;
        }

        // Todas las demás operaciones requieren nombre de bóveda como primer campo
        std::string nombre_boveda;
        if (!reader.readString(nombre_boveda)) {
            enviarRespuesta(client_fd, OpCode::ERR_INVALID, cab.secuencia_id);
            continue;
        }

        if (!acl.permite(cliente_sujeto, nombre_boveda, esOperacionEscritura(cab.opcode))) {
            enviarRespuesta(client_fd, OpCode::ERR_ACCESS, cab.secuencia_id);
            continue;
        }

        auto boveda = gestor.obtenerOCrear(cliente_sujeto, nombre_boveda);
        if (!boveda) {
            enviarRespuesta(client_fd, OpCode::ERR_ACCESS, cab.secuencia_id);
            continue;
        }

        switch (cab.opcode) {
            case OpCode::PUT: {
                std::string tabla, clave;
                VorCelda valor;
                if (!reader.readString(tabla) || !reader.readString(clave) || !reader.readCelda(valor) ||
                    !tablaValida(tabla) || !claveValida(clave)) {
                    enviarRespuesta(client_fd, OpCode::ERR_INVALID, cab.secuencia_id);
                    break;
                }
                if (boveda->db.put(tabla, clave, valor, PuertoEntrada::IngestaBinaria)) {
                    boveda->wal.registrarPut(tabla, clave, valor);
                    boveda->sucia.store(true, std::memory_order_release);
                    enviarRespuesta(client_fd, OpCode::OK, cab.secuencia_id);
                } else {
                    enviarRespuesta(client_fd, OpCode::ERR_INVALID, cab.secuencia_id);
                }
                break;
            }

            case OpCode::GET: {
                std::string tabla, clave;
                if (!reader.readString(tabla) || !reader.readString(clave) ||
                    !tablaValida(tabla) || !claveValida(clave)) {
                    enviarRespuesta(client_fd, OpCode::ERR_INVALID, cab.secuencia_id);
                    break;
                }
                VorCelda salida;
                if (boveda->db.get(tabla, clave, salida, PuertoSalida::ExportacionAuditoria)) {
                    writer.writeCelda(salida);
                    enviarRespuesta(client_fd, OpCode::OK, cab.secuencia_id, std::move(writer).extraer());
                } else {
                    enviarRespuesta(client_fd, OpCode::NOT_FOUND, cab.secuencia_id);
                }
                break;
            }

            case OpCode::ERASE: {
                std::string tabla, clave;
                if (!reader.readString(tabla) || !reader.readString(clave) ||
                    !tablaValida(tabla) || !claveValida(clave)) {
                    enviarRespuesta(client_fd, OpCode::ERR_INVALID, cab.secuencia_id);
                    break;
                }
                if (boveda->db.erase(tabla, clave)) {
                    boveda->wal.registrarErase(tabla, clave);
                    boveda->sucia.store(true, std::memory_order_release);
                    enviarRespuesta(client_fd, OpCode::OK, cab.secuencia_id);
                } else {
                    enviarRespuesta(client_fd, OpCode::NOT_FOUND, cab.secuencia_id);
                }
                break;
            }

            case OpCode::CONTAINS: {
                std::string tabla, clave;
                if (!reader.readString(tabla) || !reader.readString(clave) ||
                    !tablaValida(tabla) || !claveValida(clave)) {
                    enviarRespuesta(client_fd, OpCode::ERR_INVALID, cab.secuencia_id);
                    break;
                }
                writer.writeU8(boveda->db.contains(clave, tabla) ? 1 : 0);
                enviarRespuesta(client_fd, OpCode::OK, cab.secuencia_id, std::move(writer).extraer());
                break;
            }

            case OpCode::KEYS: {
                std::string tabla;
                if (!reader.readString(tabla) || !tablaValida(tabla)) {
                    enviarRespuesta(client_fd, OpCode::ERR_INVALID, cab.secuencia_id);
                    break;
                }
                auto lista = boveda->db.keys(tabla);
                writer.writeU32(static_cast<uint32_t>(lista.size()));
                for (const auto& k : lista) writer.writeString(k);
                enviarRespuesta(client_fd, OpCode::OK, cab.secuencia_id, std::move(writer).extraer());
                break;
            }

            case OpCode::SIZE: {
                std::string tabla;
                if (!reader.readString(tabla) || !tablaValida(tabla, true)) {
                    enviarRespuesta(client_fd, OpCode::ERR_INVALID, cab.secuencia_id);
                    break;
                }
                uint64_t n = tabla.empty() ? boveda->db.totalRecords() : boveda->db.size(tabla);
                writer.writeU64(n);
                enviarRespuesta(client_fd, OpCode::OK, cab.secuencia_id, std::move(writer).extraer());
                break;
            }

            case OpCode::SCAN_PREFIX: {
                std::string tabla, prefijo;
                uint32_t limite = 0;
                if (!reader.readString(tabla) || !reader.readString(prefijo) || !reader.readU32(limite) ||
                    !tablaValida(tabla) || !textoClaveValido(prefijo, true)) {
                    enviarRespuesta(client_fd, OpCode::ERR_INVALID, cab.secuencia_id);
                    break;
                }
                auto res = boveda->db.scanPrefix(tabla, prefijo, limite, PuertoSalida::ExportacionAuditoria);
                writer.writeU32(static_cast<uint32_t>(res.size()));
                for (const auto& item : res) {
                    writer.writeString(item.clave);
                    writer.writeCelda(item.valor);
                    writer.writeI64(item.timestamp_ns);
                }
                enviarRespuesta(client_fd, OpCode::OK, cab.secuencia_id, std::move(writer).extraer());
                break;
            }

            case OpCode::SCAN_RANGE: {
                std::string tabla, inicio, fin;
                uint32_t limite = 0;
                if (!reader.readString(tabla) || !reader.readString(inicio) ||
                    !reader.readString(fin) || !reader.readU32(limite) ||
                    !tablaValida(tabla) || !textoClaveValido(inicio, true) || !textoClaveValido(fin, true)) {
                    enviarRespuesta(client_fd, OpCode::ERR_INVALID, cab.secuencia_id);
                    break;
                }
                auto res = boveda->db.scanRange(tabla, inicio, fin, limite, PuertoSalida::ExportacionAuditoria);
                writer.writeU32(static_cast<uint32_t>(res.size()));
                for (const auto& item : res) {
                    writer.writeString(item.clave);
                    writer.writeCelda(item.valor);
                    writer.writeI64(item.timestamp_ns);
                }
                enviarRespuesta(client_fd, OpCode::OK, cab.secuencia_id, std::move(writer).extraer());
                break;
            }

            case OpCode::ULTIMOS_N: {
                std::string tabla;
                uint32_t n = 0;
                if (!reader.readString(tabla) || !reader.readU32(n) || !tablaValida(tabla)) {
                    enviarRespuesta(client_fd, OpCode::ERR_INVALID, cab.secuencia_id);
                    break;
                }
                auto res = boveda->db.ultimosN(tabla, n, PuertoSalida::ExportacionAuditoria);
                writer.writeU32(static_cast<uint32_t>(res.size()));
                for (const auto& item : res) {
                    writer.writeString(item.clave);
                    writer.writeCelda(item.valor);
                    writer.writeI64(item.timestamp_ns);
                }
                enviarRespuesta(client_fd, OpCode::OK, cab.secuencia_id, std::move(writer).extraer());
                break;
            }

            case OpCode::PURGAR_TTL: {
                std::string tabla;
                int64_t limite_ns = 0;
                if (!reader.readString(tabla) || !reader.readI64(limite_ns) || !tablaValida(tabla)) {
                    enviarRespuesta(client_fd, OpCode::ERR_INVALID, cab.secuencia_id);
                    break;
                }
                std::size_t purgados = boveda->db.purgarAnterioresA(tabla, limite_ns);
                if (purgados > 0) boveda->sucia.store(true, std::memory_order_release);
                writer.writeU64(static_cast<uint64_t>(purgados));
                enviarRespuesta(client_fd, OpCode::OK, cab.secuencia_id, std::move(writer).extraer());
                break;
            }

            case OpCode::CREATE_TABLE: {
                std::string tabla;
                if (!reader.readString(tabla) || !tablaValida(tabla)) {
                    enviarRespuesta(client_fd, OpCode::ERR_INVALID, cab.secuencia_id);
                    break;
                }
                bool ok = boveda->db.createTable(tabla);
                if (ok) boveda->sucia.store(true, std::memory_order_release);
                writer.writeU8(ok ? 1 : 0);
                enviarRespuesta(client_fd, OpCode::OK, cab.secuencia_id, std::move(writer).extraer());
                break;
            }

            case OpCode::DROP_TABLE: {
                std::string tabla;
                if (!reader.readString(tabla) || !tablaValida(tabla)) {
                    enviarRespuesta(client_fd, OpCode::ERR_INVALID, cab.secuencia_id);
                    break;
                }
                bool ok = boveda->db.dropTable(tabla);
                if (ok) {
                    boveda->wal.registrarDropTable(tabla);
                    boveda->sucia.store(true, std::memory_order_release);
                }
                writer.writeU8(ok ? 1 : 0);
                enviarRespuesta(client_fd, OpCode::OK, cab.secuencia_id, std::move(writer).extraer());
                break;
            }

            case OpCode::HAS_TABLE: {
                std::string tabla;
                if (!reader.readString(tabla) || !tablaValida(tabla)) {
                    enviarRespuesta(client_fd, OpCode::ERR_INVALID, cab.secuencia_id);
                    break;
                }
                writer.writeU8(boveda->db.hasTable(tabla) ? 1 : 0);
                enviarRespuesta(client_fd, OpCode::OK, cab.secuencia_id, std::move(writer).extraer());
                break;
            }

            case OpCode::TABLES: {
                auto lista = boveda->db.tables();
                writer.writeU32(static_cast<uint32_t>(lista.size()));
                for (const auto& t : lista) writer.writeString(t);
                enviarRespuesta(client_fd, OpCode::OK, cab.secuencia_id, std::move(writer).extraer());
                break;
            }

            case OpCode::CLEAR_VAULT: {
                boveda->db.clear();
                boveda->wal.registrarClear();
                boveda->sucia.store(true, std::memory_order_release);
                enviarRespuesta(client_fd, OpCode::OK, cab.secuencia_id);
                break;
            }

            case OpCode::SAVE_NOW: {
                bool ok = fs::KFileVault::guardarDB(boveda->db, boveda->ruta_archivo.string());
                if (ok) {
                    boveda->wal.truncar();
                    boveda->sucia.store(false, std::memory_order_release);
                }
                enviarRespuesta(client_fd, ok ? OpCode::OK : OpCode::ERR_INTERNAL, cab.secuencia_id);
                break;
            }

            default:
                enviarRespuesta(client_fd, OpCode::ERR_INVALID, cab.secuencia_id);
                break;
        }
    }

    platform::close_socket(client_fd);
}

// Registro de clientes activos: limita la concurrencia y permite apagar con
// shutdown()+join() antes de destruir GestorBovedas (evita use-after-free).
class PoolClientes {
private:
    struct Entrada {
        platform::SocketHandle fd;
        std::thread hilo;
    };
    std::mutex mtx_;
    std::vector<Entrada> entradas_;

public:
    [[nodiscard]] bool registrar(platform::SocketHandle client_fd, GestorBovedas& gestor,
                                 const AclBovedas& acl) {
        std::lock_guard lock(mtx_);
        if (entradas_.size() >= MAX_CLIENTES_ACTIVOS) return false;
        entradas_.push_back({client_fd, std::thread([this, client_fd, &gestor, &acl] {
            atenderCliente(client_fd, gestor, acl);
            std::lock_guard salida(mtx_);
            auto it = std::find_if(entradas_.begin(), entradas_.end(),
                                   [client_fd](const Entrada& e) { return e.fd == client_fd; });
            if (it != entradas_.end()) {
                std::thread propio = std::move(it->hilo);
                entradas_.erase(it);
                propio.detach(); // el propio hilo se retira: no puede unirse a sí mismo
            }
        })});
        return true;
    }

    void cerrarTodos() {
        std::vector<std::thread> por_unir;
        {
            std::lock_guard lock(mtx_);
            for (const auto& e : entradas_) platform::shutdown_socket(e.fd);
            por_unir.reserve(entradas_.size());
            for (auto& e : entradas_) por_unir.push_back(std::move(e.hilo));
            entradas_.clear();
        }
        for (auto& t : por_unir) {
            if (t.joinable()) t.join();
        }
    }
};

} // namespace

int main(int argc, char* argv[]) {
    const auto rutas = platform::default_paths();
    std::string ruta_socket = rutas.socket.string();
    std::string dir_datos = rutas.data_dir.string();
    std::string ruta_acl;
    int intervalo_guardado_seg = 15;

    for (int i = 1; i < argc; ++i) {
        std::string_view arg(argv[i]);
        if (arg == "--socket" && i + 1 < argc) {
            ruta_socket = argv[++i];
        } else if (arg == "--data-dir" && i + 1 < argc) {
            dir_datos = argv[++i];
        } else if (arg == "--acl-file" && i + 1 < argc) {
            ruta_acl = argv[++i];
        } else if (arg == "--save-interval" && i + 1 < argc) {
            int valor = 0;
            const std::string_view sv(argv[++i]);
            const auto [fin, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), valor);
            if (ec != std::errc{} || fin != sv.data() + sv.size() || valor < 1) {
                std::cerr << "[klibd] --save-interval inválido: " << sv << "\n";
                return 1;
            }
            intervalo_guardado_seg = valor;
        }
    }

    AclBovedas acl;
    if (!ruta_acl.empty()) {
        auto cargada = AclBovedas::cargar(ruta_acl);
        if (!cargada) return 1;
        acl = std::move(*cargada);
        std::cout << "[klibd] ACL activa (" << ruta_acl << "): "
                  << acl.cantidadIdentidades() << " identidad(es)\n";
    }

    platform::install_shutdown_handler(manejadorSenal);
    platform::suppress_sigpipe();

    fs_std::path path_sock(ruta_socket);
    std::error_code ec_fs;
    if (path_sock.has_parent_path()) {
        fs_std::create_directories(path_sock.parent_path(), ec_fs);
    }

    // Permisos 0660 para acceso local controlado por propietario/grupo
    std::error_code ec_sock;
    auto servidor = platform::listen_unix(ruta_socket, 0660, 64, &ec_sock);
    if (!servidor) {
        std::cerr << "[klibd] No se pudo abrir Unix Domain Socket en " << ruta_socket
                  << ": " << ec_sock.message() << "\n";
        return 1;
    }
    const platform::SocketHandle server_fd = *servidor;

    GestorBovedas gestor(dir_datos);
    PoolClientes pool;
    std::cout << "[klibd] Demonio activo en " << ruta_socket
              << " | Bóvedas en " << dir_datos
              << " | Autoguardado cada " << intervalo_guardado_seg << "s\n";

    // Hilo de autoguardado periódico en segundo plano
    std::thread hilo_autosave([&]() {
        int ticks = 0;
        while (g_ejecutando.load(std::memory_order_acquire)) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            if (!g_ejecutando.load(std::memory_order_acquire)) break;
            if (++ticks >= intervalo_guardado_seg) {
                ticks = 0;
                std::size_t n = gestor.guardarSucias(false);
                if (n > 0) {
                    std::cout << "[klibd] Autoguardado completado (" << n << " bóveda(s)).\n";
                }
            }
        }
    });

    // Bucle principal de aceptación de conexiones con espera portable
    while (g_ejecutando.load(std::memory_order_acquire)) {
        if (!platform::wait_readable(server_fd, std::chrono::milliseconds(500))) continue;

        auto client_fd = platform::accept_socket(server_fd);
        if (!client_fd) continue;
        if (!pool.registrar(*client_fd, gestor, acl)) {
            enviarRespuesta(*client_fd, OpCode::ERR_INTERNAL, 0);
            platform::close_socket(*client_fd);
        }
    }

    std::cout << "\n[klibd] Señal de apagado recibida. Cerrando clientes y guardando bóvedas...\n";
    pool.cerrarTodos();
    if (hilo_autosave.joinable()) hilo_autosave.join();
    gestor.guardarSucias(false);

    platform::close_socket(server_fd);
    std::error_code ec_rm;
    fs_std::remove(ruta_socket, ec_rm);
    std::cout << "[klibd] Apagado limpio completado.\n";
    return 0;
}
