#ifndef _WIN32

#include "runner.hpp"
#include "test_process.hpp"
#include "test_temp.hpp"

#include "klib/ipc/client.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include <unistd.h>

#ifndef KLIB_BIN_KLIBD
#define KLIB_BIN_KLIBD "klibd"
#endif
#ifndef KLIB_BIN_KCLI
#define KLIB_BIN_KCLI "k-cli"
#endif
#ifndef KLIB_BIN_KHTTP
#define KLIB_BIN_KHTTP "klib-http"
#endif

using namespace klib;
using namespace klib::ipc;
using klib::tests::Proceso;
using klib::tests::TempDir;

namespace {

struct EntornoIntegracion {
    TempDir tmp;
    std::filesystem::path socket;
    std::filesystem::path datos;
    Proceso daemon;

    explicit EntornoIntegracion(const char* sufijo)
        : tmp(sufijo),
          socket(tmp("vortex.sock")),
          datos(tmp("datos")) {}

    Proceso arrancarDemonio() {
        auto p = Proceso::lanzar({KLIB_BIN_KLIBD,
                                  "--socket", socket.string(),
                                  "--data-dir", datos.string(),
                                  "--save-interval", "1"},
                                 {}, tmp("klibd.log").string());
        if (!klib::tests::esperarSocket(socket, 4000)) {
            p.detener();
        }
        return p;
    }
};

struct RespuestaHttp {
    int estado{-1};
    std::string cuerpo;
};

RespuestaHttp peticionHttp(uint16_t puerto,
                           std::string_view metodo,
                           std::string_view ruta,
                           std::string_view token = {},
                           std::string_view cuerpo = {}) {
    RespuestaHttp res;
    int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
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
    if (!token.empty()) {
        req += "Authorization: Bearer " + std::string(token) + "\r\n";
    }
    if (!cuerpo.empty()) {
        req += "Content-Type: application/json\r\n";
        req += "Content-Length: " + std::to_string(cuerpo.size()) + "\r\n";
    }
    req += "\r\n";
    req.append(cuerpo);

    std::size_t enviado = 0;
    while (enviado < req.size()) {
        ssize_t n = ::send(fd, req.data() + enviado, req.size() - enviado, MSG_NOSIGNAL);
        if (n <= 0) {
            ::close(fd);
            return res;
        }
        enviado += static_cast<std::size_t>(n);
    }

    std::string crudo;
    char buf[4096];
    for (;;) {
        ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n > 0) {
            crudo.append(buf, static_cast<std::size_t>(n));
        } else if (n == 0 || (n < 0 && errno != EINTR)) {
            break;
        }
    }
    ::close(fd);

    const std::size_t inicio = crudo.find("HTTP/1.1 ");
    if (inicio != std::string::npos) {
        res.estado = std::atoi(crudo.c_str() + inicio + 9);
    }
    const std::size_t sep = crudo.find("\r\n\r\n");
    if (sep != std::string::npos) {
        res.cuerpo = crudo.substr(sep + 4);
    }
    return res;
}

} // namespace

KLIB_TEST("ipc/vorclient_crud_reconexion_y_persistencia") {
    EntornoIntegracion ent("ipc_vorclient");
    ent.daemon = ent.arrancarDemonio();
    REQUIRE(ent.daemon.pid > 0);

    VorClient cliente("prueba_ipc", ent.socket.string());
    REQUIRE(cliente.ping());

    TelemetriaRemota tm{};
    REQUIRE(cliente.telemetria(tm));
    CHECK(tm.tamano_pagina_bytes > 0);
    CHECK(tm.bovedas_activas == 0); // PING/TELEMETRIA no abren bóveda

    REQUIRE(cliente.createTable("tabla_a"));
    CHECK(cliente.hasTable("tabla_a"));
    REQUIRE(cliente.telemetria(tm));
    CHECK(tm.bovedas_activas >= 1);
    REQUIRE(cliente.put("tabla_a", "saludo", std::string("hola klib")));
    REQUIRE(cliente.put("tabla_a", "entero", int64_t{42}));
    REQUIRE(cliente.put("tabla_a", "real", 3.5));
    REQUIRE(cliente.put("tabla_a", "flag", true));
    CHECK(cliente.contains("saludo", "tabla_a"));
    CHECK(cliente.size("tabla_a") == 4);
    CHECK(cliente.keys("tabla_a").size() == 4);
    CHECK(cliente.totalRecords() == 4);

    VorCelda celda;
    REQUIRE(cliente.get("tabla_a", "saludo", celda));
    CHECK(std::holds_alternative<std::string>(celda));
    CHECK(std::get<std::string>(celda) == "hola klib");
    REQUIRE(cliente.get("tabla_a", "entero", celda));
    CHECK(std::get<int64_t>(celda) == 42);
    REQUIRE(cliente.get("tabla_a", "real", celda));
    CHECK(std::get<double>(celda) == 3.5);
    REQUIRE(cliente.get("tabla_a", "flag", celda));
    CHECK(std::get<bool>(celda) == true);

    auto filas = cliente.scanPrefix("tabla_a", "sa", 0);
    REQUIRE(filas.size() == 1);
    CHECK(filas[0].clave == "saludo");

    REQUIRE(cliente.erase("tabla_a", "flag"));
    CHECK(!cliente.get("tabla_a", "flag", celda));
    CHECK(cliente.size("tabla_a") == 3);

    REQUIRE(cliente.saveNow());
    const auto ruta_k = ent.datos / "prueba_ipc.k";
    const auto ruta_w = ent.datos / "prueba_ipc.w";
    CHECK(std::filesystem::exists(ruta_k));
    CHECK(std::filesystem::exists(ruta_w));
    CHECK(std::filesystem::file_size(ruta_w) == 8); // solo la cabecera VORWAL01 tras compactar

    // Apagado limpio y reinicio sobre el mismo socket y directorio de datos
    ent.daemon.detener();
    CHECK(!std::filesystem::exists(ent.socket));
    ent.daemon = ent.arrancarDemonio();
    REQUIRE(ent.daemon.pid > 0);

    // Mismo VorClient: el socket cerrado fuerza la reconexión automática
    REQUIRE(cliente.ping());
    REQUIRE(cliente.get("tabla_a", "saludo", celda));
    CHECK(std::get<std::string>(celda) == "hola klib");
    REQUIRE(cliente.get("tabla_a", "entero", celda));
    CHECK(std::get<int64_t>(celda) == 42);
    CHECK(!cliente.contains("flag", "tabla_a"));
    CHECK(cliente.hasTable("tabla_a"));
    CHECK(cliente.size("tabla_a") == 3);

    ent.daemon.detener();
}

KLIB_TEST("ipc/k_cli_comandos") {
    EntornoIntegracion ent("ipc_cli");
    ent.daemon = ent.arrancarDemonio();
    REQUIRE(ent.daemon.pid > 0);

    const std::string bin = KLIB_BIN_KCLI;
    const std::vector<std::string> env = {"KLIB_SOCKET=" + ent.socket.string(),
                                          "KLIB_VAULT="};

    auto res = Proceso::ejecutar({bin, "ping"}, env);
    CHECK(res.codigo == 0);
    CHECK(res.texto.find("PONG_KLIBD_V2") != std::string::npos);

    res = Proceso::ejecutar({bin, "put", "clave_cli", "valor_cli", "--table", "cli_tabla"}, env);
    CHECK(res.codigo == 0);
    CHECK(res.texto.find("OK") != std::string::npos);

    res = Proceso::ejecutar({bin, "put", "clave_cli_2", "99", "--type", "int",
                             "--table", "cli_tabla"}, env);
    CHECK(res.codigo == 0);

    res = Proceso::ejecutar({bin, "get", "clave_cli", "--table", "cli_tabla"}, env);
    CHECK(res.codigo == 0);
    CHECK(res.texto.find("valor_cli") != std::string::npos);

    res = Proceso::ejecutar({bin, "scan", "clave_cli", "--table", "cli_tabla"}, env);
    CHECK(res.codigo == 0);
    CHECK(res.texto.find("clave_cli\tvalor_cli") != std::string::npos);
    CHECK(res.texto.find("clave_cli_2\t99") != std::string::npos);

    res = Proceso::ejecutar({bin, "del", "clave_cli", "--table", "cli_tabla"}, env);
    CHECK(res.codigo == 0);
    res = Proceso::ejecutar({bin, "get", "clave_cli", "--table", "cli_tabla"}, env);
    CHECK(res.codigo == 1);
    CHECK(res.texto.find("(no encontrado)") != std::string::npos);

    res = Proceso::ejecutar({bin, "save"}, env);
    CHECK(res.codigo == 0);
    CHECK(std::filesystem::exists(ent.datos / "default.k"));

    // Invocación estilo BusyBox: argv[0] = k-<comando> vía symlinks al mismo binario
    for (const char* nombre : {"k-put", "k-get", "k-scan", "k-del"}) {
        std::filesystem::create_symlink(std::filesystem::path(bin), ent.tmp(nombre));
    }
    res = Proceso::ejecutar({ent.tmp("k-put").string(), "bb_clave", "bb_valor",
                             "--table", "cli_tabla"}, env);
    CHECK(res.codigo == 0);
    res = Proceso::ejecutar({ent.tmp("k-get").string(), "bb_clave", "--table", "cli_tabla"}, env);
    CHECK(res.codigo == 0);
    CHECK(res.texto.find("bb_valor") != std::string::npos);
    res = Proceso::ejecutar({ent.tmp("k-scan").string(), "bb_", "--table", "cli_tabla"}, env);
    CHECK(res.codigo == 0);
    CHECK(res.texto.find("bb_clave\tbb_valor") != std::string::npos);
    res = Proceso::ejecutar({ent.tmp("k-del").string(), "bb_clave", "--table", "cli_tabla"}, env);
    CHECK(res.codigo == 0);

    ent.daemon.detener();
}

KLIB_TEST("http/health_auth_kv_y_save") {
    EntornoIntegracion ent("http_bridge");
    ent.daemon = ent.arrancarDemonio();
    REQUIRE(ent.daemon.pid > 0);

    const uint16_t puerto = klib::tests::puertoLibre();
    REQUIRE(puerto != 0);
    const std::string token = "klib_integration_bearer_token_0123456789abcdef";
    const auto token_file = ent.tmp("http.token");
    {
        std::ofstream f(token_file);
        REQUIRE(f.is_open());
        f << token << "\n";
    }

    Proceso http = Proceso::lanzar({KLIB_BIN_KHTTP,
                                    "--host", "127.0.0.1",
                                    "--port", std::to_string(puerto),
                                    "--socket", ent.socket.string(),
                                    "--token-file", token_file.string()},
                                   {"KLIB_HTTP_TOKEN="},
                                   ent.tmp("klib-http.log").string());
    REQUIRE(klib::tests::esperarPuerto(puerto, 4000));
    REQUIRE(http.pid > 0);

    // Todas las rutas /v1/* rechazan peticiones sin Bearer válido
    auto r = peticionHttp(puerto, "GET", "/v1/health");
    CHECK(r.estado == 401);
    CHECK(r.cuerpo.find("unauthorized") != std::string::npos);

    r = peticionHttp(puerto, "GET", "/v1/health", "token_incorrecto_demasiado_corto");
    CHECK(r.estado == 401);

    // El panel web es público
    r = peticionHttp(puerto, "GET", "/");
    CHECK(r.estado == 200);
    CHECK(r.cuerpo.find("<!DOCTYPE html>") != std::string::npos);

    // /v1/health autenticado
    r = peticionHttp(puerto, "GET", "/v1/health", token);
    CHECK(r.estado == 200);
    CHECK(r.cuerpo.find("\"ok\":true") != std::string::npos);
    CHECK(r.cuerpo.find("\"service\":\"klib-http\"") != std::string::npos);

    // /v1/kv/{table}/{key}: PUT, GET y listado
    r = peticionHttp(puerto, "PUT", "/v1/kv/http_tabla/http_clave", token,
                     R"({"type":"string","value":"desde_http"})");
    CHECK(r.estado == 200);
    CHECK(r.cuerpo.find("\"type\":\"string\"") != std::string::npos);
    CHECK(r.cuerpo.find("\"value\":\"desde_http\"") != std::string::npos);

    r = peticionHttp(puerto, "PUT", "/v1/kv/http_tabla/http_num", token,
                     R"({"type":"i64","value":1234})");
    CHECK(r.estado == 200);
    CHECK(r.cuerpo.find("\"value\":1234") != std::string::npos);

    r = peticionHttp(puerto, "GET", "/v1/kv/http_tabla/http_clave", token);
    CHECK(r.estado == 200);
    CHECK(r.cuerpo.find("\"value\":\"desde_http\"") != std::string::npos);

    r = peticionHttp(puerto, "GET", "/v1/kv/http_tabla/http_num", token);
    CHECK(r.estado == 200);
    CHECK(r.cuerpo.find("\"value\":1234") != std::string::npos);

    r = peticionHttp(puerto, "GET", "/v1/kv/http_tabla", token);
    CHECK(r.estado == 200);
    CHECK(r.cuerpo.find("\"count\":2") != std::string::npos);

    // /v1/save: volcado atómico de la bóveda en disco
    r = peticionHttp(puerto, "POST", "/v1/save", token);
    CHECK(r.estado == 200);
    CHECK(r.cuerpo.find("\"saved\":true") != std::string::npos);
    CHECK(std::filesystem::exists(ent.datos / "default.k"));

    // DELETE y 404 posterior
    r = peticionHttp(puerto, "DELETE", "/v1/kv/http_tabla/http_clave", token);
    CHECK(r.estado == 200);
    CHECK(r.cuerpo.find("\"deleted\":true") != std::string::npos);
    r = peticionHttp(puerto, "GET", "/v1/kv/http_tabla/http_clave", token);
    CHECK(r.estado == 404);
    CHECK(r.cuerpo.find("key_not_found") != std::string::npos);

    // Cruce de capas: lo escrito por HTTP es visible desde VorClient
    {
        VorClient cliente("default", ent.socket.string());
        VorCelda celda;
        REQUIRE(cliente.get("http_tabla", "http_num", celda));
        CHECK(std::get<int64_t>(celda) == 1234);
        CHECK(!cliente.contains("http_clave", "http_tabla"));
    }

    http.detener();
    ent.daemon.detener();
}

#endif // !_WIN32
