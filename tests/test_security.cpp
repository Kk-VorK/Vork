#ifndef _WIN32

#include "runner.hpp"
#include "test_process.hpp"
#include "test_temp.hpp"

#include "klib/fs/config.hpp"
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
using klib::tests::Process;
using klib::tests::TempDir;

namespace {

struct SecurityEnv {
    TempDir tmp;
    std::filesystem::path socket;
    std::filesystem::path data;
    Process daemon;

    explicit SecurityEnv(const char* suffix)
        : tmp(suffix), socket(tmp("vortex.sock")), data(tmp("data")) {}

    Process startDaemon(const std::vector<std::string>& extra = {}) {
        std::vector<std::string> args{KLIB_BIN_KLIBD,
                                      "--socket", socket.string(),
                                      "--data-dir", data.string(),
                                      "--save-interval", "60"};
        args.insert(args.end(), extra.begin(), extra.end());
        auto p = Process::launch(args, {}, tmp("klibd.log").string());
        if (!klib::tests::waitForSocket(socket, 4000)) p.stop();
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
    const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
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
    for (const auto& h : extra_headers) req += h + "\r\n";
    if (!body.empty()) {
        req += "Content-Type: application/json\r\n";
        req += "Content-Length: " + std::to_string(body.size()) + "\r\n";
    }
    req += "\r\n";
    req.append(body);

    std::size_t sent = 0;
    while (sent < req.size()) {
        const ssize_t n = ::send(fd, req.data() + sent, req.size() - sent, MSG_NOSIGNAL);
        if (n <= 0) { ::close(fd); return res; }
        sent += static_cast<std::size_t>(n);
    }

    std::string raw;
    char buf[4096];
    for (;;) {
        const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n > 0) raw.append(buf, static_cast<std::size_t>(n));
        else if (n == 0 || (n < 0 && errno != EINTR)) break;
    }
    ::close(fd);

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
    int fd{-1};

    RawSocket() = default;
    ~RawSocket() { if (fd >= 0) ::close(fd); }
    RawSocket(const RawSocket&) = delete;
    RawSocket& operator=(const RawSocket&) = delete;
    RawSocket(RawSocket&& other) noexcept : fd(other.fd) { other.fd = -1; }
    RawSocket& operator=(RawSocket&& other) noexcept {
        if (this != &other) {
            if (fd >= 0) ::close(fd);
            fd = other.fd;
            other.fd = -1;
        }
        return *this;
    }

    bool connectTcp(uint16_t port) {
        fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd < 0) return false;
        timeval tv{3, 0};
        ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = htons(port);
        return ::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0;
    }

    bool connectIpc(const std::filesystem::path& path) {
        fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd < 0) return false;
        timeval tv{3, 0};
        ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        const std::string s = path.string();
        if (s.size() >= sizeof(addr.sun_path)) return false;
        std::strncpy(addr.sun_path, s.c_str(), sizeof(addr.sun_path) - 1);
        return ::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0;
    }

    bool send(std::string_view data) const {
        std::size_t total = 0;
        while (total < data.size()) {
            const ssize_t n = ::send(fd, data.data() + total, data.size() - total, MSG_NOSIGNAL);
            if (n <= 0) return false;
            total += static_cast<std::size_t>(n);
        }
        return true;
    }

    std::string receive(std::size_t max_bytes = 64 * 1024) const {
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

    std::string receiveIpcFrame() const {
        std::string out(HEADER_SIZE, '\0');
        std::size_t read = 0;
        while (read < HEADER_SIZE) {
            const ssize_t n = ::recv(fd, out.data() + read, HEADER_SIZE - read, 0);
            if (n <= 0) return {};
            read += static_cast<std::size_t>(n);
        }
        uint32_t len = 0;
        std::memcpy(&len, out.data() + 8, sizeof(len));
        while (out.size() < HEADER_SIZE + len) {
            char buf[4096];
            const std::size_t remaining = HEADER_SIZE + len - out.size();
            const ssize_t n = ::recv(fd, buf, std::min(sizeof(buf), remaining), 0);
            if (n <= 0) break;
            out.append(buf, static_cast<std::size_t>(n));
        }
        return out;
    }
};

std::vector<uint8_t> ipcFrame(OpCode op, const std::vector<uint8_t>& payload) {
    KIPCHeader header{};
    header.opcode = op;
    header.payload_len = static_cast<uint32_t>(payload.size());
    header.sequence_id = 99;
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

KLIB_TEST("security/acl_uid_rw_ro_and_clean_names") {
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

    const std::string uid = std::to_string(::getuid());
    {
        std::ofstream acl(env.tmp("acl.txt"));
        acl << "# test rules\n"
            << uid << " = permitted:rw, readonly:ro\n";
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

KLIB_TEST("security/sealed_acl_and_token_files") {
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

    const std::string uid = std::to_string(::getuid());
    fs::ConfigDocument acl_doc;
    acl_doc.kind = fs::ConfigKind::Acl;
    acl_doc.text = "# sealed ACL\n" + uid + " = permitted:rw, readonly:ro\n";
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
    http_doc.text = "KLIB_HTTP_TOKEN=" + http_token + "\n";
    const auto http_token_file = env.tmp("http.x");
    REQUIRE(fs::ConfigFile::writeFile(http_token_file, http_doc));

    const uint16_t http_port = klib::tests::freePort();
    REQUIRE(http_port != 0);
    auto http = Process::launch({KLIB_BIN_KHTTP,
                                 "--host", "127.0.0.1",
                                 "--port", std::to_string(http_port),
                                 "--socket", env.socket.string(),
                                 "--token-file", http_token_file.string()},
                                {"KLIB_HTTP_TOKEN="}, env.tmp("klib-http.log").string());
    REQUIRE(klib::tests::waitForPort(http_port, 4000));
    CHECK(httpRequest(http_port, "GET", "/v1/health").status == 401);
    auto res = httpRequest(http_port, "GET", "/v1/health", {bearer(http_token)});
    CHECK(res.status == 200);
    CHECK(res.body.find("\"ok\":true") != std::string::npos);
    http.stop();

    // Sealed Redis token file (env cleared so --token-file is the only source)
    const std::string redis_token(40, 'y');
    fs::ConfigDocument redis_doc;
    redis_doc.kind = fs::ConfigKind::Token;
    redis_doc.text = "KLIB_REDIS_TOKEN=" + redis_token + "\n";
    const auto redis_token_file = env.tmp("redis.x");
    REQUIRE(fs::ConfigFile::writeFile(redis_token_file, redis_doc));

    const uint16_t redis_port = klib::tests::freePort();
    REQUIRE(redis_port != 0);
    auto redis = Process::launch({KLIB_BIN_KREDIS,
                                  "--host", "127.0.0.1",
                                  "--port", std::to_string(redis_port),
                                  "--socket", env.socket.string(),
                                  "--vault", "sealed_sec",
                                  "--token-file", redis_token_file.string()},
                                 {"KLIB_REDIS_TOKEN="}, env.tmp("klib-redis.log").string());
    REQUIRE(klib::tests::waitForPort(redis_port, 4000));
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

    // Corrupted sealed token fails closed: klib-http refuses to start.
    std::vector<uint8_t> bad_bytes;
    REQUIRE(fs::ConfigFile::seal(http_doc, bad_bytes));
    bad_bytes.back() ^= 0xFF;
    const auto bad_token_file = env.tmp("bad.x");
    {
        std::ofstream out(bad_token_file, std::ios::binary);
        out.write(reinterpret_cast<const char*>(bad_bytes.data()),
                  static_cast<std::streamsize>(bad_bytes.size()));
    }
    const uint16_t bad_port = klib::tests::freePort();
    REQUIRE(bad_port != 0);
    auto bad_http = Process::launch({KLIB_BIN_KHTTP,
                                     "--host", "127.0.0.1",
                                     "--port", std::to_string(bad_port),
                                     "--socket", env.socket.string(),
                                     "--token-file", bad_token_file.string()},
                                    {"KLIB_HTTP_TOKEN="}, env.tmp("klib-http-bad.log").string());
    CHECK(bad_http.wait(3000) == 1);
}

KLIB_TEST("security/http_panel_login_and_headers") {
    SecurityEnv env("sec_http_panel");
    env.daemon = env.startDaemon();
    REQUIRE(env.daemon.pid > 0);

    const std::string token(40, 's');
    const uint16_t port = klib::tests::freePort();
    REQUIRE(port != 0);
    auto http = Process::launch({KLIB_BIN_KHTTP,
                                 "--host", "127.0.0.1",
                                 "--port", std::to_string(port),
                                 "--socket", env.socket.string()},
                                {"KLIB_HTTP_TOKEN=" + token}, env.tmp("klib-http.log").string());
    REQUIRE(klib::tests::waitForPort(port, 4000));

    // Unauthenticated: only login shell, no endpoints, version or token path
    auto res = httpRequest(port, "GET", "/");
    CHECK(res.status == 200);
    CHECK(res.body.find("login-form") != std::string::npos);
    CHECK(res.body.find("/v1/kv") == std::string::npos);
    CHECK(res.body.find("/etc/klibd/http.token") == std::string::npos);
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
    CHECK(res.headers.find("klib-http/2.4.0") == std::string::npos);

    // Login: wrong and correct token
    CHECK(httpRequest(port, "POST", "/ui/login", {bearer("wrong")}).status == 401);
    res = httpRequest(port, "POST", "/ui/login", {bearer(token)});
    CHECK(res.status == 200);
    const std::size_t cpos = res.headers.find("Set-Cookie: klib_session=");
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

KLIB_TEST("security/http_limit_parser_and_validation") {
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
    const uint16_t port = klib::tests::freePort();
    REQUIRE(port != 0);
    auto http = Process::launch({KLIB_BIN_KHTTP,
                                 "--host", "127.0.0.1",
                                 "--port", std::to_string(port),
                                 "--socket", env.socket.string()},
                                {"KLIB_HTTP_TOKEN=" + token}, env.tmp("klib-http.log").string());
    REQUIRE(klib::tests::waitForPort(port, 4000));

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

KLIB_TEST("security/redis_parser_limits_and_auth") {
    SecurityEnv env("sec_redis");
    env.daemon = env.startDaemon();
    REQUIRE(env.daemon.pid > 0);

    const std::string token(40, 'r');
    const uint16_t port = klib::tests::freePort();
    REQUIRE(port != 0);
    auto redis = Process::launch({KLIB_BIN_KREDIS,
                                  "--host", "127.0.0.1",
                                  "--port", std::to_string(port),
                                  "--socket", env.socket.string(),
                                  "--vault", "redis_sec"},
                                 {"KLIB_REDIS_TOKEN=" + token}, env.tmp("klib-redis.log").string());
    REQUIRE(klib::tests::waitForPort(port, 4000));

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

KLIB_TEST("security/ipc_validation_and_shutdown_with_clients") {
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
    CHECK(!std::filesystem::exists(env.socket));
}

#endif // !_WIN32
