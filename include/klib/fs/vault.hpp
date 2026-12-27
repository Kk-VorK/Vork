#pragma once
#include "../core/platform.hpp"
#include "../db/vordb.hpp"

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <system_error>
#include <vector>

namespace klib::fs {

class KFileVault {
private:
    static std::string asegurarExtensionK(const std::string& ruta) {
        if (ruta.size() >= 2 && ruta.substr(ruta.size() - 2) == ".k") return ruta;
        return ruta + ".k";
    }

public:
    // ------------------------------------------------------------------------
    // Guardado atomico en disco mediante la capa de plataforma (temporal en el
    // mismo directorio + sincronizacion fisica + reemplazo atomico + fsync del
    // directorio padre en POSIX). Permisos 0600: solo el propietario.
    // ------------------------------------------------------------------------
    static bool guardarDB(const VorDB& db, const std::string& ruta_entrada) {
        const std::filesystem::path ruta_final(asegurarExtensionK(ruta_entrada));
        std::vector<uint8_t> payload = db.empaquetarDB();
        const std::span<const std::uint8_t> datos(payload.data(), payload.size());
        return platform::atomic_write_file(ruta_final, datos, 0600);
    }

    // ------------------------------------------------------------------------
    // Carga desde archivo .k mediante la capa de plataforma.
    // ------------------------------------------------------------------------
    static bool cargarDB(VorDB& db, const std::string& ruta_entrada) {
        const std::filesystem::path ruta_final(asegurarExtensionK(ruta_entrada));
        std::vector<uint8_t> buffer;
        if (!platform::read_file(ruta_final, buffer) || buffer.empty()) return false;
        return db.desempaquetarDB(buffer);
    }
};

} // namespace klib::fs
