#ifndef _WIN32

#include "runner.hpp"
#include "test_process.hpp"
#include "test_temp.hpp"

#include "vork/ipc/client.hpp"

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

#ifndef VORK_BIN_VORKD
#define VORK_BIN_VORKD "vorkd"
#endif
#ifndef VORK_BIN_VORK_CLI
#define VORK_BIN_VORK_CLI "vork-cli"
#endif
#ifndef VORK_BIN_VORK_HTTP
#define VORK_BIN_VORK_HTTP "vork-http"
#endif

using namespace vork;
using namespace vork::ipc;
using vork::tests::Process;
using vork::tests::TempDir;

namespace {

struct IntegrationEnv {
    TempDir tmp;
    std::filesystem::path socket;
    std::filesystem::path data;
    Process daemon;

    explicit IntegrationEnv(const char* suffix)
        : tmp(suffix),
          socket(tmp("vortex.sock")),
          data(tmp("data")) {}

    Process startDaemon() {
        auto p = Process::launch({VORK_BIN_VORKD,
                                  "--socket", socket.string(),
                                  "--data-dir", data.string(),
                                  "--save-interval", "1"},
                                 {}, tmp("vorkd.log").string());
        if (!vork::tests::waitForSocket(socket, 4000)) {
            p.stop();
        }
        return p;
    }
};

struct HttpResponse {
    int status{-1};
    std::string body;
};

HttpResponse httpRequest(uint16_t port,
                         std::string_view method,
                         std::string_view path,
                         std::string_view token = {},
                         std::string_view body = {}) {
    HttpResponse res;
    int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return res;

    timeval tv{3, 0};
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(port);
    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::close(fd);
        return res;
    }

    std::string req = std::string(method) + " " + std::string(path) + " HTTP/1.1\r\n"
                      + "Host: 127.0.0.1:" + std::to_string(port) + "\r\n"
                      + "Connection: close\r\n";
    if (!token.empty()) {
        req += "Authorization: Bearer " + std::string(token) + "\r\n";
    }
    if (!body.empty()) {
        req += "Content-Type: application/json\r\n";
        req += "Content-Length: " + std::to_string(body.size()) + "\r\n";
    }
    req += "\r\n";
    req.append(body);

    std::size_t sent = 0;
    while (sent < req.size()) {
        ssize_t n = ::send(fd, req.data() + sent, req.size() - sent, MSG_NOSIGNAL);
        if (n <= 0) {
            ::close(fd);
            return res;
        }
        sent += static_cast<std::size_t>(n);
    }

    std::string raw;
    char buf[4096];
    for (;;) {
        ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n > 0) {
            raw.append(buf, static_cast<std::size_t>(n));
        } else if (n == 0 || (n < 0 && errno != EINTR)) {
            break;
        }
    }
    ::close(fd);

    const std::size_t start = raw.find("HTTP/1.1 ");
    if (start != std::string::npos) {
        res.status = std::atoi(raw.c_str() + start + 9);
    }
    const std::size_t sep = raw.find("\r\n\r\n");
    if (sep != std::string::npos) {
        res.body = raw.substr(sep + 4);
    }
    return res;
}

} // namespace

VORK_TEST("ipc/vorclient_crud_reconnection_and_persistence") {
    IntegrationEnv env("ipc_vorclient");
    env.daemon = env.startDaemon();
    REQUIRE(env.daemon.pid > 0);

    VorClient client("ipc_test", env.socket.string());
    REQUIRE(client.ping());

    RemoteTelemetry tm{};
    REQUIRE(client.telemetry(tm));
    CHECK(tm.page_size_bytes > 0);
    CHECK(tm.active_vaults == 0); // PING/TELEMETRY do not open a vault

    REQUIRE(client.createTable("table_a"));
    CHECK(client.hasTable("table_a"));
    REQUIRE(client.telemetry(tm));
    CHECK(tm.active_vaults >= 1);
    REQUIRE(client.put("table_a", "greeting", std::string("hello vork")));
    REQUIRE(client.put("table_a", "integer", int64_t{42}));
    REQUIRE(client.put("table_a", "real", 3.5));
    REQUIRE(client.put("table_a", "flag", true));
    CHECK(client.contains("greeting", "table_a"));
    CHECK(client.size("table_a") == 4);
    CHECK(client.keys("table_a").size() == 4);
    CHECK(client.totalRecords() == 4);

    VorCell cell;
    REQUIRE(client.get("table_a", "greeting", cell));
    CHECK(std::holds_alternative<std::string>(cell));
    CHECK(std::get<std::string>(cell) == "hello vork");
    REQUIRE(client.get("table_a", "integer", cell));
    CHECK(std::get<int64_t>(cell) == 42);
    REQUIRE(client.get("table_a", "real", cell));
    CHECK(std::get<double>(cell) == 3.5);
    REQUIRE(client.get("table_a", "flag", cell));
    CHECK(std::get<bool>(cell) == true);

    auto rows = client.scanPrefix("table_a", "gr", 0);
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].key == "greeting");

    REQUIRE(client.erase("table_a", "flag"));
    CHECK(!client.get("table_a", "flag", cell));
    CHECK(client.size("table_a") == 3);

    REQUIRE(client.saveNow());
    const auto path_k = env.data / "ipc_test.k";
    const auto path_w = env.data / "ipc_test.w";
    CHECK(std::filesystem::exists(path_k));
    CHECK(std::filesystem::exists(path_w));
    CHECK(std::filesystem::file_size(path_w) == 8); // only VORWAL01 header after compaction

    // Clean shutdown and restart on the same socket and data directory
    env.daemon.stop();
    CHECK(!std::filesystem::exists(env.socket));
    env.daemon = env.startDaemon();
    REQUIRE(env.daemon.pid > 0);

    // Same VorClient: closed socket triggers automatic reconnection
    REQUIRE(client.ping());
    REQUIRE(client.get("table_a", "greeting", cell));
    CHECK(std::get<std::string>(cell) == "hello vork");
    REQUIRE(client.get("table_a", "integer", cell));
    CHECK(std::get<int64_t>(cell) == 42);
    CHECK(!client.contains("flag", "table_a"));
    CHECK(client.hasTable("table_a"));
    CHECK(client.size("table_a") == 3);

    env.daemon.stop();
}

VORK_TEST("ipc/k_cli_commands") {
    IntegrationEnv env("ipc_cli");
    env.daemon = env.startDaemon();
    REQUIRE(env.daemon.pid > 0);

    const std::string bin = VORK_BIN_VORK_CLI;
    const std::vector<std::string> env_vars = {"VORK_SOCKET=" + env.socket.string(),
                                              "VORK_VAULT="};

    auto res = Process::run({bin, "ping"}, env_vars);
    CHECK(res.code == 0);
    CHECK(res.text.find("PONG_KLIBD_V2") != std::string::npos);

    res = Process::run({bin, "put", "cli_key", "cli_value", "--table", "cli_table"}, env_vars);
    CHECK(res.code == 0);
    CHECK(res.text.find("OK") != std::string::npos);

    res = Process::run({bin, "put", "cli_key_2", "99", "--type", "int",
                        "--table", "cli_table"}, env_vars);
    CHECK(res.code == 0);

    res = Process::run({bin, "get", "cli_key", "--table", "cli_table"}, env_vars);
    CHECK(res.code == 0);
    CHECK(res.text.find("cli_value") != std::string::npos);

    res = Process::run({bin, "scan", "cli_key", "--table", "cli_table"}, env_vars);
    CHECK(res.code == 0);
    CHECK(res.text.find("cli_key\tcli_value") != std::string::npos);
    CHECK(res.text.find("cli_key_2\t99") != std::string::npos);

    res = Process::run({bin, "del", "cli_key", "--table", "cli_table"}, env_vars);
    CHECK(res.code == 0);
    res = Process::run({bin, "get", "cli_key", "--table", "cli_table"}, env_vars);
    CHECK(res.code == 1);
    CHECK(res.text.find("(not found)") != std::string::npos);

    res = Process::run({bin, "save"}, env_vars);
    CHECK(res.code == 0);
    CHECK(std::filesystem::exists(env.data / "default.k"));

    // Cold inspection works on the saved vault and compacted WAL.
    res = Process::run({bin, "inspect", (env.data / "default.k").string()}, env_vars);
    CHECK(res.code == 0);
    CHECK(res.text.find("VORDB002") != std::string::npos);
    res = Process::run({bin, "inspect", (env.data / "default.w").string(), "--json"}, env_vars);
    CHECK(res.code == 0);
    CHECK(res.text.find("\"valid_frames\": 0") != std::string::npos);

    // BusyBox-style invocation: argv[0] = k-<command> via symlinks to the same binary
    for (const char* name : {"k-put", "k-get", "k-scan", "k-del"}) {
        std::filesystem::create_symlink(std::filesystem::path(bin), env.tmp(name));
    }
    res = Process::run({env.tmp("k-put").string(), "bb_key", "bb_value",
                        "--table", "cli_table"}, env_vars);
    CHECK(res.code == 0);
    res = Process::run({env.tmp("k-get").string(), "bb_key", "--table", "cli_table"}, env_vars);
    CHECK(res.code == 0);
    CHECK(res.text.find("bb_value") != std::string::npos);
    res = Process::run({env.tmp("k-scan").string(), "bb_", "--table", "cli_table"}, env_vars);
    CHECK(res.code == 0);
    CHECK(res.text.find("bb_key\tbb_value") != std::string::npos);
    res = Process::run({env.tmp("k-del").string(), "bb_key", "--table", "cli_table"}, env_vars);
    CHECK(res.code == 0);

    env.daemon.stop();
}

VORK_TEST("http/health_auth_kv_and_save") {
    IntegrationEnv env("http_bridge");
    env.daemon = env.startDaemon();
    REQUIRE(env.daemon.pid > 0);

    const uint16_t port = vork::tests::freePort();
    REQUIRE(port != 0);
    const std::string token = "vork_integration_bearer_token_0123456789abcdef";
    const auto token_file = env.tmp("http.token");
    {
        std::ofstream f(token_file);
        REQUIRE(f.is_open());
        f << token << "\n";
    }

    Process http = Process::launch({VORK_BIN_VORK_HTTP,
                                    "--host", "127.0.0.1",
                                    "--port", std::to_string(port),
                                    "--socket", env.socket.string(),
                                    "--token-file", token_file.string()},
                                   {"VORK_HTTP_TOKEN="},
                                   env.tmp("vork-http.log").string());
    REQUIRE(vork::tests::waitForPort(port, 4000));
    REQUIRE(http.pid > 0);

    // All /v1/* routes reject requests without a valid Bearer token
    auto r = httpRequest(port, "GET", "/v1/health");
    CHECK(r.status == 401);
    CHECK(r.body.find("unauthorized") != std::string::npos);

    r = httpRequest(port, "GET", "/v1/health", "wrong_token_too_short");
    CHECK(r.status == 401);

    // The web panel is public
    r = httpRequest(port, "GET", "/");
    CHECK(r.status == 200);
    CHECK(r.body.find("<!DOCTYPE html>") != std::string::npos);

    // Authenticated /v1/health
    r = httpRequest(port, "GET", "/v1/health", token);
    CHECK(r.status == 200);
    CHECK(r.body.find("\"ok\":true") != std::string::npos);
    CHECK(r.body.find("\"service\":\"vork-http\"") != std::string::npos);

    // /v1/kv/{table}/{key}: PUT, GET and listing
    r = httpRequest(port, "PUT", "/v1/kv/http_table/http_key", token,
                    R"({"type":"string","value":"from_http"})");
    CHECK(r.status == 200);
    CHECK(r.body.find("\"type\":\"string\"") != std::string::npos);
    CHECK(r.body.find("\"value\":\"from_http\"") != std::string::npos);

    r = httpRequest(port, "PUT", "/v1/kv/http_table/http_num", token,
                    R"({"type":"i64","value":1234})");
    CHECK(r.status == 200);
    CHECK(r.body.find("\"value\":1234") != std::string::npos);

    r = httpRequest(port, "GET", "/v1/kv/http_table/http_key", token);
    CHECK(r.status == 200);
    CHECK(r.body.find("\"value\":\"from_http\"") != std::string::npos);

    r = httpRequest(port, "GET", "/v1/kv/http_table/http_num", token);
    CHECK(r.status == 200);
    CHECK(r.body.find("\"value\":1234") != std::string::npos);

    r = httpRequest(port, "GET", "/v1/kv/http_table", token);
    CHECK(r.status == 200);
    CHECK(r.body.find("\"count\":2") != std::string::npos);

    // /v1/save: atomic vault flush to disk
    r = httpRequest(port, "POST", "/v1/save", token);
    CHECK(r.status == 200);
    CHECK(r.body.find("\"saved\":true") != std::string::npos);
    CHECK(std::filesystem::exists(env.data / "default.k"));

    // DELETE and subsequent 404
    r = httpRequest(port, "DELETE", "/v1/kv/http_table/http_key", token);
    CHECK(r.status == 200);
    CHECK(r.body.find("\"deleted\":true") != std::string::npos);
    r = httpRequest(port, "GET", "/v1/kv/http_table/http_key", token);
    CHECK(r.status == 404);
    CHECK(r.body.find("key_not_found") != std::string::npos);

    // Layer crossing: what HTTP wrote is visible from VorClient
    {
        VorClient client("default", env.socket.string());
        VorCell cell;
        REQUIRE(client.get("http_table", "http_num", cell));
        CHECK(std::get<int64_t>(cell) == 1234);
        CHECK(!client.contains("http_key", "http_table"));
    }

    http.stop();
    env.daemon.stop();
}

#endif // !_WIN32
