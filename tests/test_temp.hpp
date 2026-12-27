#pragma once

// Directorio temporal único por proceso/prueba, eliminado al salir del ámbito.

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>
#include <system_error>

namespace klib::tests {

struct TempDir {
    std::filesystem::path ruta;

    explicit TempDir(const char* sufijo)
        : ruta(std::filesystem::temp_directory_path() /
               ("klib_test_" +
                std::to_string(static_cast<std::uint64_t>(
                    std::chrono::steady_clock::now().time_since_epoch().count())) +
                "_" + std::to_string(reinterpret_cast<std::uintptr_t>(this)) + "_" + sufijo)) {
        std::error_code ec;
        std::filesystem::remove_all(ruta, ec);
        std::filesystem::create_directories(ruta, ec);
    }

    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(ruta, ec);
    }

    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;

    std::filesystem::path operator()(const char* nombre) const { return ruta / nombre; }
};

} // namespace klib::tests
