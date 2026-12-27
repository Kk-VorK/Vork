#pragma once

#include "../core/platform.hpp"
#include "../core/vor.hpp"
#include "../ipc/protocol.hpp"
#include "vordb.hpp"

#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace klib::db {

namespace fs_std = std::filesystem;

inline constexpr std::array<char, 8> MAGIC_WAL = {'V', 'O', 'R', 'W', 'A', 'L', '0', '1'};

enum class WalOp : uint8_t {
    PUT        = 0x01,
    ERASE      = 0x02,
    DROP_TABLE = 0x03,
    CLEAR      = 0x04
};

// Write-Ahead Log (WAL) binario append-only para durabilidad ante cortes de energia.
// Cada registro lleva longitud + payload + checksum FNV-1a de 64 bits; si un apagon
// deja una entrada truncada al final del archivo, el replay se detiene limpiamente
// en el ultimo registro integro sin corromper la VorDB.
class WriteAheadLog {
private:
    fs_std::path ruta_;
    mutable std::mutex mtx_;
    platform::FileHandle fd_{platform::kInvalidFileHandle};
    bool sincronizar_inmediato_{true};
    uint64_t entradas_pendientes_{0};

    [[nodiscard]] bool fdAbierto() const noexcept {
        return fd_ != platform::kInvalidFileHandle;
    }

    bool abrirSiNecesarioLocked() {
        if (fdAbierto()) return true;
        if (ruta_.empty()) return false;

        std::error_code ec;
        if (ruta_.has_parent_path()) {
            fs_std::create_directories(ruta_.parent_path(), ec);
        }

        auto abierto = platform::open_file(ruta_, platform::FileOpenMode::Append, 0640);
        if (!abierto) return false;
        platform::FileHandle fd = *abierto;

        // Si el archivo esta vacio, escribimos la cabecera magica VORWAL01
        std::uint64_t tam = 0;
        if (!platform::file_size(fd, tam)) {
            platform::close_file(fd);
            return false;
        }
        if (tam == 0) {
            const std::span<const std::uint8_t> cabecera(
                reinterpret_cast<const std::uint8_t*>(MAGIC_WAL.data()), MAGIC_WAL.size());
            if (!platform::write_all(fd, cabecera)) {
                platform::close_file(fd);
                return false;
            }
            if (sincronizar_inmediato_) {
                (void)platform::sync_fd(fd);
            }
        }

        fd_ = fd;
        return true;
    }

    static bool escribirTodo(platform::FileHandle fd, const uint8_t* data, std::size_t len) noexcept {
        return platform::write_all(fd, std::span<const std::uint8_t>(data, len));
    }

    bool anexarRegistro(std::vector<uint8_t>&& payload) {
        std::lock_guard lock(mtx_);
        if (!abrirSiNecesarioLocked()) return false;

        const uint32_t len = static_cast<uint32_t>(payload.size());
        const uint64_t hash = seguridad::calcularIntegridad(payload);

        // Formato en disco: [uint32_t len][payload...][uint64_t fnv1a_64]
        std::vector<uint8_t> frame;
        frame.resize(sizeof(uint32_t) + payload.size() + sizeof(uint64_t));
        std::memcpy(frame.data(), &len, sizeof(uint32_t));
        if (!payload.empty()) {
            std::memcpy(frame.data() + sizeof(uint32_t), payload.data(), payload.size());
        }
        std::memcpy(frame.data() + sizeof(uint32_t) + payload.size(), &hash, sizeof(uint64_t));

        if (!escribirTodo(fd_, frame.data(), frame.size())) {
            return false;
        }

        if (sincronizar_inmediato_) {
            (void)platform::sync_fd(fd_);
        }
        entradas_pendientes_++;
        return true;
    }

public:
    explicit WriteAheadLog(fs_std::path ruta = {}, bool fsync_inmediato = true)
        : ruta_(std::move(ruta)), sincronizar_inmediato_(fsync_inmediato) {}

    ~WriteAheadLog() {
        cerrar();
    }

    WriteAheadLog(const WriteAheadLog&) = delete;
    WriteAheadLog& operator=(const WriteAheadLog&) = delete;

    void configurar(fs_std::path ruta, bool fsync_inmediato = true) {
        std::lock_guard lock(mtx_);
        if (fdAbierto()) {
            platform::close_file(fd_);
            fd_ = platform::kInvalidFileHandle;
        }
        ruta_ = std::move(ruta);
        sincronizar_inmediato_ = fsync_inmediato;
        entradas_pendientes_ = 0;
    }

    void cerrar() noexcept {
        std::lock_guard lock(mtx_);
        if (fdAbierto()) {
            (void)platform::sync_fd(fd_);
            platform::close_file(fd_);
            fd_ = platform::kInvalidFileHandle;
        }
    }

    [[nodiscard]] uint64_t entradasPendientes() const noexcept {
        std::lock_guard lock(mtx_);
        return entradas_pendientes_;
    }

    [[nodiscard]] const fs_std::path& ruta() const noexcept {
        return ruta_;
    }

    // ------------------------------------------------------------------------
    // Registro de mutaciones (Append-Only)
    // ------------------------------------------------------------------------
    bool registrarPut(std::string_view tabla, std::string_view clave, const VorCelda& valor) {
        ipc::BufferWriter w;
        w.writeU8(static_cast<uint8_t>(WalOp::PUT));
        w.writeString(tabla);
        w.writeString(clave);
        w.writeCelda(valor);
        return anexarRegistro(std::move(w).extraer());
    }

    bool registrarErase(std::string_view tabla, std::string_view clave) {
        ipc::BufferWriter w;
        w.writeU8(static_cast<uint8_t>(WalOp::ERASE));
        w.writeString(tabla);
        w.writeString(clave);
        return anexarRegistro(std::move(w).extraer());
    }

    bool registrarDropTable(std::string_view tabla) {
        ipc::BufferWriter w;
        w.writeU8(static_cast<uint8_t>(WalOp::DROP_TABLE));
        w.writeString(tabla);
        return anexarRegistro(std::move(w).extraer());
    }

    bool registrarClear() {
        ipc::BufferWriter w;
        w.writeU8(static_cast<uint8_t>(WalOp::CLEAR));
        return anexarRegistro(std::move(w).extraer());
    }

    // Trunca el WAL tras un volcado completo exitoso de KFileVault::guardarDB
    bool truncar() {
        std::lock_guard lock(mtx_);
        if (ruta_.empty()) return false;

        if (fdAbierto()) {
            platform::close_file(fd_);
            fd_ = platform::kInvalidFileHandle;
        }

        auto abierto = platform::open_file(ruta_, platform::FileOpenMode::WriteTruncate, 0640);
        if (!abierto) return false;
        platform::FileHandle fd = *abierto;
        const std::span<const std::uint8_t> cabecera(
            reinterpret_cast<const std::uint8_t*>(MAGIC_WAL.data()), MAGIC_WAL.size());
        if (!platform::write_all(fd, cabecera)) {
            platform::close_file(fd);
            return false;
        }
        (void)platform::sync_fd(fd);
        fd_ = fd;
        entradas_pendientes_ = 0;
        return true;
    }

    // Reconstruye sobre una VorDB las operaciones validas registradas en disco.
    // Devuelve el numero de operaciones aplicadas con exito.
    static std::size_t reproducir(const fs_std::path& ruta_wal, VorDB& db) {
        std::error_code ec;
        if (!fs_std::exists(ruta_wal, ec)) return 0;

        std::ifstream in(ruta_wal, std::ios::binary);
        if (!in.is_open()) return 0;

        std::array<char, 8> magic{};
        in.read(magic.data(), magic.size());
        if (in.gcount() != static_cast<std::streamsize>(magic.size()) || magic != MAGIC_WAL) {
            return 0;
        }

        std::size_t aplicadas = 0;
        std::vector<uint8_t> payload;

        while (in.peek() != std::ifstream::traits_type::eof()) {
            uint32_t len = 0;
            in.read(reinterpret_cast<char*>(&len), sizeof(uint32_t));
            if (in.gcount() != sizeof(uint32_t) || len == 0 || len > ipc::MAX_PAYLOAD_SIZE) {
                break; // Registro final incompleto tras apagon -> corte seguro
            }

            payload.resize(len);
            in.read(reinterpret_cast<char*>(payload.data()), len);
            if (in.gcount() != static_cast<std::streamsize>(len)) {
                break;
            }

            uint64_t hash_leido = 0;
            in.read(reinterpret_cast<char*>(&hash_leido), sizeof(uint64_t));
            if (in.gcount() != sizeof(uint64_t)) {
                break;
            }

            // Verificacion de integridad antes de tocar la VorDB
            if (seguridad::calcularIntegridad(payload) != hash_leido) {
                break;
            }

            ipc::BufferReader r(payload);
            uint8_t op_raw = 0;
            if (!r.readU8(op_raw)) break;

            switch (static_cast<WalOp>(op_raw)) {
                case WalOp::PUT: {
                    std::string tabla, clave;
                    VorCelda val;
                    if (r.readString(tabla) && r.readString(clave) && r.readCelda(val)) {
                        if (db.put(tabla, clave, val, PuertoEntrada::IngestaBinaria)) {
                            aplicadas++;
                        }
                    }
                    break;
                }
                case WalOp::ERASE: {
                    std::string tabla, clave;
                    if (r.readString(tabla) && r.readString(clave)) {
                        if (db.erase(tabla, clave)) {
                            aplicadas++;
                        }
                    }
                    break;
                }
                case WalOp::DROP_TABLE: {
                    std::string tabla;
                    if (r.readString(tabla)) {
                        if (db.dropTable(tabla)) {
                            aplicadas++;
                        }
                    }
                    break;
                }
                case WalOp::CLEAR: {
                    db.clear();
                    aplicadas++;
                    break;
                }
            }
        }

        return aplicadas;
    }
};

} // namespace klib::db
