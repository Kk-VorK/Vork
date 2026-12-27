#ifndef _WIN32

#include "runner.hpp"
#include "test_process.hpp"
#include "test_temp.hpp"

#include "klib/ipc/client.hpp"
#include "klib/ipc/protocol.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#ifndef KLIB_BIN_KLIBD
#define KLIB_BIN_KLIBD "klibd"
#endif
#ifndef KLIB_BIN_KHTTP
#define KLIB_BIN_KHTTP "klib-http"
#endif
#ifndef KLIB_BIN_KREDIS
#define KLIB_BIN_KREDIS "klib-redis"
#endif

using namespace klib;
using namespace klib::ipc;
using klib::tests::Proceso;
using klib::tests::TempDir;

namespace {

struct EntornoSec {
    TempDir tmp;
    std::filesystem::path socket;
    std::filesystem::path datos;
    Proceso daemon;

    explicit EntornoSec(const char* sufijo)
        : tmp(sufijo), socket(tmp("vortex.sock")), datos(tmp("datos")) {}

    Proceso arrancarDemonio(const std::vector<std::string>& extra = {}) {
        std::vector<std::string> args{KLIB_BIN_KLIBD,
                                      "--socket", socket.string(),
                                      "--data-dir", datos.string(),
                                      "--save-interval", "60"};
        args.insert(args.end(), extra.begin(), extra.end());
        auto p = Proceso::lanzar(args, {}, tmp("klibd.log").string());
        if (!klib::tests::esperarSocket(socket, 4000)) p.detener();
        return p;
    }
};

struct RespuestaHttp {
    int estado{-1};
    std::string cabeceras;
    std::string cuerpo;
};

RespuestaHttp peticionHttp(uint16_t puerto,
                           std::string_view metodo,
                           std::string_view ruta,
                           const std::vector<std::string>& cabeceras_extra = {},
                           std::string_view cuerpo = {}) {
    RespuestaHttp res;
    const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return res;

    timeval tv{3, 0};
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(puerto);
    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::close(fd);
        return res;
    }

    std::string req = std::string(metodo) + " " + std::string(ruta) + " HTTP/1.1\r\n"
                      + "Host: 127.0.0.1:" + std::to_string(puerto) + "\r\n"
                      + "Connection: close\r\n";
    for (const auto& h : cabeceras_extra) req += h + "\r\n";
    if (!cuerpo.empty()) {
        req += "Content-Type: application/json\r\n";
        req += "Content-Length: " + std::to_string(cuerpo.size()) + "\r\n";
    }
    req += "\r\n";
    req.append(cuerpo);

    std::size_t enviado = 0;
    while (enviado < req.size()) {
        const ssize_t n = ::send(fd, req.data() + enviado, req.size() - enviado, MSG_NOSIGNAL);
        if (n <= 0) { ::close(fd); return res; }
        enviado += static_cast<std::size_t>(n);
    }

    std::string crudo;
    char buf[4096];
    for (;;) {
        const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n > 0) crudo.append(buf, static_cast<std::size_t>(n));
        else if (n == 0 || (n < 0 && errno != EINTR)) break;
    }
    ::close(fd);

    const std::size_t inicio = crudo.find("HTTP/1.1 ");
    if (inicio != std::string::npos) res.estado = std::atoi(crudo.c_str() + inicio + 9);
    const std::size_t sep = crudo.find("\r\n\r\n");
    if (sep != std::string::npos) {
        res.cabeceras = crudo.substr(0, sep);
        res.cuerpo = crudo.substr(sep + 4);
    }
    return res;
}

// Cliente TCP genérico para RESP2 y tramas IPC crudas
struct SocketCrudo {
    int fd{-1};

    SocketCrudo() = default;
    ~SocketCrudo() { if (fd >= 0) ::close(fd); }
    SocketCrudo(const SocketCrudo&) = delete;
    SocketCrudo& operator=(const SocketCrudo&) = delete;
    SocketCrudo(SocketCrudo&& otra) noexcept : fd(otra.fd) { otra.fd = -1; }
    SocketCrudo& operator=(SocketCrudo&& otra) noexcept {
        if (this != &otra) {
            if (fd >= 0) ::close(fd);
            fd = otra.fd;
            otra.fd = -1;
        }
        return *this;
    }

    bool conectarTcp(uint16_t puerto) {
        fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd < 0) return false;
        timeval tv{3, 0};
        ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = htons(puerto);
        return ::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0;
    }

    bool conectarIpc(const std::filesystem::path& ruta) {
        fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd < 0) return false;
        timeval tv{3, 0};
        ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        const std::string s = ruta.string();
        if (s.size() >= sizeof(addr.sun_path)) return false;
        std::strncpy(addr.sun_path, s.c_str(), sizeof(addr.sun_path) - 1);
        return ::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0;
    }

    bool enviar(std::string_view datos) const {
        std::size_t total = 0;
        while (total < datos.size()) {
            const ssize_t n = ::send(fd, datos.data() + total, datos.size() - total, MSG_NOSIGNAL);
            if (n <= 0) return false;
            total += static_cast<std::size_t>(n);
        }
        return true;
    }

    std::string recibir(std::size_t max_bytes = 64 * 1024) const {
        std::string out;
        char buf[4096];
        while (out.size() < max_bytes) {
            const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
            if (n <= 0) break;
            out.append(buf, static_cast<std::size_t>(n));
            if (out.front() == '+' || out.front() == '-' || out.front() == ':') {
                if (out.find("\r\n") != std::string::npos) break;
            } else if (out.front() == '$') {
                const auto eol = out.find("\r\n");
                if (eol != std::string::npos) {
                    const long long len = std::strtoll(out.c_str() + 1, nullptr, 10);
                    if (len < 0 || out.size() >= eol + 2 + static_cast<std::size_t>(len) + 2) break;
                }
            }
        }
        return out;
    }

    std::string recibirMarcoIpc() const {
        std::string out(HEADER_SIZE, '\0');
        std::size_t leidos = 0;
        while (leidos < HEADER_SIZE) {
            const ssize_t n = ::recv(fd, out.data() + leidos, HEADER_SIZE - leidos, 0);
            if (n <= 0) return {};
            leidos += static_cast<std::size_t>(n);
        }
        uint32_t len = 0;
        std::memcpy(&len, out.data() + 8, sizeof(len));
        while (out.size() < HEADER_SIZE + len) {
            char buf[4096];
            const std::size_t resto = HEADER_SIZE + len - out.size();
            const ssize_t n = ::recv(fd, buf, std::min(sizeof(buf), resto), 0);
            if (n <= 0) break;
            out.append(buf, static_cast<std::size_t>(n));
        }
        return out;
    }
};

std::vector<uint8_t> marcoIpc(OpCode op, const std::vector<uint8_t>& payload) {
    CabeceraKIPC cab{};
    cab.opcode = op;
    cab.payload_len = static_cast<uint32_t>(payload.size());
    cab.secuencia_id = 99;
    const auto hdr = cab.serializar();
    std::vector<uint8_t> out(hdr.begin(), hdr.end());
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
}

std::vector<uint8_t> payloadPut(std::string_view boveda, std::string_view tabla,
                                std::string_view clave, std::string_view valor) {
    BufferWriter w;
    w.writeString(boveda);
    w.writeString(tabla);
    w.writeString(clave);
    w.writeCelda(std::string(valor));
    return std::move(w).extraer();
}

std::string bearer(std::string_view token) {
    return "Authorization: Bearer " + std::string(token);
}

} // namespace

KLIB_TEST("security/acl_uid_rw_ro_y_nombres_limpios") {
    EntornoSec ent("sec_acl");
    ent.daemon = ent.arrancarDemonio();
    REQUIRE(ent.daemon.pid > 0);

    // Semilla previa a la ACL: dos bóvedas con contenido
    {
        VorClient client("permitida", ent.socket.string());
        REQUIRE(client.put("t", "k", std::string("v")));
        REQUIRE(client.saveNow());
    }
    {
        VorClient client("sololectura", ent.socket.string());
        REQUIRE(client.put("t", "k", std::string("semilla")));
        REQUIRE(client.saveNow());
    }
    ent.daemon.detener();

    // Los archivos .k/.w no llevan prefijo de UID
    CHECK(std::filesystem::exists(ent.datos / "permitida.k"));
    CHECK(std::filesystem::exists(ent.datos / "sololectura.k"));
    CHECK(std::filesystem::exists(ent.datos / "permitida.w"));
    CHECK(std::filesystem::exists(ent.datos / "sololectura.w"));

    const std::string uid = std::to_string(::getuid());
    {
        std::ofstream acl(ent.tmp("acl.txt"));
        acl << "# reglas de prueba\n"
            << uid << " = permitida:rw, sololectura:ro\n";
    }
    ent.daemon = ent.arrancarDemonio({"--acl-file", ent.tmp("acl.txt").string()});
    REQUIRE(ent.daemon.pid > 0);

    // rw: lectura, escritura y volcado
    {
        VorClient client("permitida", ent.socket.string());
        VorCelda celda;
        REQUIRE(client.get("t", "k", celda));
        CHECK(std::get<std::string>(celda) == "v");
        CHECK(client.put("t", "k2", std::string("nuevo")));
        CHECK(client.saveNow());
    }
    // ro: lectura permitida, todas las escrituras denegadas
    {
        VorClient client("sololectura", ent.socket.string());
        VorCelda celda;
        REQUIRE(client.get("t", "k", celda));
        CHECK(std::get<std::string>(celda) == "semilla");
        CHECK(!client.put("t", "k", std::string("modificada")));
        CHECK(!client.erase("t", "k"));
        CHECK(!client.createTable("otra"));
        CHECK(!client.dropTable("t"));
        CHECK(!client.saveNow());
    }
    // bóveda no listada: acceso denegado incluso para lectura
    {
        VorClient client("denegada", ent.socket.string());
        CHECK(!client.createTable("t"));
        CHECK(!client.put("t", "k", std::string("x")));
        VorCelda celda;
        CHECK(!client.get("t", "k", celda));
    }
    ent.daemon.detener();
}

KLIB_TEST("security/http_panel_login_y_cabeceras") {
    EntornoSec ent("sec_http_panel");
    ent.daemon = ent.arrancarDemonio();
    REQUIRE(ent.daemon.pid > 0);

    const std::string token(40, 's');
    const uint16_t puerto = klib::tests::puertoLibre();
    REQUIRE(puerto != 0);
    auto http = Proceso::lanzar({KLIB_BIN_KHTTP,
                                 "--host", "127.0.0.1",
                                 "--port", std::to_string(puerto),
                                 "--socket", ent.socket.string()},
                                {"KLIB_HTTP_TOKEN=" + token}, ent.tmp("klib-http.log").string());
    REQUIRE(klib::tests::esperarPuerto(puerto, 4000));

    // Sin autenticar: solo shell de login, sin endpoints, versión ni ruta del token
    auto res = peticionHttp(puerto, "GET", "/");
    CHECK(res.estado == 200);
    CHECK(res.cuerpo.find("login-form") != std::string::npos);
    CHECK(res.cuerpo.find("/v1/kv") == std::string::npos);
    CHECK(res.cuerpo.find("/etc/klibd/http.token") == std::string::npos);
    CHECK(res.cuerpo.find("v2.4.0") == std::string::npos);
    CHECK(res.cuerpo.find("localStorage") == std::string::npos);

    res = peticionHttp(puerto, "GET", "/ui");
    CHECK(res.estado == 200);
    CHECK(res.cuerpo.find("login-form") != std::string::npos);
    res = peticionHttp(puerto, "GET", "/ui/app.js");
    CHECK(res.estado == 401);

    // Cabeceras de seguridad presentes en todas las respuestas
    CHECK(res.cabeceras.find("Content-Security-Policy: default-src 'self'; script-src 'self'") != std::string::npos);
    CHECK(res.cabeceras.find("frame-ancestors 'none'") != std::string::npos);
    CHECK(res.cabeceras.find("X-Frame-Options: DENY") != std::string::npos);
    CHECK(res.cabeceras.find("Cache-Control: no-store") != std::string::npos);
    CHECK(res.cabeceras.find("X-Content-Type-Options: nosniff") != std::string::npos);
    CHECK(res.cabeceras.find("Referrer-Policy: no-referrer") != std::string::npos);
    CHECK(res.cabeceras.find("klib-http/2.4.0") == std::string::npos);

    // Login: token incorrecto y correcto
    CHECK(peticionHttp(puerto, "POST", "/ui/login", {bearer("incorrecto")}).estado == 401);
    res = peticionHttp(puerto, "POST", "/ui/login", {bearer(token)});
    CHECK(res.estado == 200);
    const std::size_t cpos = res.cabeceras.find("Set-Cookie: klib_session=");
    REQUIRE(cpos != std::string::npos);
    CHECK(res.cabeceras.find("HttpOnly", cpos) != std::string::npos);
    CHECK(res.cabeceras.find("SameSite=Strict", cpos) != std::string::npos);
    const std::size_t fin = res.cabeceras.find(';', cpos);
    REQUIRE(fin != std::string::npos);
    const std::string cookie = "Cookie: " + res.cabeceras.substr(cpos + 12, fin - (cpos + 12));

    // Panel y JS completos solo con sesión válida; sessionStorage, sin inline handlers
    res = peticionHttp(puerto, "GET", "/", {cookie});
    CHECK(res.estado == 200);
    CHECK(res.cuerpo.find("/ui/app.js") != std::string::npos);
    CHECK(res.cuerpo.find("onclick=") == std::string::npos);
    res = peticionHttp(puerto, "GET", "/ui/app.js", {cookie});
    CHECK(res.estado == 200);
    CHECK(res.cuerpo.find("sessionStorage") != std::string::npos);
    CHECK(res.cuerpo.find("localStorage") == std::string::npos);
    CHECK(peticionHttp(puerto, "GET", "/v1/health", {cookie}).estado == 200);

    // Logout invalida la sesión
    CHECK(peticionHttp(puerto, "POST", "/ui/logout", {cookie}).estado == 200);
    res = peticionHttp(puerto, "GET", "/", {cookie});
    CHECK(res.estado == 200);
    CHECK(res.cuerpo.find("login-form") != std::string::npos);
    CHECK(peticionHttp(puerto, "GET", "/v1/health", {cookie}).estado == 401);

    http.detener();
    ent.daemon.detener();
}

KLIB_TEST("security/http_limit_parser_y_validacion") {
    EntornoSec ent("sec_http_limits");
    ent.daemon = ent.arrancarDemonio();
    REQUIRE(ent.daemon.pid > 0);

    {
        VorClient client("default", ent.socket.string());
        REQUIRE(client.createTable("datos"));
        for (int i = 0; i < 150; ++i) {
            REQUIRE(client.put("datos", "k_" + std::to_string(i), std::string("v")));
        }
    }

    const std::string token(40, 'l');
    const uint16_t puerto = klib::tests::puertoLibre();
    REQUIRE(puerto != 0);
    auto http = Proceso::lanzar({KLIB_BIN_KHTTP,
                                 "--host", "127.0.0.1",
                                 "--port", std::to_string(puerto),
                                 "--socket", ent.socket.string()},
                                {"KLIB_HTTP_TOKEN=" + token}, ent.tmp("klib-http.log").string());
    REQUIRE(klib::tests::esperarPuerto(puerto, 4000));

    // Limite por defecto y clamp
    auto res = peticionHttp(puerto, "GET", "/v1/kv/datos", {bearer(token)});
    CHECK(res.estado == 200);
    CHECK(res.cuerpo.find("\"count\":100") != std::string::npos);
    res = peticionHttp(puerto, "GET", "/v1/kv/datos?limit=99999", {bearer(token)});
    CHECK(res.estado == 200);
    CHECK(res.cuerpo.find("\"count\":150") != std::string::npos);
    CHECK(peticionHttp(puerto, "GET", "/v1/kv/datos?limit=abc", {bearer(token)}).estado == 400);

    // Nombres de tabla y clave validados
    CHECK(peticionHttp(puerto, "POST", "/v1/tables/tabla%20mala", {bearer(token)}).estado == 400);
    CHECK(peticionHttp(puerto, "PUT", "/v1/kv/datos/clave%00nula", {bearer(token)},
                       R"({"type":"string","value":"x"})").estado == 400);
    CHECK(peticionHttp(puerto, "PUT", "/v1/kv/tabla%20mala/clave", {bearer(token)},
                       R"({"type":"string","value":"x"})").estado == 400);

    // Content-Length abusivo y cabeceras sobredimensionadas
    SocketCrudo s;
    REQUIRE(s.conectarTcp(puerto));
    REQUIRE(s.enviar("GET /v1/health HTTP/1.1\r\nHost: x\r\nAuthorization: Bearer " + token +
                     "\r\nContent-Length: 999999999\r\n\r\n"));
    CHECK(s.recibir().find("400 Bad Request") != std::string::npos);

    // Parser JSON: "type" dentro del valor no secuestra el tipo
    res = peticionHttp(puerto, "PUT", "/v1/kv/datos/json_anidado", {bearer(token)},
                       R"({"type":"string","value":"{\"type\":\"i64\"}"})");
    CHECK(res.estado == 200);
    CHECK(res.cuerpo.find("\"type\":\"string\"") != std::string::npos);

    http.detener();
    ent.daemon.detener();
}

KLIB_TEST("security/redis_parser_limits_y_auth") {
    EntornoSec ent("sec_redis");
    ent.daemon = ent.arrancarDemonio();
    REQUIRE(ent.daemon.pid > 0);

    const std::string token(40, 'r');
    const uint16_t puerto = klib::tests::puertoLibre();
    REQUIRE(puerto != 0);
    auto redis = Proceso::lanzar({KLIB_BIN_KREDIS,
                                  "--host", "127.0.0.1",
                                  "--port", std::to_string(puerto),
                                  "--socket", ent.socket.string(),
                                  "--vault", "redis_seg"},
                                 {"KLIB_REDIS_TOKEN=" + token}, ent.tmp("klib-redis.log").string());
    REQUIRE(klib::tests::esperarPuerto(puerto, 4000));

    auto comando = [&](std::string_view payload) {
        SocketCrudo s;
        if (!s.conectarTcp(puerto)) return std::string{};
        s.enviar(payload);
        return s.recibir();
    };
    auto marco = [](std::initializer_list<std::string_view> args) {
        std::string out = "*" + std::to_string(args.size()) + "\r\n";
        for (auto a : args) out += "$" + std::to_string(a.size()) + "\r\n" + std::string(a) + "\r\n";
        return out;
    };

    // Sin AUTH: NOAUTH; WRONGPASS; AUTH correcto
    CHECK(comando(marco({"PING"})).starts_with("-NOAUTH"));
    CHECK(comando(marco({"AUTH", "mala"})).starts_with("-WRONGPASS"));
    CHECK(comando(marco({"AUTH", token})).starts_with("+OK"));

    auto autenticado = [&](std::string_view payload) {
        SocketCrudo s;
        if (!s.conectarTcp(puerto)) return std::string{};
        s.enviar(marco({"AUTH", token}));
        s.recibir();
        s.enviar(payload);
        return s.recibir();
    };

    CHECK(autenticado(marco({"PING"})).starts_with("+PONG"));
    CHECK(autenticado("*2000000000\r\n").empty()); // no tumba el demonio
    CHECK(comando(marco({"AUTH", token})).starts_with("+OK")); // sigue vivo
    CHECK(autenticado(marco({"SET", "k", "v", "EX", "abc"})).starts_with("-ERR invalid TTL"));
    CHECK(autenticado(marco({"SET", "k", "v"})).starts_with("+OK"));
    CHECK(autenticado(marco({"GET", "k"})).find("v") != std::string::npos);
    CHECK(autenticado(marco({"SELECT", "db99"})).starts_with("-ERR invalid DB index"));
    CHECK(autenticado(marco({"SET", std::string(300, 'a'), "v"})).starts_with("-ERR invalid key"));
    CHECK(autenticado("*1\r\n$99999999\r\n").empty());
    CHECK(comando(marco({"AUTH", token})).starts_with("+OK"));

    redis.detener();
    ent.daemon.detener();
}

KLIB_TEST("security/ipc_validacion_y_apagado_con_clientes") {
    EntornoSec ent("sec_ipc");
    ent.daemon = ent.arrancarDemonio();
    REQUIRE(ent.daemon.pid > 0);

    auto enviarMarco = [&](const std::vector<uint8_t>& marco) {
        SocketCrudo s;
        if (!s.conectarIpc(ent.socket)) return std::string{};
        s.enviar(std::string_view(reinterpret_cast<const char*>(marco.data()), marco.size()));
        return s.recibirMarcoIpc();
    };

    // PUT con nombre de tabla traversal y clave demasiado larga -> ERR_INVALID (0x82)
    auto r = enviarMarco(marcoIpc(OpCode::PUT, payloadPut("v", "tabla/../x", "k", "v")));
    REQUIRE(r.size() >= HEADER_SIZE);
    CHECK(static_cast<uint8_t>(r[5]) == static_cast<uint8_t>(OpCode::ERR_INVALID));
    r = enviarMarco(marcoIpc(OpCode::PUT, payloadPut("v", "t", std::string(300, 'a'), "v")));
    REQUIRE(r.size() >= HEADER_SIZE);
    CHECK(static_cast<uint8_t>(r[5]) == static_cast<uint8_t>(OpCode::ERR_INVALID));

    // Cabecera con magic inválido -> ERR_INVALID
    std::vector<uint8_t> basura(HEADER_SIZE, 0xAA);
    r = enviarMarco(basura);
    REQUIRE(r.size() >= HEADER_SIZE);
    CHECK(static_cast<uint8_t>(r[5]) == static_cast<uint8_t>(OpCode::ERR_INVALID));

    // Clientes idle al apagar: shutdown()+join() debe evitar bloqueo/use-after-free
    std::vector<SocketCrudo> idle;
    for (int i = 0; i < 4; ++i) {
        SocketCrudo s;
        REQUIRE(s.conectarIpc(ent.socket));
        idle.push_back(std::move(s));
    }
    CHECK(ent.daemon.detener(3000));
    CHECK(!std::filesystem::exists(ent.socket));
}

#endif // !_WIN32
