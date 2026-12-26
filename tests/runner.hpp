#pragma once

// Runner mínimo C++23 sin dependencias externas: registra casos por suite
// mediante KLIB_TEST("suite/nombre") y permite filtrar por prefijo argv[1].

#include <atomic>
#include <exception>
#include <iostream>
#include <string>
#include <vector>

namespace klib::tests {

struct Caso {
    std::string nombre;
    void (*fn)();
};

inline std::vector<Caso>& registro() {
    static std::vector<Caso> casos;
    return casos;
}

inline std::atomic<int>& chequeos() {
    static std::atomic<int> total{0};
    return total;
}

inline std::atomic<int>& fallos() {
    static std::atomic<int> total{0};
    return total;
}

inline std::string& casoActual() {
    static std::string nombre;
    return nombre;
}

struct Registrador {
    Registrador(const char* nombre, void (*fn)()) {
        registro().push_back({nombre, fn});
    }
};

struct RequisitoFallido : std::exception {};

inline void fallar(const char* expr, const char* archivo, int linea, bool critico) {
    ++fallos();
    std::cerr << "  [FAIL] " << casoActual() << " :: " << archivo << ":" << linea
              << " -> " << expr << "\n";
    if (critico) throw RequisitoFallido{};
}

inline int ejecutar(int argc, char* argv[]) {
    const std::string filtro = (argc > 1) ? argv[1] : "all";
    int ejecutados = 0;
    const int fallos_iniciales = fallos();

    for (const auto& caso : registro()) {
        if (filtro != "all" && caso.nombre != filtro &&
            !caso.nombre.starts_with(filtro + "/")) {
            continue;
        }
        ++ejecutados;
        casoActual() = caso.nombre;
        const int fallos_caso = fallos();
        try {
            caso.fn();
        } catch (const RequisitoFallido&) {
            // REQUIRE ya registró el fallo: aborta solo este caso.
        } catch (const std::exception& e) {
            ++fallos();
            std::cerr << "  [FAIL] " << caso.nombre << " :: excepcion inesperada: " << e.what() << "\n";
        } catch (...) {
            ++fallos();
            std::cerr << "  [FAIL] " << caso.nombre << " :: excepcion desconocida\n";
        }
        if (fallos() == fallos_caso) {
            std::cout << "  [ OK ] " << caso.nombre << "\n";
        }
    }

    const int nuevos_fallos = fallos() - fallos_iniciales;
    if (ejecutados == 0) {
        std::cerr << "[CTEST] Sin casos para el filtro '" << filtro << "'\n";
        return 1;
    }
    std::cout << "[CTEST] filtro='" << filtro << "' casos=" << ejecutados
              << " chequeos=" << chequeos() << " fallos=" << nuevos_fallos << "\n";
    return nuevos_fallos == 0 ? 0 : 1;
}

} // namespace klib::tests

#define KLIB_CONCAT_IMPL(a, b) a##b
#define KLIB_CONCAT(a, b) KLIB_CONCAT_IMPL(a, b)

#define KLIB_TEST(nombre)                                                       \
    static void KLIB_CONCAT(klib_case_, __LINE__)();                            \
    static ::klib::tests::Registrador KLIB_CONCAT(klib_reg_, __LINE__)(         \
        nombre, &KLIB_CONCAT(klib_case_, __LINE__));                            \
    static void KLIB_CONCAT(klib_case_, __LINE__)()

#define CHECK(expr)                                                             \
    do {                                                                        \
        ++::klib::tests::chequeos();                                            \
        if (!(expr)) ::klib::tests::fallar(#expr, __FILE__, __LINE__, false);   \
    } while (false)

#define REQUIRE(expr)                                                           \
    do {                                                                        \
        ++::klib::tests::chequeos();                                            \
        if (!(expr)) ::klib::tests::fallar(#expr, __FILE__, __LINE__, true);    \
    } while (false)
