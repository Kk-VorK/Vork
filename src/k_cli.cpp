#include "klib/ipc/client.hpp"

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace fs_std = std::filesystem;
using namespace klib;
using namespace klib::ipc;

namespace {

void imprimirAyuda() {
    std::cout << R"(k-cli (estilo BusyBox: invocacion directa k-<comando> o k-cli <comando>)

Uso:
  k-ping   [--sock RUTA]
  k-stats  [--sock RUTA]
  k-tables [--vault BOVEDA] [--sock RUTA]
  k-keys   [--vault BOVEDA] [--table TABLA] [--sock RUTA]
  k-put    <CLAVE> <VALOR> [--type str|int|float|bool] [--vault BOVEDA] [--table TABLA] [--sock RUTA]
  k-get    <CLAVE> [--vault BOVEDA] [--table TABLA] [--sock RUTA]
  k-del    <CLAVE> [--vault BOVEDA] [--table TABLA] [--sock RUTA]
  k-scan   <PREFIJO> [--limit N] [--vault BOVEDA] [--table TABLA] [--sock RUTA]
  k-last   <N> [--vault BOVEDA] [--table TABLA] [--sock RUTA]
  k-save   [--vault BOVEDA] [--sock RUTA]

Variables de entorno opcionales:
  KLIB_SOCKET   Ruta al socket (por defecto: /run/klibd/vortex.sock)
  KLIB_VAULT    Boveda por defecto (por defecto: default)
)";
}

void imprimirCelda(const VorCelda& celda) {
    std::visit([](const auto& v) {
        using T = std::decay_t<decltype(v)>;
        if constexpr (std::is_same_v<T, bool>) {
            std::cout << (v ? "true" : "false");
        } else if constexpr (std::is_same_v<T, int64_t> ||
                             std::is_same_v<T, double> ||
                             std::is_same_v<T, std::string>) {
            std::cout << v;
        } else if constexpr (std::is_same_v<T, R3>) {
            std::cout << "R3(" << v.x() << ", " << v.y() << ", " << v.z() << ")";
        } else if constexpr (std::is_same_v<T, Moment>) {
            std::cout << v;
        } else if constexpr (std::is_same_v<T, std::vector<uint8_t>>) {
            std::cout << "<bytes:" << v.size() << ">";
        }
    }, celda);
}

bool parsearValor(const std::string& raw, std::string_view tipo, VorCelda& out) {
    try {
        if (tipo == "str") {
            out = raw;
            return true;
        } else if (tipo == "int") {
            out = static_cast<int64_t>(std::stoll(raw));
            return true;
        } else if (tipo == "float") {
            out = std::stod(raw);
            return true;
        } else if (tipo == "bool") {
            if (raw == "1" || raw == "true" || raw == "TRUE" || raw == "si") {
                out = true;
                return true;
            }
            if (raw == "0" || raw == "false" || raw == "FALSE" || raw == "no") {
                out = false;
                return true;
            }
            return false;
        }
    } catch (...) {
        return false;
    }
    return false;
}

} // namespace

int main(int argc, char* argv[]) {
    std::string ruta_socket = "/run/klibd/vortex.sock";
    if (const char* env_sock = std::getenv("KLIB_SOCKET"); env_sock && *env_sock) {
        ruta_socket = env_sock;
    }

    std::string boveda = "default";
    if (const char* env_vault = std::getenv("KLIB_VAULT"); env_vault && *env_vault) {
        boveda = env_vault;
    }

    std::string tabla(VorDB::TABLA_DEFAULT);
    std::string tipo = "str";
    std::size_t limite = 0;

    // Detección estilo BusyBox: si argv[0] empieza por "k-" y no es "k-cli"
    std::string prog_name = fs_std::path(argv[0]).filename().string();
    std::string comando;
    int arg_idx = 1;

    if (prog_name.starts_with("k-") && prog_name != "k-cli") {
        comando = prog_name.substr(2);
    } else if (argc >= 2) {
        comando = argv[1];
        arg_idx = 2;
    } else {
        imprimirAyuda();
        return 1;
    }

    if (comando == "--help" || comando == "-h" || comando == "help") {
        imprimirAyuda();
        return 0;
    }

    // Separar flags opcionales de argumentos posicionales
    std::vector<std::string> posicionales;
    for (int i = arg_idx; i < argc; ++i) {
        std::string_view arg(argv[i]);
        if ((arg == "--sock" || arg == "-s") && i + 1 < argc) {
            ruta_socket = argv[++i];
        } else if ((arg == "--vault" || arg == "-v") && i + 1 < argc) {
            boveda = argv[++i];
        } else if ((arg == "--table" || arg == "-t") && i + 1 < argc) {
            tabla = argv[++i];
        } else if (arg == "--type" && i + 1 < argc) {
            tipo = argv[++i];
        } else if ((arg == "--limit" || arg == "-l") && i + 1 < argc) {
            limite = static_cast<std::size_t>(std::stoull(argv[++i]));
        } else if (arg == "--help" || arg == "-h") {
            imprimirAyuda();
            return 0;
        } else {
            posicionales.emplace_back(arg);
        }
    }

    VorClient cliente(boveda, ruta_socket);

    if (comando == "ping") {
        if (cliente.ping()) {
            std::cout << "PONG_KLIBD_V2 (" << ruta_socket << ")\n";
            return 0;
        }
        std::cerr << "Error: sin respuesta de klibd en " << ruta_socket << "\n";
        return 1;
    }

    if (comando == "stats") {
        TelemetriaRemota tm;
        if (!cliente.telemetria(tm)) {
            std::cerr << "Error: no se pudo leer telemetria de " << ruta_socket << "\n";
            return 1;
        }
        std::cout << "=== Telemetria klibd ===\n"
                  << "Socket:             " << ruta_socket << "\n"
                  << "Bovedas activas:    " << tm.bovedas_activas << "\n"
                  << "Pagina kernel:      " << tm.tamano_pagina_bytes << " bytes\n"
                  << "Bloques mlock:      " << tm.bloques_anclados_mlock << "\n"
                  << "Bloques no-dump:    " << tm.bloques_excluidos_dump << "\n"
                  << "Degradaciones RAM:  " << tm.degradaciones_mlock << "\n";
        return 0;
    }

    if (comando == "tables") {
        auto lista = cliente.tables();
        for (const auto& t : lista) {
            std::cout << t << "\n";
        }
        return 0;
    }

    if (comando == "keys") {
        auto lista = cliente.keys(tabla);
        for (const auto& k : lista) {
            std::cout << k << "\n";
        }
        return 0;
    }

    if (comando == "put") {
        if (posicionales.size() < 2) {
            std::cerr << "Uso: k-put <CLAVE> <VALOR> [--type str|int|float|bool]\n";
            return 1;
        }
        VorCelda celda;
        if (!parsearValor(posicionales[1], tipo, celda)) {
            std::cerr << "Error: valor invalido para tipo '" << tipo << "'\n";
            return 1;
        }
        if (cliente.put(tabla, posicionales[0], celda)) {
            std::cout << "OK\n";
            return 0;
        }
        std::cerr << "Error: fallo al escribir clave en boveda '" << boveda << "'\n";
        return 1;
    }

    if (comando == "get") {
        if (posicionales.empty()) {
            std::cerr << "Uso: k-get <CLAVE>\n";
            return 1;
        }
        VorCelda salida;
        if (cliente.get(tabla, posicionales[0], salida)) {
            imprimirCelda(salida);
            std::cout << "\n";
            return 0;
        }
        std::cerr << "(no encontrado)\n";
        return 1;
    }

    if (comando == "del" || comando == "erase") {
        if (posicionales.empty()) {
            std::cerr << "Uso: k-del <CLAVE>\n";
            return 1;
        }
        if (cliente.erase(tabla, posicionales[0])) {
            std::cout << "OK\n";
            return 0;
        }
        std::cerr << "(no encontrado)\n";
        return 1;
    }

    if (comando == "scan") {
        std::string prefijo = posicionales.empty() ? "" : posicionales[0];
        auto filas = cliente.scanPrefix(tabla, prefijo, limite);
        for (const auto& f : filas) {
            std::cout << f.clave << "\t";
            imprimirCelda(f.valor);
            std::cout << "\n";
        }
        return 0;
    }

    if (comando == "last") {
        std::size_t n = posicionales.empty() ? 10 : static_cast<std::size_t>(std::stoull(posicionales[0]));
        auto filas = cliente.ultimosN(tabla, n);
        for (const auto& f : filas) {
            std::cout << f.clave << "\t";
            imprimirCelda(f.valor);
            std::cout << "\n";
        }
        return 0;
    }

    if (comando == "save") {
        if (cliente.saveNow()) {
            std::cout << "OK (boveda '" << boveda << "' guardada y .w compactado)\n";
            return 0;
        }
        std::cerr << "Error: no se pudo guardar la boveda '" << boveda << "'\n";
        return 1;
    }

    std::cerr << "Comando desconocido: " << comando << "\n";
    imprimirAyuda();
    return 1;
}
