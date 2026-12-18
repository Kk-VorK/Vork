#pragma once
#include "../db/vordb.hpp"

#include <cerrno>
#include <cstdint>
#include <fcntl.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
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
    // Guardado atómico en disco usando C POSIX (open/write/fsync/rename) y punteros
    // ------------------------------------------------------------------------
    static bool guardarDB(const VorDB& db, const std::string& ruta_entrada) {
        const std::string ruta_final = asegurarExtensionK(ruta_entrada);
        const std::string ruta_tmp   = ruta_final + ".tmp";

        std::vector<uint8_t> payload = db.empaquetarDB();
        const uint8_t* ptr = payload.data();
        const std::size_t total = payload.size();

        // Permisos 0600: lectura/escritura exclusiva para el propietario
        int fd = ::open(ruta_tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        if (fd < 0) return false;

        std::size_t escritos = 0;
        while (escritos < total) {
            ssize_t n = ::write(fd, ptr + escritos, total - escritos);
            if (n < 0) {
                if (errno == EINTR) continue;
                ::close(fd);
                ::unlink(ruta_tmp.c_str());
                return false;
            }
            escritos += static_cast<std::size_t>(n);
        }

        // Volcado físico garantizado a la SD / NVMe antes de renombrar
        if (::fsync(fd) != 0) {
            ::close(fd);
            ::unlink(ruta_tmp.c_str());
            return false;
        }
        ::close(fd);

        // Reemplazo atómico en el sistema de archivos
        if (::rename(ruta_tmp.c_str(), ruta_final.c_str()) != 0) {
            ::unlink(ruta_tmp.c_str());
            return false;
        }
        return true;
    }

    // ------------------------------------------------------------------------
    // Carga desde archivo .k usando punteros crudos y fstat
    // ------------------------------------------------------------------------
    static bool cargarDB(VorDB& db, const std::string& ruta_entrada) {
        const std::string ruta_final = asegurarExtensionK(ruta_entrada);

        int fd = ::open(ruta_final.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) return false;

        struct stat st{};
        if (::fstat(fd, &st) != 0 || st.st_size <= 0) {
            ::close(fd);
            return false;
        }

        const std::size_t total = static_cast<std::size_t>(st.st_size);
        std::vector<uint8_t> buffer(total);
        uint8_t* ptr = buffer.data();

        std::size_t leidos = 0;
        while (leidos < total) {
            ssize_t n = ::read(fd, ptr + leidos, total - leidos);
            if (n < 0) {
                if (errno == EINTR) continue;
                ::close(fd);
                return false;
            }
            if (n == 0) break;
            leidos += static_cast<std::size_t>(n);
        }
        ::close(fd);

        if (leidos != total) return false;
        return db.desempaquetarDB(buffer);
    }
};

} // namespace klib::fs
