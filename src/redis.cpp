#include <algorithm>
#include <arpa/inet.h>
#include <atomic>
#include <cctype>
#include <charconv>
#include <chrono>
#include <csignal>
#include <cstring>
#include <fstream>
#include <iostream>
#include <netinet/in.h>
#include <sstream>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <sys/time.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include "klib/ipc/client.hpp"

namespace {

constexpr int MAX_ARGS = 1024;
constexpr std::size_t MAX_BULK = 1024 * 1024;
constexpr std::size_t MAX_LINEA = 8 * 1024;
constexpr std::size_t MAX_CLIENTES = 128;
constexpr int TIMEO_CLIENTE_SEG = 15;
constexpr uint32_t DEFAULT_SCAN_LIMIT = 100;
constexpr uint32_t MAX_SCAN_LIMIT = 1000;

std::atomic<bool> g_ejecutando{true};
std::atomic<int> g_server_fd{-1};
std::atomic<std::size_t> g_clientes_activos{0};

void manejarSenal(int) {
    g_ejecutando.store(false);
    const int fd = g_server_fd.exchange(-1);
    if (fd >= 0) {
        ::shutdown(fd, SHUT_RDWR);
        ::close(fd);
    }
}

bool comparacionConstante(std::string_view a, std::string_view b) noexcept {
    if (a.empty() || b.empty()) return false;
    volatile uint8_t diff = (a.size() == b.size()) ? 0 : 1;
    for (std::size_t i = 0; i < a.size(); ++i) {
        diff |= static_cast<uint8_t>(static_cast<unsigned char>(a[i]) ^
                                     static_cast<unsigned char>(b[i % b.size()]));
    }
    return diff == 0;
}

[[nodiscard]] bool parsearI64(std::string_view sv, int64_t& salida) noexcept {
    if (sv.empty()) return false;
    const auto [fin, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), salida);
    return ec == std::errc{} && fin == sv.data() + sv.size();
}

std::string_view recortar(std::string_view sv) noexcept {
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) sv.remove_prefix(1);
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) sv.remove_suffix(1);
    return sv;
}

std::string cargarToken(const std::string& token_file) {
    if (const char* env_tok = std::getenv("KLIB_REDIS_TOKEN"); env_tok && *env_tok) {
        return std::string(recortar(env_tok));
    }
    if (token_file.empty()) return {};
    std::ifstream ifs(token_file);
    if (!ifs.is_open()) return {};
    std::string linea;
    while (std::getline(ifs, linea)) {
        linea = std::string(recortar(linea));
        if (linea.empty() || linea[0] == '#') continue;
        if (linea.rfind("KLIB_REDIS_TOKEN=", 0) == 0) {
            return std::string(recortar(std::string_view(linea).substr(17)));
        }
        return linea;
    }
    return {};
}

std::string aMayusculas(std::string_view sv) {
    std::string out(sv);
    for (char& c : out) {
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    return out;
}

int64_t ahoraSegundos() {
    using namespace std::chrono;
    return duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
}

// ----------------------------------------------------------------------------
// Serializadores de respuestas RESP (REdis Serialization Protocol)
// ----------------------------------------------------------------------------
std::string respSimple(std::string_view msg) {
    return "+" + std::string(msg) + "\r\n";
}

std::string respError(std::string_view msg) {
    return "-ERR " + std::string(msg) + "\r\n";
}

std::string respInt(int64_t val) {
    return ":" + std::to_string(val) + "\r\n";
}

std::string respBulk(std::string_view data) {
    return "$" + std::to_string(data.size()) + "\r\n" + std::string(data) + "\r\n";
}

std::string respNull() {
    return "$-1\r\n";
}

std::string respArray(const std::vector<std::string>& items) {
    std::string out = "*" + std::to_string(items.size()) + "\r\n";
    for (const auto& item : items) {
        out += respBulk(item);
    }
    return out;
}

// ----------------------------------------------------------------------------
// Lector incremental de tramas RESP desde descriptor de socket TCP
// ----------------------------------------------------------------------------
class LectorRESP {
private:
    int fd_;
    std::string buf_;

    bool rellenar() {
        if (buf_.size() >= MAX_BULK + MAX_LINEA) return false;
        char tmp[4096];
        const std::size_t libre = std::min(sizeof(tmp), MAX_BULK + MAX_LINEA - buf_.size());
        const ssize_t n = ::recv(fd_, tmp, libre, 0);
        if (n <= 0) return false;
        buf_.append(tmp, static_cast<std::size_t>(n));
        return true;
    }

    bool leerLinea(std::string& linea) {
        while (true) {
            std::size_t pos = buf_.find("\r\n");
            if (pos != std::string::npos) {
                if (pos > MAX_LINEA) return false;
                linea = buf_.substr(0, pos);
                buf_.erase(0, pos + 2);
                return true;
            }
            if (buf_.size() > MAX_LINEA) return false;
            if (!rellenar()) return false;
        }
    }

    bool leerExacto(std::size_t n, std::string& salida) {
        if (n > MAX_BULK) return false;
        while (buf_.size() < n) {
            if (!rellenar()) return false;
        }
        salida = buf_.substr(0, n);
        buf_.erase(0, n);
        return true;
    }

public:
    explicit LectorRESP(int fd) : fd_(fd) {}

    bool siguienteComando(std::vector<std::string>& args) {
        args.clear();
        std::string linea;
        if (!leerLinea(linea)) return false;
        if (linea.empty()) return true;

        // Formato RESP Array (*N)
        if (linea[0] == '*') {
            int64_t count = 0;
            if (!parsearI64(std::string_view(linea).substr(1), count) || count <= 0 || count > MAX_ARGS) {
                return false;
            }
            args.reserve(static_cast<std::size_t>(count));

            for (int64_t i = 0; i < count; ++i) {
                std::string hdr;
                if (!leerLinea(hdr) || hdr.empty() || hdr[0] != '$') return false;
                int64_t len = 0;
                if (!parsearI64(std::string_view(hdr).substr(1), len) || len < -1 ||
                    len > static_cast<int64_t>(MAX_BULK)) {
                    return false;
                }
                if (len < 0) {
                    args.emplace_back();
                } else {
                    std::string dato;
                    std::string crlf;
                    if (!leerExacto(static_cast<std::size_t>(len), dato)) return false;
                    if (!leerExacto(2, crlf) || crlf != "\r\n") return false;
                    args.push_back(std::move(dato));
                }
            }
            return true;
        }

        // Soporte para comandos inline (ej. netcat / telnet: "PING\r\n")
        std::istringstream iss(linea);
        std::string token;
        while (iss >> token) {
            if (args.size() >= MAX_ARGS || token.size() > MAX_BULK) return false;
            args.push_back(std::move(token));
        }
        return true;
    }
};

constexpr std::string_view PREFIX_TTL = "__ttl__:";

bool estaExpiradaYLimpiar(klib::ipc::VorClient& cliente,
                          const std::string& tabla,
                          const std::string& clave) {
    std::string clave_ttl = std::string(PREFIX_TTL) + clave;
    klib::VorCelda celda_ttl;
    if (!cliente.get(tabla, clave_ttl, celda_ttl)) return false;

    if (const auto* exp_ts = std::get_if<int64_t>(&celda_ttl)) {
        if (ahoraSegundos() >= *exp_ts) {
            cliente.erase(tabla, clave);
            cliente.erase(tabla, clave_ttl);
            return true;
        }
    }
    return false;
}

std::string celdaAString(const klib::VorCelda& celda) {
    return std::visit([](const auto& v) -> std::string {
        using T = std::decay_t<decltype(v)>;
        if constexpr (std::is_same_v<T, std::string>) {
            return v;
        } else if constexpr (std::is_same_v<T, int64_t> || std::is_same_v<T, double>) {
            return std::to_string(v);
        } else if constexpr (std::is_same_v<T, bool>) {
            return v ? "1" : "0";
        } else if constexpr (std::is_same_v<T, std::vector<uint8_t>>) {
            return std::string(reinterpret_cast<const char*>(v.data()), v.size());
        } else {
            std::ostringstream oss;
            oss << v;
            return oss.str();
        }
    }, celda);
}

void atenderClienteRedis(int client_fd,
                         const std::string& socket_klibd,
                         const std::string& boveda,
                         std::string token) {
    struct ClienteGuard {
        ~ClienteGuard() { g_clientes_activos.fetch_sub(1, std::memory_order_relaxed); }
    } guard;

    timeval tv{TIMEO_CLIENTE_SEG, 0};
    ::setsockopt(client_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    ::setsockopt(client_fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    klib::ipc::VorClient cliente(boveda, socket_klibd);
    std::string tabla_actual = "db0";
    LectorRESP lector(client_fd);
    std::vector<std::string> args;
    bool autenticado = token.empty();

    auto enviar = [&](const std::string& resp) -> bool {
        std::size_t total = 0;
        while (total < resp.size()) {
            ssize_t n = ::send(client_fd, resp.data() + total, resp.size() - total, MSG_NOSIGNAL);
            if (n <= 0) return false;
            total += static_cast<std::size_t>(n);
        }
        return true;
    };

    while (g_ejecutando.load() && lector.siguienteComando(args)) {
        if (args.empty()) continue;
        std::string cmd = aMayusculas(args[0]);
        std::string respuesta;

        if (cmd == "QUIT") {
            enviar(respSimple("OK"));
            break;
        } else if (cmd == "AUTH") {
            if (token.empty()) {
                respuesta = respError("AUTH no configurado");
            } else if (args.size() >= 2 && comparacionConstante(args[1], token)) {
                autenticado = true;
                respuesta = respSimple("OK");
            } else {
                respuesta = "-WRONGPASS invalid password\r\n";
            }
        } else if (!autenticado) {
            respuesta = "-NOAUTH Authentication required.\r\n";
        } else if (cmd == "PING") {
            respuesta = (args.size() > 1) ? respBulk(args[1]) : respSimple("PONG");
        } else if (cmd == "ECHO" && args.size() >= 2) {
            respuesta = respBulk(args[1]);
        } else if (cmd == "SELECT" && args.size() >= 2) {
            int64_t db = 0;
            if (!parsearI64(args[1], db) || db < 0 || db > 63) {
                respuesta = respError("invalid DB index");
            } else {
                tabla_actual = "db" + std::to_string(db);
                respuesta = respSimple("OK");
            }
        } else if (cmd == "SET" && args.size() >= 3) {
            const std::string& clave = args[1];
            const std::string& valor = args[2];
            if (!klib::ipc::claveValida(clave) || clave.size() + PREFIX_TTL.size() > klib::ipc::MAX_CLAVE_NAME_LEN) {
                respuesta = respError("invalid key");
            } else {
                int64_t ttl_seg = 0;
                bool ttl_invalido = false;
                constexpr int64_t MAX_TTL = 365 * 24 * 3600;

                for (std::size_t i = 3; i + 1 < args.size(); i += 2) {
                    std::string opt = aMayusculas(args[i]);
                    int64_t entrada = 0;
                    if (!parsearI64(args[i + 1], entrada) || entrada <= 0 || entrada > MAX_TTL * 1000) {
                        ttl_invalido = true;
                        break;
                    }
                    if (opt == "EX") {
                        ttl_seg = entrada;
                    } else if (opt == "PX") {
                        ttl_seg = std::max<int64_t>(1, entrada / 1000);
                    }
                }

                if (ttl_invalido || ttl_seg > MAX_TTL) {
                    respuesta = respError("invalid TTL");
                } else if (cliente.put(tabla_actual, clave, valor)) {
                    std::string clave_ttl = std::string(PREFIX_TTL) + clave;
                    if (ttl_seg > 0) {
                        cliente.put(tabla_actual, clave_ttl, ahoraSegundos() + ttl_seg);
                    } else {
                        cliente.erase(tabla_actual, clave_ttl);
                    }
                    respuesta = respSimple("OK");
                } else {
                    respuesta = respError("fallo al escribir en klibd");
                }
            }
        } else if (cmd == "GET" && args.size() >= 2) {
            const std::string& clave = args[1];
            if (!klib::ipc::claveValida(clave)) {
                respuesta = respError("invalid key");
            } else {
                klib::VorCelda salida;
                if (estaExpiradaYLimpiar(cliente, tabla_actual, clave) ||
                    !cliente.get(tabla_actual, clave, salida)) {
                    respuesta = respNull();
                } else {
                    respuesta = respBulk(celdaAString(salida));
                }
            }
        } else if (cmd == "DEL" && args.size() >= 2) {
            bool clave_invalida = false;
            for (std::size_t i = 1; i < args.size(); ++i) {
                if (!klib::ipc::claveValida(args[i])) { clave_invalida = true; break; }
            }
            if (clave_invalida) {
                respuesta = respError("invalid key");
            } else {
                int64_t borradas = 0;
                for (std::size_t i = 1; i < args.size(); ++i) {
                    if (cliente.erase(tabla_actual, args[i])) {
                        borradas++;
                    }
                    cliente.erase(tabla_actual, std::string(PREFIX_TTL) + args[i]);
                }
                respuesta = respInt(borradas);
            }
        } else if (cmd == "EXISTS" && args.size() >= 2) {
            bool clave_invalida = false;
            for (std::size_t i = 1; i < args.size(); ++i) {
                if (!klib::ipc::claveValida(args[i])) { clave_invalida = true; break; }
            }
            if (clave_invalida) {
                respuesta = respError("invalid key");
            } else {
                int64_t existen = 0;
                klib::VorCelda salida;
                for (std::size_t i = 1; i < args.size(); ++i) {
                    if (!estaExpiradaYLimpiar(cliente, tabla_actual, args[i]) &&
                        cliente.get(tabla_actual, args[i], salida)) {
                        existen++;
                    }
                }
                respuesta = respInt(existen);
            }
        } else if (cmd == "EXPIRE" && args.size() >= 3) {
            const std::string& clave = args[1];
            int64_t segs = 0;
            if (!klib::ipc::claveValida(clave) || !parsearI64(args[2], segs) ||
                segs <= 0 || segs > 365 * 24 * 3600) {
                respuesta = respError("invalid key or TTL");
            } else {
                klib::VorCelda salida;
                if (cliente.get(tabla_actual, clave, salida)) {
                    cliente.put(tabla_actual, std::string(PREFIX_TTL) + clave, ahoraSegundos() + segs);
                    respuesta = respInt(1);
                } else {
                    respuesta = respInt(0);
                }
            }
        } else if (cmd == "KEYS") {
            std::string patron = (args.size() >= 2) ? args[1] : "*";
            std::string prefijo = patron;
            if (!prefijo.empty() && prefijo.back() == '*') {
                prefijo.pop_back();
            }
            if (!klib::ipc::textoClaveValido(prefijo, true)) {
                respuesta = respError("invalid pattern");
            } else {
                auto lista = cliente.scanPrefix(tabla_actual, prefijo, MAX_SCAN_LIMIT);
                std::vector<std::string> claves;
                claves.reserve(lista.size());
                for (const auto& item : lista) {
                    if (item.clave.starts_with(PREFIX_TTL)) continue;
                    if (!estaExpiradaYLimpiar(cliente, tabla_actual, item.clave)) {
                        claves.push_back(item.clave);
                    }
                }
                respuesta = respArray(claves);
            }
        } else if (cmd == "DBSIZE") {
            auto lista = cliente.scanPrefix(tabla_actual, "", MAX_SCAN_LIMIT);
            int64_t count = 0;
            for (const auto& item : lista) {
                if (!item.clave.starts_with(PREFIX_TTL)) count++;
            }
            respuesta = respInt(count);
        } else if (cmd == "SAVE" || cmd == "BGSAVE") {
            respuesta = cliente.saveNow() ? respSimple("OK") : respError("no se pudo guardar");
        } else if (cmd == "INFO") {
            klib::ipc::TelemetriaRemota tm{};
            std::ostringstream info;
            info << "# Server\r\n"
                 << "redis_version:7.0.0-klib-bridge\r\n";
            if (cliente.telemetria(tm)) {
                info << "klibd_bovedas_activas:" << tm.bovedas_activas << "\r\n"
                     << "klibd_pagina_bytes:" << tm.tamano_pagina_bytes << "\r\n"
                     << "klibd_bloques_mlock:" << tm.bloques_anclados_mlock << "\r\n";
            }
            respuesta = respBulk(info.str());
        } else if (cmd == "COMMAND" || cmd == "CLIENT") {
            respuesta = respSimple("OK");
        } else {
            respuesta = respError("comando no soportado en klib-redis: '" + cmd + "'");
        }

        if (!enviar(respuesta)) break;
    }

    ::close(client_fd);
}

} // namespace

int main(int argc, char* argv[]) {
    std::string host = "127.0.0.1";
    int port = 6379;
    std::string socket_klibd = "/run/klibd/vortex.sock";
    std::string boveda = "redis";
    std::string token_file;

    for (int i = 1; i < argc; ++i) {
        std::string_view arg = argv[i];
        if (arg == "--port" && i + 1 < argc) {
            const std::string_view sv(argv[++i]);
            const auto [fin, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), port);
            if (ec != std::errc{} || fin != sv.data() + sv.size() || port < 1 || port > 65535) {
                std::cerr << "[klib-redis] --port inválido: " << sv << "\n";
                return 1;
            }
        } else if (arg == "--host" && i + 1 < argc) {
            host = argv[++i];
        } else if (arg == "--socket" && i + 1 < argc) {
            socket_klibd = argv[++i];
        } else if (arg == "--vault" && i + 1 < argc) {
            boveda = argv[++i];
        } else if (arg == "--token-file" && i + 1 < argc) {
            token_file = argv[++i];
        }
    }

    std::string token = cargarToken(token_file);
    if (!token.empty() && token.size() < 32) {
        std::cerr << "[klib-redis] Token de AUTH demasiado corto (<32 chars)\n";
        return 1;
    }
    if (!token_file.empty() && token.empty()) {
        std::cerr << "[klib-redis] No se pudo leer token en " << token_file << "\n";
        return 1;
    }

    std::signal(SIGINT, manejarSenal);
    std::signal(SIGTERM, manejarSenal);
    std::signal(SIGPIPE, SIG_IGN);

    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        std::cerr << "[klib-redis] Error creando socket TCP\n";
        return 1;
    }
    g_server_fd.store(fd);

    int opt = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<uint16_t>(port));
    if (::inet_pton(AF_INET, host.c_str(), &addr.sin_addr) <= 0) {
        std::cerr << "[klib-redis] IP invalida: " << host << "\n";
        return 1;
    }

    if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        std::cerr << "[klib-redis] Error en bind " << host << ":" << port << "\n";
        return 1;
    }

    if (::listen(fd, 64) < 0) {
        std::cerr << "[klib-redis] Error en listen\n";
        return 1;
    }

    std::cout << "[klib-redis] Puente RESP activo en " << host << ":" << port
              << " -> klibd (" << socket_klibd << ", boveda='" << boveda << "'"
              << (token.empty() ? ", sin AUTH" : ", AUTH activo") << ")\n";

    while (g_ejecutando.load()) {
        sockaddr_in client_addr{};
        socklen_t client_len = sizeof(client_addr);
        const int cfd = ::accept(fd, reinterpret_cast<sockaddr*>(&client_addr), &client_len);
        if (cfd < 0) {
            if (!g_ejecutando.load()) break;
            continue;
        }
        if (g_clientes_activos.load(std::memory_order_relaxed) >= MAX_CLIENTES) {
            const std::string err = respError("too many connections");
            ::send(cfd, err.data(), err.size(), MSG_NOSIGNAL);
            ::close(cfd);
            continue;
        }
        g_clientes_activos.fetch_add(1, std::memory_order_relaxed);
        std::thread(atenderClienteRedis, cfd, socket_klibd, boveda, token).detach();
    }

    std::cout << "[klib-redis] Puente detenido limpiamente.\n";
    return 0;
}
