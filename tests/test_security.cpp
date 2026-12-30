#include "runner.hpp"
#include "test_process.hpp"
#include "test_temp.hpp"

#include "vork/core/platform.hpp"
#include "vork/fs/config.hpp"
#include "vork/ipc/client.hpp"
#include "vork/ipc/protocol.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#ifndef VORK_BIN_VORKD
#define VORK_BIN_VORKD "vorkd"
#endif
#ifndef VORK_BIN_VORK_HTTP
#define VORK_BIN_VORK_HTTP "vork-http"
#endif
#ifndef VORK_BIN_VORK_REDIS
#define VORK_BIN_VORK_REDIS "vork-redis"
#endif

using namespace vork;
using namespace vork::ipc;
using vork::tests::Process;
using vork::tests::TempDir;

namespace {

struct SecurityEnv {
    TempDir tmp;
    std::filesystem::path socket;
    std::filesystem::path data;
    Process daemon;

    explicit SecurityEnv(const char* suffix)
        : tmp(suffix), socket(vork::tests::ipcEndpoint(tmp)), data(tmp("data")) {}

    Process startDaemon(const std::vector<std::string>& extra = {}) {
        std::vector<std::string> args{VORK_BIN_VORKD,
                                      "--socket", socket.string(),
                                      "--data-dir", data.string(),
                                      "--save-interval", "60"};
        args.insert(args.end(), extra.begin(), extra.end());
        auto p = Process::launch(args, {}, tmp("vorkd.log").string());
        if (!vork::tests::waitForSocket(socket, 4000)) p.stop();
        return p;
    }
};

struct HttpResponse {
    int status{-1};
    std::string headers;
    std::string body;
};

HttpResponse httpRequest(uint16_t port,
                         std::string_view method,
                         std::string_view path,
                         const std::vector<std::string>& extra_headers = {},
                         std::string_view body = {}) {
    HttpResponse res;
    std::error_code ec;
    auto handle = platform::connect_tcp("127.0.0.1", port, &ec);
    if (!handle) return res;
    const platform::SocketHandle fd = *handle;
    (void)platform::set_socket_timeouts(fd, std::chrono::milliseconds(3000),
                                        std::chrono::milliseconds(3000));

    std::string req = std::string(method) + " " + std::string(path) + " HTTP/1.1\r\n"
                      + "Host: 127.0.0.1:" + std::to_string(port) + "\r\n"
                      + "Connection: close\r\n";
    for (const auto& h : extra_headers) req += h + "\r\n";
    if (!body.empty()) {
        req += "Content-Type: application/json\r\n";
        req += "Content-Length: " + std::to_string(body.size()) + "\r\n";
    }
    req += "\r\n";
    req.append(body);

    const auto send_span = std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(req.data()), req.size());
    if (!platform::send_all(fd, send_span)) {
        platform::close_socket(fd);
        return res;
    }

    std::string raw;
    char buf[4096];
    for (;;) {
        auto n = platform::recv_some(
            fd, std::span<std::uint8_t>(reinterpret_cast<std::uint8_t*>(buf), sizeof(buf)));
        if (!n || *n == 0) break;
        raw.append(buf, *n);
    }
    platform::close_socket(fd);

    const std::size_t start = raw.find("HTTP/1.1 ");
    if (start != std::string::npos) res.status = std::atoi(raw.c_str() + start + 9);
    const std::size_t sep = raw.find("\r\n\r\n");
    if (sep != std::string::npos) {
        res.headers = raw.substr(0, sep);
        res.body = raw.substr(sep + 4);
    }
    return res;
}

// Generic TCP client for RESP2 and raw IPC frames
struct RawSocket {
    platform::SocketHandle fd{platform::kInvalidSocket};

    RawSocket() = default;
    ~RawSocket() { close(); }
    RawSocket(const RawSocket&) = delete;
    RawSocket& operator=(const RawSocket&) = delete;
    RawSocket(RawSocket&& other) noexcept : fd(other.fd) { other.fd = platform::kInvalidSocket; }
    RawSocket& operator=(RawSocket&& other) noexcept {
        if (this != &other) {
            close();
            fd = other.fd;
            other.fd = platform::kInvalidSocket;
        }
        return *this;
    }

    void close() {
        if (fd != platform::kInvalidSocket) {
            platform::close_socket(fd);
            fd = platform::kInvalidSocket;
        }
    }

    bool connectTcp(uint16_t port) {
        close();
        std::error_code ec;
        auto handle = platform::connect_tcp("127.0.0.1", port, &ec);
        if (!handle) return false;
        fd = *handle;
        (void)platform::set_socket_timeouts(fd, std::chrono::milliseconds(3000),
                                            std::chrono::milliseconds(3000));
        return true;
    }

    bool connectIpc(const std::filesystem::path& path) {
        close();
        std::error_code ec;
        auto handle = platform::connect_unix(path, &ec);
        if (!handle) return false;
        fd = *handle;
        (void)platform::set_socket_timeouts(fd, std::chrono::milliseconds(3000),
                                            std::chrono::milliseconds(3000));
        return true;
    }

    bool send(std::string_view data) const {
        if (fd == platform::kInvalidSocket) return false;
        return platform::send_all(
            fd, std::span<const std::uint8_t>(
                    reinterpret_cast<const std::uint8_t*>(data.data()), data.size()));
    }

    std::string receive(std::size_t max_bytes = 64 * 1024) const {
        std::string out;
        char buf[4096];
        while (out.size() < max_bytes && fd != platform::kInvalidSocket) {
            auto n = platform::recv_some(
                fd, std::span<std::uint8_t>(reinterpret_cast<std::uint8_t*>(buf), sizeof(buf)));
            if (!n || *n == 0) break;
            out.append(buf, *n);
            if (out.empty()) continue;
            const char first = out.front();
            if (first == '+' || first == '-' || first == ':') {
                if (out.find("\r\n") != std::string::npos) break;
            } else if (first == '$') {
                const auto eol = out.find("\r\n");
                if (eol != std::string::npos) {
                    const long long len = std::strtoll(out.c_str() + 1, nullptr, 10);
                    if (len < 0 ||
                        out.size() >= eol + 2 + static_cast<std::size_t>(len) + 2) {
                        break;
                    }
                }
            }
        }
        return out;
    }

    std::string receiveIpcFrame() const {
        std::array<uint8_t, HEADER_SIZE> header{};
        if (fd == platform::kInvalidSocket ||
            !platform::recv_all(fd, std::span<uint8_t>(header.data(), header.size()))) {
            return {};
        }
        uint32_t len = 0;
        std::memcpy(&len, header.data() + 8, sizeof(len));
        std::string out(reinterpret_cast<const char*>(header.data()), header.size());
        if (len > 0) {
            const std::size_t capped = std::min<std::size_t>(len, 32u * 1024u * 1024u);
            std::string payload(capped, '\0');
            if (!platform::recv_all(
                    fd, std::span<uint8_t>(
                            reinterpret_cast<uint8_t*>(payload.data()), payload.size()))) {
                return {};
            }
            out.append(payload);
        }
        return out;
    }
};

std::vector<uint8_t> ipcFrame(OpCode op, const std::vector<uint8_t>& payload) {
    const auto header = KIPCHeader::forLegacy(op, static_cast<uint32_t>(payload.size()), 99);
    const auto hdr = header.serialize();
    std::vector<uint8_t> out(hdr.begin(), hdr.end());
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
}

std::vector<uint8_t> putPayload(std::string_view vault, std::string_view table,
                                std::string_view key, std::string_view value) {
    BufferWriter w;
    w.writeString(vault);
    w.writeString(table);
    w.writeString(key);
    w.writeCell(std::string(value));
    return std::move(w).extract();
}

std::string bearer(std::string_view token) {
    return "Authorization: Bearer " + std::string(token);
}

} // namespace

VORK_TEST("security/acl_uid_rw_ro_and_clean_names") {
    SecurityEnv env("sec_acl");
    env.daemon = env.startDaemon();
    REQUIRE(env.daemon.pid > 0);

    // Seed before ACL: two vaults with content
    {
        VorClient client("permitted", env.socket.string());
        REQUIRE(client.put("t", "k", std::string("v")));
        REQUIRE(client.saveNow());
    }
    {
        VorClient client("readonly", env.socket.string());
        REQUIRE(client.put("t", "k", std::string("seed")));
        REQUIRE(client.saveNow());
    }
    env.daemon.stop();

    // .k/.w files do not carry a UID prefix
    CHECK(std::filesystem::exists(env.data / "permitted.k"));
    CHECK(std::filesystem::exists(env.data / "readonly.k"));
    CHECK(std::filesystem::exists(env.data / "permitted.w"));
    CHECK(std::filesystem::exists(env.data / "readonly.w"));

    const std::string subject = platform::current_process_identity().subject;
    {
        std::ofstream acl(env.tmp("acl.txt"));
        acl << "# test rules\n"
            << subject << " = permitted:rw, readonly:ro\n";
    }
    env.daemon = env.startDaemon({"--acl-file", env.tmp("acl.txt").string()});
    REQUIRE(env.daemon.pid > 0);

    // rw: read, write and flush
    {
        VorClient client("permitted", env.socket.string());
        VorCell cell;
        REQUIRE(client.get("t", "k", cell));
        CHECK(std::get<std::string>(cell) == "v");
        CHECK(client.put("t", "k2", std::string("new")));
        CHECK(client.saveNow());
    }
    // ro: reads allowed, all writes denied
    {
        VorClient client("readonly", env.socket.string());
        VorCell cell;
        REQUIRE(client.get("t", "k", cell));
        CHECK(std::get<std::string>(cell) == "seed");
        CHECK(!client.put("t", "k", std::string("modified")));
        CHECK(!client.erase("t", "k"));
        CHECK(!client.createTable("other"));
        CHECK(!client.dropTable("t"));
        CHECK(!client.saveNow());
    }
    // unlisted vault: access denied even for reads
    {
        VorClient client("denied", env.socket.string());
        CHECK(!client.createTable("t"));
        CHECK(!client.put("t", "k", std::string("x")));
        VorCell cell;
        CHECK(!client.get("t", "k", cell));
    }
    env.daemon.stop();
}

VORK_TEST("security/sealed_acl_and_token_files") {
    SecurityEnv env("sec_sealed");
    env.daemon = env.startDaemon();
    REQUIRE(env.daemon.pid > 0);

    {
        VorClient client("permitted", env.socket.string());
        REQUIRE(client.put("t", "k", std::string("v")));
        REQUIRE(client.saveNow());
    }
    {
        VorClient client("readonly", env.socket.string());
        REQUIRE(client.put("t", "k", std::string("seed")));
        REQUIRE(client.saveNow());
    }
    env.daemon.stop();

    const std::string subject = platform::current_process_identity().subject;
    fs::ConfigDocument acl_doc;
    acl_doc.kind = fs::ConfigKind::Acl;
    acl_doc.text = "# sealed ACL\n" + subject + " = permitted:rw, readonly:ro\n";
    const auto acl_file = env.tmp("acl.x");
    REQUIRE(fs::ConfigFile::writeFile(acl_file, acl_doc));

    env.daemon = env.startDaemon({"--acl-file", acl_file.string()});
    REQUIRE(env.daemon.pid > 0);
    {
        VorClient client("permitted", env.socket.string());
        VorCell cell;
        REQUIRE(client.get("t", "k", cell));
        CHECK(std::get<std::string>(cell) == "v");
        CHECK(client.put("t", "k2", std::string("new")));
    }
    {
        VorClient client("readonly", env.socket.string());
        VorCell cell;
        REQUIRE(client.get("t", "k", cell));
        CHECK(std::get<std::string>(cell) == "seed");
        CHECK(!client.put("t", "k", std::string("modified")));
    }
    {
        VorClient client("denied", env.socket.string());
        VorCell cell;
        CHECK(!client.get("t", "k", cell));
    }
    env.daemon.stop();

    // Restart for the HTTP/Redis bridge checks (HTTP health needs the daemon).
    env.daemon = env.startDaemon({"--acl-file", acl_file.string()});
    REQUIRE(env.daemon.pid > 0);

    // Sealed HTTP token file (env cleared so --token-file is the only source)
    const std::string http_token(40, 'x');
    fs::ConfigDocument http_doc;
    http_doc.kind = fs::ConfigKind::Token;
    http_doc.text = "VORK_HTTP_TOKEN=" + http_token + "\n";
    const auto http_token_file = env.tmp("http.x");
    REQUIRE(fs::ConfigFile::writeFile(http_token_file, http_doc));

    const uint16_t http_port = vork::tests::freePort();
    REQUIRE(http_port != 0);
    auto http = Process::launch({VORK_BIN_VORK_HTTP,
                                 "--host", "127.0.0.1",
                                 "--port", std::to_string(http_port),
                                 "--socket", env.socket.string(),
                                 "--token-file", http_token_file.string()},
                                {"VORK_HTTP_TOKEN="}, env.tmp("vork-http.log").string());
    REQUIRE(vork::tests::waitForPort(http_port, 4000));
    CHECK(httpRequest(http_port, "GET", "/v1/health").status == 401);
    auto res = httpRequest(http_port, "GET", "/v1/health", {bearer(http_token)});
    CHECK(res.status == 200);
    CHECK(res.body.find("\"ok\":true") != std::string::npos);
    http.stop();

    // Sealed Redis token file (env cleared so --token-file is the only source)
    const std::string redis_token(40, 'y');
    fs::ConfigDocument redis_doc;
    redis_doc.kind = fs::ConfigKind::Token;
    redis_doc.text = "VORK_REDIS_TOKEN=" + redis_token + "\n";
    const auto redis_token_file = env.tmp("redis.x");
    REQUIRE(fs::ConfigFile::writeFile(redis_token_file, redis_doc));

    const uint16_t redis_port = vork::tests::freePort();
    REQUIRE(redis_port != 0);
    auto redis = Process::launch({VORK_BIN_VORK_REDIS,
                                  "--host", "127.0.0.1",
                                  "--port", std::to_string(redis_port),
                                  "--socket", env.socket.string(),
                                  "--vault", "sealed_sec",
                                  "--token-file", redis_token_file.string()},
                                 {"VORK_REDIS_TOKEN="}, env.tmp("vork-redis.log").string());
    REQUIRE(vork::tests::waitForPort(redis_port, 4000));
    {
        RawSocket s;
        REQUIRE(s.connectTcp(redis_port));
        auto frame = [](std::initializer_list<std::string_view> args) {
            std::string out = "*" + std::to_string(args.size()) + "\r\n";
            for (auto a : args) {
                out += "$" + std::to_string(a.size()) + "\r\n" + std::string(a) + "\r\n";
            }
            return out;
        };
        REQUIRE(s.send(frame({"AUTH", redis_token})));
        CHECK(s.receive().starts_with("+OK"));
    }
    redis.stop();

    // Corrupted sealed token fails closed: vork-http refuses to start.
    std::vector<uint8_t> bad_bytes;
    REQUIRE(fs::ConfigFile::seal(http_doc, bad_bytes));
    bad_bytes.back() ^= 0xFF;
    const auto bad_token_file = env.tmp("bad.x");
    {
        std::ofstream out(bad_token_file, std::ios::binary);
        out.write(reinterpret_cast<const char*>(bad_bytes.data()),
                  static_cast<std::streamsize>(bad_bytes.size()));
    }
    const uint16_t bad_port = vork::tests::freePort();
    REQUIRE(bad_port != 0);
    auto bad_http = Process::launch({VORK_BIN_VORK_HTTP,
                                     "--host", "127.0.0.1",
                                     "--port", std::to_string(bad_port),
                                     "--socket", env.socket.string(),
                                     "--token-file", bad_token_file.string()},
                                    {"VORK_HTTP_TOKEN="}, env.tmp("vork-http-bad.log").string());
    CHECK(bad_http.wait(3000) == 1);
}

VORK_TEST("security/http_panel_login_and_headers") {
    SecurityEnv env("sec_http_panel");
    env.daemon = env.startDaemon();
    REQUIRE(env.daemon.pid > 0);

    const std::string token(40, 's');
    const uint16_t port = vork::tests::freePort();
    REQUIRE(port != 0);
    auto http = Process::launch({VORK_BIN_VORK_HTTP,
                                 "--host", "127.0.0.1",
                                 "--port", std::to_string(port),
                                 "--socket", env.socket.string()},
                                {"VORK_HTTP_TOKEN=" + token}, env.tmp("vork-http.log").string());
    REQUIRE(vork::tests::waitForPort(port, 4000));

    // Unauthenticated: only login shell, no endpoints, version or token path
    auto res = httpRequest(port, "GET", "/");
    CHECK(res.status == 200);
    CHECK(res.body.find("login-form") != std::string::npos);
    CHECK(res.body.find("/v1/kv") == std::string::npos);
    CHECK(res.body.find("/etc/vorkd/http.token") == std::string::npos);
    CHECK(res.body.find("v2.4.0") == std::string::npos);
    CHECK(res.body.find("localStorage") == std::string::npos);

    res = httpRequest(port, "GET", "/ui");
    CHECK(res.status == 200);
    CHECK(res.body.find("login-form") != std::string::npos);
    res = httpRequest(port, "GET", "/ui/app.js");
    CHECK(res.status == 401);

    // Security headers present on all responses
    CHECK(res.headers.find("Content-Security-Policy: default-src 'self'; script-src 'self'") != std::string::npos);
    CHECK(res.headers.find("frame-ancestors 'none'") != std::string::npos);
    CHECK(res.headers.find("X-Frame-Options: DENY") != std::string::npos);
    CHECK(res.headers.find("Cache-Control: no-store") != std::string::npos);
    CHECK(res.headers.find("X-Content-Type-Options: nosniff") != std::string::npos);
    CHECK(res.headers.find("Referrer-Policy: no-referrer") != std::string::npos);
    CHECK(res.headers.find("vork-http/2.4.0") == std::string::npos);

    // Login: wrong and correct token
    CHECK(httpRequest(port, "POST", "/ui/login", {bearer("wrong")}).status == 401);
    res = httpRequest(port, "POST", "/ui/login", {bearer(token)});
    CHECK(res.status == 200);
    const std::size_t cpos = res.headers.find("Set-Cookie: vork_session=");
    REQUIRE(cpos != std::string::npos);
    CHECK(res.headers.find("HttpOnly", cpos) != std::string::npos);
    CHECK(res.headers.find("SameSite=Strict", cpos) != std::string::npos);
    const std::size_t end = res.headers.find(';', cpos);
    REQUIRE(end != std::string::npos);
    const std::string cookie = "Cookie: " + res.headers.substr(cpos + 12, end - (cpos + 12));

    // Full panel and JS only with a valid session; sessionStorage, no inline handlers
    res = httpRequest(port, "GET", "/", {cookie});
    CHECK(res.status == 200);
    CHECK(res.body.find("/ui/app.js") != std::string::npos);
    CHECK(res.body.find("onclick=") == std::string::npos);
    res = httpRequest(port, "GET", "/ui/app.js", {cookie});
    CHECK(res.status == 200);
    CHECK(res.body.find("sessionStorage") != std::string::npos);
    CHECK(res.body.find("localStorage") == std::string::npos);
    CHECK(httpRequest(port, "GET", "/v1/health", {cookie}).status == 200);

    // Logout invalidates the session
    CHECK(httpRequest(port, "POST", "/ui/logout", {cookie}).status == 200);
    res = httpRequest(port, "GET", "/", {cookie});
    CHECK(res.status == 200);
    CHECK(res.body.find("login-form") != std::string::npos);
    CHECK(httpRequest(port, "GET", "/v1/health", {cookie}).status == 401);

    http.stop();
    env.daemon.stop();
}

VORK_TEST("security/http_acl_file_per_vault_modes_and_reload") {
    SecurityEnv env("sec_http_acl");
    env.daemon = env.startDaemon();
    REQUIRE(env.daemon.pid > 0);

    const std::string rw_tok(40, 'a');
    const std::string ro_tok(40, 'b');
    const std::string other_tok(40, 'c');
    const std::string wild_tok(40, 'w');
    fs::ConfigDocument acl_doc;
    acl_doc.kind = fs::ConfigKind::Acl;
    acl_doc.text = "# HTTP token ACL\n" +
                   rw_tok + ":alpha:rw\n" +
                   ro_tok + ":alpha:r\n" +
                   other_tok + ":beta:ro\n" +
                   wild_tok + ":*:ro\n";
    const auto acl_file = env.tmp("acl.x");
    REQUIRE(fs::ConfigFile::writeFile(acl_file, acl_doc));

    const uint16_t port = vork::tests::freePort();
    REQUIRE(port != 0);
    auto http = Process::launch({VORK_BIN_VORK_HTTP,
                                 "--host", "127.0.0.1",
                                 "--port", std::to_string(port),
                                 "--socket", env.socket.string(),
                                 "--acl-file", acl_file.string()},
                                {"VORK_HTTP_TOKEN=", "KLIB_HTTP_TOKEN=",
                                 "VORK_ACL_FILE=", "KLIB_ACL_FILE="},
                                env.tmp("vork-http-acl.log").string());
    REQUIRE(vork::tests::waitForPort(port, 4000));

    // Invalid or missing token -> 401 Unauthorized.
    auto res = httpRequest(port, "GET", "/v1/health?vault=alpha", {bearer("wrong_token")});
    CHECK(res.status == 401);
    CHECK(res.body.find("\"error\":\"unauthorized\"") != std::string::npos);
    CHECK(httpRequest(port, "GET", "/v1/health?vault=alpha").status == 401);

    // rw token on its vault: reads and writes succeed.
    res = httpRequest(port, "GET", "/v1/health?vault=alpha", {bearer(rw_tok)});
    CHECK(res.status == 200);
    res = httpRequest(port, "PUT", "/v1/kv/t/k?vault=alpha", {bearer(rw_tok)},
                      R"({"type":"string","value":"alpha_val"})");
    CHECK(res.status == 200);
    res = httpRequest(port, "GET", "/v1/kv/t/k?vault=alpha", {bearer(rw_tok)});
    CHECK(res.status == 200);
    CHECK(res.body.find("alpha_val") != std::string::npos);
    CHECK(httpRequest(port, "POST", "/v1/tables/t2?vault=alpha", {bearer(rw_tok)}).status == 201);
    CHECK(httpRequest(port, "POST", "/v1/save?vault=alpha", {bearer(rw_tok)}).status == 200);
    CHECK(httpRequest(port, "DELETE", "/v1/kv/t/k?vault=alpha", {bearer(rw_tok)}).status == 200);

    // Read-only token: reads succeed, mutating methods return 403 read_only.
    CHECK(httpRequest(port, "GET", "/v1/health?vault=alpha", {bearer(ro_tok)}).status == 200);
    CHECK(httpRequest(port, "HEAD", "/v1/health?vault=alpha", {bearer(ro_tok)}).status == 200);
    CHECK(httpRequest(port, "GET", "/v1/tables?vault=alpha", {bearer(ro_tok)}).status == 200);
    res = httpRequest(port, "PATCH", "/v1/kv/t/k?vault=alpha", {bearer(ro_tok)});
    CHECK(res.status == 403);
    CHECK(res.body.find("\"error\":\"read_only\"") != std::string::npos);
    res = httpRequest(port, "PUT", "/v1/kv/t/k?vault=alpha", {bearer(ro_tok)},
                      R"({"type":"string","value":"blocked"})");
    CHECK(res.status == 403);
    CHECK(res.body.find("\"error\":\"read_only\"") != std::string::npos);
    res = httpRequest(port, "POST", "/v1/tables/t3?vault=alpha", {bearer(ro_tok)});
    CHECK(res.status == 403);
    CHECK(res.body.find("\"error\":\"read_only\"") != std::string::npos);
    res = httpRequest(port, "DELETE", "/v1/kv/t/k?vault=alpha", {bearer(ro_tok)});
    CHECK(res.status == 403);
    CHECK(res.body.find("\"error\":\"read_only\"") != std::string::npos);
    res = httpRequest(port, "POST", "/v1/save?vault=alpha", {bearer(ro_tok)});
    CHECK(res.status == 403);
    CHECK(res.body.find("\"error\":\"read_only\"") != std::string::npos);

    // Valid token on an unauthorized vault -> 403 forbidden_vault (default vault included).
    res = httpRequest(port, "GET", "/v1/tables?vault=beta", {bearer(rw_tok)});
    CHECK(res.status == 403);
    CHECK(res.body.find("\"error\":\"forbidden_vault\"") != std::string::npos);
    res = httpRequest(port, "GET", "/v1/health", {bearer(rw_tok)});
    CHECK(res.status == 403);
    CHECK(res.body.find("\"error\":\"forbidden_vault\"") != std::string::npos);
    res = httpRequest(port, "PUT", "/v1/kv/t/k?vault=beta", {bearer(ro_tok)},
                      R"({"type":"string","value":"blocked"})");
    CHECK(res.status == 403);
    CHECK(res.body.find("\"error\":\"forbidden_vault\"") != std::string::npos);

    // Vault-specific read-only and wildcard read-only rules.
    CHECK(httpRequest(port, "GET", "/v1/health?vault=beta", {bearer(other_tok)}).status == 200);
    CHECK(httpRequest(port, "PUT", "/v1/kv/t/k?vault=beta", {bearer(other_tok)},
                      R"({"type":"string","value":"blocked"})").status == 403);
    CHECK(httpRequest(port, "GET", "/v1/health?vault=gamma", {bearer(wild_tok)}).status == 200);
    CHECK(httpRequest(port, "PUT", "/v1/kv/t/k?vault=gamma", {bearer(wild_tok)},
                      R"({"type":"string","value":"blocked"})").status == 403);

    // Web panel login and vault-scoped API calls accept an ACL token.
    CHECK(httpRequest(port, "POST", "/ui/login", {bearer("wrong_token")}).status == 401);
    res = httpRequest(port, "POST", "/ui/login", {bearer(ro_tok)});
    CHECK(res.status == 200);
    const std::size_t cpos = res.headers.find("Set-Cookie: vork_session=");
    REQUIRE(cpos != std::string::npos);
    const std::size_t end = res.headers.find(';', cpos);
    REQUIRE(end != std::string::npos);
    const std::string cookie = "Cookie: " + res.headers.substr(cpos + 12, end - (cpos + 12));
    res = httpRequest(port, "GET", "/", {cookie});
    CHECK(res.status == 200);
    CHECK(res.body.find("/ui/app.js") != std::string::npos);
    CHECK(res.body.find("login-form") == std::string::npos);
    CHECK(httpRequest(port, "GET", "/ui/app.js", {cookie}).status == 200);
    CHECK(httpRequest(port, "GET", "/v1/tables?vault=alpha", {cookie}).status == 200);
    res = httpRequest(port, "GET", "/v1/tables?vault=beta", {cookie});
    CHECK(res.status == 403);
    CHECK(res.body.find("\"error\":\"forbidden_vault\"") != std::string::npos);

    // VORK_ACL_FILE environment variable selects ACL mode without VORK_HTTP_TOKEN.
    const uint16_t env_port = vork::tests::freePort();
    REQUIRE(env_port != 0);
    auto env_http = Process::launch({VORK_BIN_VORK_HTTP,
                                     "--host", "127.0.0.1",
                                     "--port", std::to_string(env_port),
                                     "--socket", env.socket.string()},
                                    {"VORK_HTTP_TOKEN=", "KLIB_HTTP_TOKEN=",
                                     "VORK_ACL_FILE=" + acl_file.string(),
                                     "KLIB_ACL_FILE="},
                                    env.tmp("vork-http-acl-env.log").string());
    REQUIRE(vork::tests::waitForPort(env_port, 4000));
    CHECK(httpRequest(env_port, "GET", "/v1/health?vault=alpha", {bearer(rw_tok)}).status == 200);
    env_http.stop();

    // Hot reload by mtime: ro token becomes rw and removed tokens stop working.
    std::this_thread::sleep_for(std::chrono::milliseconds(1100));
    fs::ConfigDocument updated;
    updated.kind = fs::ConfigKind::Acl;
    updated.text = rw_tok + ":alpha:rw\n" + ro_tok + ":alpha:rw\n";
    REQUIRE(fs::ConfigFile::writeFile(acl_file, updated));
    CHECK(httpRequest(port, "PUT", "/v1/kv/t/k?vault=alpha", {bearer(ro_tok)},
                      R"({"type":"string","value":"reloaded"})").status == 200);
    CHECK(httpRequest(port, "GET", "/v1/health?vault=beta", {bearer(other_tok)}).status == 401);

    // Hot reload by SIGHUP forces a reload even if mtime granularity matches.
    fs::ConfigDocument after_sighup;
    after_sighup.kind = fs::ConfigKind::Acl;
    after_sighup.text = rw_tok + ":alpha:rw\n";
#if !defined(_WIN32)
    REQUIRE(fs::ConfigFile::writeFile(acl_file, after_sighup));
    ::kill(http.pid, SIGHUP);
#else
    std::this_thread::sleep_for(std::chrono::milliseconds(1100));
    REQUIRE(fs::ConfigFile::writeFile(acl_file, after_sighup));
#endif
    bool revoked = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(3000);
    while (std::chrono::steady_clock::now() < deadline) {
        if (httpRequest(port, "GET", "/v1/health?vault=alpha", {bearer(ro_tok)}).status == 401) {
            revoked = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    CHECK(revoked);
    CHECK(httpRequest(port, "GET", "/v1/health?vault=alpha", {bearer(rw_tok)}).status == 200);
    http.stop();

    // Corrupted sealed ACL fails closed at startup.
    std::vector<uint8_t> bad_bytes;
    REQUIRE(fs::ConfigFile::seal(acl_doc, bad_bytes));
    bad_bytes.back() ^= 0xFF;
    const auto bad_acl = env.tmp("bad-acl.x");
    {
        std::ofstream out(bad_acl, std::ios::binary);
        out.write(reinterpret_cast<const char*>(bad_bytes.data()),
                  static_cast<std::streamsize>(bad_bytes.size()));
    }
    const uint16_t bad_port = vork::tests::freePort();
    REQUIRE(bad_port != 0);
    auto bad_http = Process::launch({VORK_BIN_VORK_HTTP,
                                     "--host", "127.0.0.1",
                                     "--port", std::to_string(bad_port),
                                     "--socket", env.socket.string(),
                                     "--acl-file", bad_acl.string()},
                                    {"VORK_HTTP_TOKEN=", "KLIB_HTTP_TOKEN=",
                                     "VORK_ACL_FILE=", "KLIB_ACL_FILE="},
                                    env.tmp("vork-http-bad-acl.log").string());
    CHECK(bad_http.wait(3000) == 1);

    env.daemon.stop();
}

VORK_TEST("security/http_legacy_token_without_acl_file") {
    SecurityEnv env("sec_http_legacy");
    env.daemon = env.startDaemon();
    REQUIRE(env.daemon.pid > 0);

    const std::string token(40, 'L');
    const uint16_t port = vork::tests::freePort();
    REQUIRE(port != 0);
    auto http = Process::launch({VORK_BIN_VORK_HTTP,
                                 "--host", "127.0.0.1",
                                 "--port", std::to_string(port),
                                 "--socket", env.socket.string()},
                                {"VORK_HTTP_TOKEN=" + token,
                                 "KLIB_HTTP_TOKEN=",
                                 "VORK_ACL_FILE=", "KLIB_ACL_FILE="},
                                env.tmp("vork-http-legacy.log").string());
    REQUIRE(vork::tests::waitForPort(port, 4000));

    CHECK(httpRequest(port, "GET", "/v1/health", {bearer(token)}).status == 200);
    CHECK(httpRequest(port, "GET", "/v1/health?vault=any_legacy_vault", {bearer(token)}).status == 200);
    CHECK(httpRequest(port, "PUT", "/v1/kv/t/k?vault=any_legacy_vault", {bearer(token)},
                      R"({"type":"string","value":"legacy"})").status == 200);
    CHECK(httpRequest(port, "GET", "/v1/kv/t/k?vault=any_legacy_vault", {bearer(token)}).status == 200);
    CHECK(httpRequest(port, "GET", "/v1/health", {bearer("wrong_token")}).status == 401);

    http.stop();
    env.daemon.stop();
}

VORK_TEST("security/http_limit_parser_and_validation") {
    SecurityEnv env("sec_http_limits");
    env.daemon = env.startDaemon();
    REQUIRE(env.daemon.pid > 0);

    {
        VorClient client("default", env.socket.string());
        REQUIRE(client.createTable("data"));
        for (int i = 0; i < 150; ++i) {
            REQUIRE(client.put("data", "k_" + std::to_string(i), std::string("v")));
        }
    }

    const std::string token(40, 'l');
    const uint16_t port = vork::tests::freePort();
    REQUIRE(port != 0);
    auto http = Process::launch({VORK_BIN_VORK_HTTP,
                                 "--host", "127.0.0.1",
                                 "--port", std::to_string(port),
                                 "--socket", env.socket.string()},
                                {"VORK_HTTP_TOKEN=" + token}, env.tmp("vork-http.log").string());
    REQUIRE(vork::tests::waitForPort(port, 4000));

    // Default limit and clamp
    auto res = httpRequest(port, "GET", "/v1/kv/data", {bearer(token)});
    CHECK(res.status == 200);
    CHECK(res.body.find("\"count\":100") != std::string::npos);
    res = httpRequest(port, "GET", "/v1/kv/data?limit=99999", {bearer(token)});
    CHECK(res.status == 200);
    CHECK(res.body.find("\"count\":150") != std::string::npos);
    CHECK(httpRequest(port, "GET", "/v1/kv/data?limit=abc", {bearer(token)}).status == 400);

    // Table and key names validated
    CHECK(httpRequest(port, "POST", "/v1/tables/table%20bad", {bearer(token)}).status == 400);
    CHECK(httpRequest(port, "PUT", "/v1/kv/data/key%00null", {bearer(token)},
                      R"({"type":"string","value":"x"})").status == 400);
    CHECK(httpRequest(port, "PUT", "/v1/kv/table%20bad/key", {bearer(token)},
                      R"({"type":"string","value":"x"})").status == 400);

    // Abusive Content-Length and oversized headers
    RawSocket s;
    REQUIRE(s.connectTcp(port));
    REQUIRE(s.send("GET /v1/health HTTP/1.1\r\nHost: x\r\nAuthorization: Bearer " + token +
                   "\r\nContent-Length: 999999999\r\n\r\n"));
    CHECK(s.receive().find("400 Bad Request") != std::string::npos);

    // JSON parser: "type" inside the value does not hijack the type
    res = httpRequest(port, "PUT", "/v1/kv/data/json_nested", {bearer(token)},
                      R"({"type":"string","value":"{\"type\":\"i64\"}"})");
    CHECK(res.status == 200);
    CHECK(res.body.find("\"type\":\"string\"") != std::string::npos);

    http.stop();
    env.daemon.stop();
}

VORK_TEST("security/redis_parser_limits_and_auth") {
    SecurityEnv env("sec_redis");
    env.daemon = env.startDaemon();
    REQUIRE(env.daemon.pid > 0);

    const std::string token(40, 'r');
    const uint16_t port = vork::tests::freePort();
    REQUIRE(port != 0);
    auto redis = Process::launch({VORK_BIN_VORK_REDIS,
                                  "--host", "127.0.0.1",
                                  "--port", std::to_string(port),
                                  "--socket", env.socket.string(),
                                  "--vault", "redis_sec"},
                                 {"VORK_REDIS_TOKEN=" + token}, env.tmp("vork-redis.log").string());
    REQUIRE(vork::tests::waitForPort(port, 4000));

    auto command = [&](std::string_view payload) {
        RawSocket s;
        if (!s.connectTcp(port)) return std::string{};
        s.send(payload);
        return s.receive();
    };
    auto frame = [](std::initializer_list<std::string_view> args) {
        std::string out = "*" + std::to_string(args.size()) + "\r\n";
        for (auto a : args) out += "$" + std::to_string(a.size()) + "\r\n" + std::string(a) + "\r\n";
        return out;
    };

    // Without AUTH: NOAUTH; WRONGPASS; correct AUTH
    CHECK(command(frame({"PING"})).starts_with("-NOAUTH"));
    CHECK(command(frame({"AUTH", "wrong"})).starts_with("-WRONGPASS"));
    CHECK(command(frame({"AUTH", token})).starts_with("+OK"));

    auto authenticated = [&](std::string_view payload) {
        RawSocket s;
        if (!s.connectTcp(port)) return std::string{};
        s.send(frame({"AUTH", token}));
        s.receive();
        s.send(payload);
        return s.receive();
    };

    CHECK(authenticated(frame({"PING"})).starts_with("+PONG"));
    CHECK(authenticated("*2000000000\r\n").empty()); // does not crash the daemon
    CHECK(command(frame({"AUTH", token})).starts_with("+OK")); // still alive
    CHECK(authenticated(frame({"SET", "k", "v", "EX", "abc"})).starts_with("-ERR invalid TTL"));
    CHECK(authenticated(frame({"SET", "k", "v"})).starts_with("+OK"));
    CHECK(authenticated(frame({"GET", "k"})).find("v") != std::string::npos);
    CHECK(authenticated(frame({"SELECT", "db99"})).starts_with("-ERR invalid DB index"));
    CHECK(authenticated(frame({"SET", std::string(300, 'a'), "v"})).starts_with("-ERR invalid key"));
    CHECK(authenticated("*1\r\n$99999999\r\n").empty());
    CHECK(command(frame({"AUTH", token})).starts_with("+OK"));

    redis.stop();
    env.daemon.stop();
}

VORK_TEST("security/ipc_validation_and_shutdown_with_clients") {
    SecurityEnv env("sec_ipc");
    env.daemon = env.startDaemon();
    REQUIRE(env.daemon.pid > 0);

    auto sendFrame = [&](const std::vector<uint8_t>& frame) {
        RawSocket s;
        if (!s.connectIpc(env.socket)) return std::string{};
        s.send(std::string_view(reinterpret_cast<const char*>(frame.data()), frame.size()));
        return s.receiveIpcFrame();
    };

    // PUT with traversal table name and overly long key -> ERR_INVALID (0x82)
    auto r = sendFrame(ipcFrame(OpCode::PUT, putPayload("v", "table/../x", "k", "v")));
    REQUIRE(r.size() >= HEADER_SIZE);
    CHECK(static_cast<uint8_t>(r[5]) == static_cast<uint8_t>(OpCode::ERR_INVALID));
    r = sendFrame(ipcFrame(OpCode::PUT, putPayload("v", "t", std::string(300, 'a'), "v")));
    REQUIRE(r.size() >= HEADER_SIZE);
    CHECK(static_cast<uint8_t>(r[5]) == static_cast<uint8_t>(OpCode::ERR_INVALID));

    // Header with invalid magic -> ERR_INVALID
    std::vector<uint8_t> garbage(HEADER_SIZE, 0xAA);
    r = sendFrame(garbage);
    REQUIRE(r.size() >= HEADER_SIZE);
    CHECK(static_cast<uint8_t>(r[5]) == static_cast<uint8_t>(OpCode::ERR_INVALID));

    // Idle clients at shutdown: shutdown()+join() must avoid blocking/use-after-free
    std::vector<RawSocket> idle;
    for (int i = 0; i < 4; ++i) {
        RawSocket s;
        REQUIRE(s.connectIpc(env.socket));
        idle.push_back(std::move(s));
    }
    CHECK(env.daemon.stop(3000));
    if (!platform::is_named_pipe_path(env.socket)) {
        CHECK(!std::filesystem::exists(env.socket));
    }
}
