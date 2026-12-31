#include "runner.hpp"
#include "test_process.hpp"
#include "test_temp.hpp"

#include "vork/core/platform.hpp"
#include "vork/fs/inspector.hpp"
#include "vork/fs/vault.hpp"
#include "vork/ipc/client.hpp"
#include "vork/storage/backup.hpp"
#include "vork/storage/master_key.hpp"

#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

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

const std::string kOldKeyHex = std::string(32, '1') + std::string(32, 'a');
const std::string kNewKeyHex = std::string(32, '2') + std::string(32, 'b');

std::string jsonStringField(std::string_view json, std::string_view key) {
    const std::string needle = "\"" + std::string(key) + "\"";
    const auto pos = json.find(needle);
    if (pos == std::string::npos) return {};
    auto p = pos + needle.size();
    while (p < json.size() && std::isspace(static_cast<unsigned char>(json[p]))) ++p;
    if (p >= json.size() || json[p] != ':') return {};
    ++p;
    while (p < json.size() && std::isspace(static_cast<unsigned char>(json[p]))) ++p;
    if (p >= json.size() || json[p] != '"') return {};
    ++p;
    std::string out;
    while (p < json.size()) {
        const char c = json[p++];
        if (c == '"') break;
        if (c == '\\' && p < json.size()) {
            const char esc = json[p++];
            if (esc == 'n') out.push_back('\n');
            else if (esc == 't') out.push_back('\t');
            else if (esc == 'r') out.push_back('\r');
            else out.push_back(esc);
        } else {
            out.push_back(c);
        }
    }
    return out;
}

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
    std::error_code ec;
    auto handle = platform::connect_tcp("127.0.0.1", port, &ec);
    if (!handle) return res;
    const platform::SocketHandle fd = *handle;
    (void)platform::set_socket_timeouts(fd, std::chrono::milliseconds(3000),
                                        std::chrono::milliseconds(3000));
    std::string req = std::string(method) + " " + std::string(path) + " HTTP/1.1\r\n"
                      + "Host: 127.0.0.1:" + std::to_string(port) + "\r\n"
                      + "Connection: close\r\n";
    if (!token.empty()) req += "Authorization: Bearer " + std::string(token) + "\r\n";
    if (!body.empty()) {
        req += "Content-Type: application/json\r\n";
        req += "Content-Length: " + std::to_string(body.size()) + "\r\n";
    }
    req += "\r\n";
    req.append(body);
    if (!platform::send_all(fd,
                            std::span<const std::uint8_t>(
                                reinterpret_cast<const std::uint8_t*>(req.data()),
                                req.size()))) {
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
    if (sep != std::string::npos) res.body = raw.substr(sep + 4);
    return res;
}

std::string readFile(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    return std::string(std::istreambuf_iterator<char>(in), {});
}

void writeKeyFile(const std::filesystem::path& path, const std::string& key) {
    std::ofstream out(path, std::ios::trunc);
    out << "VORK_MASTER_KEY=" << key << "\n";
}

} // namespace

VORK_TEST("ops/verify_manifest_corruption_and_truncation") {
    TempDir tmp("ops_verify");
    auto key = storage::parseMasterKey(kOldKeyHex);
    REQUIRE(key.has_value());

    VorDB db;
    REQUIRE(db.putWithTimestamp("t", "a", std::string("alpha"), 100));
    REQUIRE(db.putWithTimestamp("t", "b", int64_t{42}, 200));
    REQUIRE(db.putWithTimestamp("other", "x", std::string("x"), 300));

    const auto vault_path = std::filesystem::path(tmp("vault.k"));
    REQUIRE(fs::KFileVault::saveDB(db, vault_path.string(), &*key));
    const auto bytes = readFile(vault_path);
    REQUIRE(bytes.size() > 80);
    CHECK(bytes.rfind("VORDB004", 0) == 0);

    storage::BackupOptions options;
    options.output_path = tmp("backup.k");
    storage::BackupResult backup;
    std::string error;
    REQUIRE(storage::writeBackupPayload(
        std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(bytes.data()),
                                      bytes.size()),
        "default", options.output_path, &*key, backup, options, &error));
    CHECK(backup.ok);
    CHECK(backup.manifest.table_count == 2);
    CHECK(backup.manifest.key_count == 3);
    CHECK(backup.manifest.encrypted);
    CHECK(!backup.manifest.sha256.empty());
    CHECK(!backup.manifest_path.empty());
    CHECK(std::filesystem::exists(backup.manifest_path));

    storage::VerifyResult verify;
    CHECK(storage::verifyBackupFile(backup.path, &*key, verify, &error));
    CHECK(verify.ok);
    CHECK(verify.manifest_ok);
    CHECK(verify.manifest_present);
    CHECK(verify.encrypted);
    CHECK(verify.table_count == 2);
    CHECK(verify.key_count == 3);

    // Wrong key is rejected.
    const auto other_key = storage::parseMasterKey(kNewKeyHex);
    REQUIRE(other_key.has_value());
    storage::VerifyResult bad_key;
    CHECK(!storage::verifyBackupFile(backup.path, &*other_key, bad_key, &error));
    CHECK(!bad_key.ok);

    // Corrupt payload byte is detected through checksum/authentication.
    const auto corrupt_path = std::filesystem::path(tmp("corrupt.k"));
    {
        std::string corrupt = bytes;
        corrupt[corrupt.size() / 2] ^= 0x5A;
        std::ofstream out(corrupt_path, std::ios::binary | std::ios::trunc);
        out.write(corrupt.data(), static_cast<std::streamsize>(corrupt.size()));
    }
    storage::VerifyResult corrupt;
    CHECK(!storage::verifyBackupFile(corrupt_path.string(), &*key, corrupt, &error));
    CHECK(!corrupt.ok);

    // Truncated file is rejected.
    const auto truncated_path = std::filesystem::path(tmp("truncated.k"));
    {
        std::ofstream out(truncated_path, std::ios::binary | std::ios::trunc);
        out.write(bytes.data(), 40);
    }
    storage::VerifyResult truncated;
    CHECK(!storage::verifyBackupFile(truncated_path.string(), &*key, truncated, &error));
    CHECK(!truncated.ok);

    // Legacy unencrypted vault also verifies without a key.
    const auto legacy_path = std::filesystem::path(tmp("legacy.k"));
    REQUIRE(fs::KFileVault::saveDB(db, legacy_path.string()));
    storage::VerifyResult legacy;
    CHECK(storage::verifyBackupFile(legacy_path.string(), nullptr, legacy, &error));
    CHECK(legacy.ok);
    CHECK(!legacy.encrypted);

    key->clear();
}

VORK_TEST("ops/hot_backup_rekey_metrics_end_to_end") {
    TempDir tmp("ops_e2e");
    const auto socket = vork::tests::ipcEndpoint(tmp);
    const auto data = std::filesystem::path(tmp("data"));
    std::filesystem::create_directories(data);
    const auto key1_path = std::filesystem::path(tmp("key1.txt"));
    const auto key2_path = std::filesystem::path(tmp("key2.txt"));
    writeKeyFile(key1_path, kOldKeyHex);
    writeKeyFile(key2_path, kNewKeyHex);

    Process daemon = Process::launch(
        {VORK_BIN_VORKD, "--socket", socket.string(), "--data-dir", data.string(),
         "--save-interval", "1", "--master-key-file", key1_path.string()},
        {}, tmp("vorkd.log").string());
    REQUIRE(vork::tests::waitForSocket(socket, 5000));

    VorClient client("default", socket.string());
    auto verify_key = storage::parseMasterKey(kOldKeyHex);
    REQUIRE(verify_key.has_value());
    for (int i = 0; i < 120; ++i) {
        REQUIRE(client.put("t", "seed-" + std::to_string(i),
                           "value-" + std::to_string(i)));
    }

    // Hot backup while another client keeps writing: concurrent writers must
    // not be blocked by the online snapshot and every backup must verify.
    std::atomic<bool> stop_writer{false};
    std::atomic<int> writes{0};
    std::thread writer([&]() {
        VorClient w("default", socket.string());
        int i = 0;
        while (!stop_writer.load(std::memory_order_relaxed)) {
            if (w.put("t", "hot-" + std::to_string(i % 20), "v" + std::to_string(i))) {
                writes.fetch_add(1, std::memory_order_relaxed);
            }
            ++i;
        }
    });

    for (int round = 0; round < 3; ++round) {
        std::string json;
        const std::string round_path =
            tmp(("hot-backup-" + std::to_string(round) + ".k").c_str());
        REQUIRE(client.backup(json, round_path));
        CHECK(json.rfind("{\"ok\":true", 0) == 0);
        CHECK(json.find("\"manifest_path\"") != std::string::npos);
        CHECK(std::filesystem::exists(round_path));
        CHECK(std::filesystem::exists(round_path + ".manifest.json"));
        storage::VerifyResult vr;
        std::string err;
        CHECK(storage::verifyBackupFile(round_path, &*verify_key, vr, &err));
        CHECK(vr.ok);
        CHECK(vr.manifest_ok);
    }
    stop_writer.store(true, std::memory_order_relaxed);
    writer.join();
    CHECK(writes.load() > 0);

    // HTTP server for admin endpoints and metrics.
    const std::string token = "ops-backups-token-0123456789abcdef0123456789abcdef";
    const uint16_t port = vork::tests::freePort();
    REQUIRE(port != 0);
    Process http = Process::launch(
        {VORK_BIN_VORK_HTTP, "--host", "127.0.0.1", "--port", std::to_string(port),
         "--socket", socket.string()},
        {"VORK_HTTP_TOKEN=" + token}, tmp("http.log").string());
    REQUIRE(vork::tests::waitForPort(port, 5000));

    // HTTP traffic across kv endpoints.
    for (int i = 0; i < 25; ++i) {
        const auto put = httpRequest(port, "POST", "/v1/kv/t/put", token,
                                     "{\"type\":\"string\",\"value\":\"http-" +
                                         std::to_string(i) + "\"}");
        (void)put;
        const auto get = httpRequest(port, "GET", "/v1/kv/t/seed-" + std::to_string(i), token);
        CHECK(get.status == 200);
    }

    // HTTP backup + verify.
    const std::string http_backup = tmp("http-backup.k");
    const auto hb = httpRequest(port, "POST", "/v1/admin/backup", token,
                                "{\"path\":\"" + http_backup + "\"}");
    CHECK(hb.status == 200);
    CHECK(hb.body.find("\"ok\":true") != std::string::npos);
    const auto hv = httpRequest(port, "POST", "/v1/admin/backup/verify", token,
                                "{\"path\":\"" + http_backup + "\"}");
    CHECK(hv.status == 200);
    CHECK(hv.body.find("\"ok\":true") != std::string::npos);

    // Metrics JSON and Prometheus exposition.
    const auto mj = httpRequest(port, "GET", "/v1/metrics", token);
    CHECK(mj.status == 200);
    CHECK(mj.body.find("\"ipc\"") != std::string::npos);
    CHECK(mj.body.find("\"http\"") != std::string::npos);
    CHECK(mj.body.find("\"PUT\"") != std::string::npos);
    CHECK(mj.body.find("\"GET\"") != std::string::npos);
    CHECK(mj.body.find("\"/v1/kv/*\"") != std::string::npos);
    CHECK(mj.body.find("\"p50_us\"") != std::string::npos);
    CHECK(mj.body.find("\"p95_us\"") != std::string::npos);
    CHECK(mj.body.find("\"p99_us\"") != std::string::npos);
    const auto prom = httpRequest(port, "GET", "/v1/metrics?format=prometheus", token);
    CHECK(prom.status == 200);
    CHECK(prom.body.find("vork_ipc_requests_total") != std::string::npos);
    CHECK(prom.body.find("vork_http_request_duration_microseconds") != std::string::npos);
    CHECK(prom.body.find("quantile=\"0.95\"") != std::string::npos);
    CHECK(prom.body.find("quantile=\"0.99\"") != std::string::npos);

    // IPC metrics expose per-operation percentiles.
    RemoteMetrics metrics;
    REQUIRE(client.metrics(metrics));
    bool found_put = false;
    bool found_get = false;
    for (const auto& m : metrics.ipc) {
        if (m.requests > 0) {
            CHECK(m.mean_us > 0);
            CHECK(m.p50_us > 0);
            CHECK(m.p50_us <= m.p95_us);
            CHECK(m.p95_us <= m.p99_us);
            CHECK(m.p99_us <= m.max_us);
        }
        if (m.name == "PUT") found_put = true;
        if (m.name == "GET") found_get = true;
    }
    CHECK(found_put);
    CHECK(found_get);

    // CLI latency stats path.
    const auto cli_stats = Process::run(
        {VORK_BIN_VORK_CLI, "stats", "--latency", "--sock", socket.string()});
    CHECK(cli_stats.code == 0);
    CHECK(cli_stats.text.find("PUT") != std::string::npos);
    CHECK(cli_stats.text.find("p50") != std::string::npos);

    // Hot rekey with a safety backup.
    const std::string safety_path = tmp("pre-rekey-safety.k");
    std::string rekey_json;
    REQUIRE(client.rekey(rekey_json, kNewKeyHex, kOldKeyHex, safety_path));
    CHECK(rekey_json.rfind("{\"ok\":true", 0) == 0);
    CHECK(jsonStringField(rekey_json, "new_fingerprint").size() == 64);
    CHECK(std::filesystem::exists(safety_path));
    CHECK(std::filesystem::exists(safety_path + ".manifest.json"));

    const auto active_vault = data / "default.k";
    REQUIRE(std::filesystem::exists(active_vault));
    auto old_key = storage::parseMasterKey(kOldKeyHex);
    auto new_key = storage::parseMasterKey(kNewKeyHex);
    REQUIRE(old_key.has_value());
    REQUIRE(new_key.has_value());

    VorDB reloaded;
    CHECK(!fs::KFileVault::loadDB(reloaded, active_vault.string(), &*old_key));
    REQUIRE(fs::KFileVault::loadDB(reloaded, active_vault.string(), &*new_key));
    for (int i = 0; i < 120; ++i) {
        VorCell cell;
        REQUIRE(reloaded.get("t", "seed-" + std::to_string(i), cell));
        CHECK(std::get<std::string>(cell) == "value-" + std::to_string(i));
    }

    storage::VerifyResult old_verify, new_verify;
    std::string err;
    CHECK(!storage::verifyBackupFile(active_vault.string(), &*old_key, old_verify, &err));
    CHECK(storage::verifyBackupFile(active_vault.string(), &*new_key, new_verify, &err));
    CHECK(new_verify.ok);

    http.stop();
    daemon.stop();

    // Restart with the new key: 100% of the data is readable; the old key is
    // rejected at load time.
    Process old_daemon = Process::launch(
        {VORK_BIN_VORKD, "--socket", socket.string(), "--data-dir", data.string(),
         "--save-interval", "1", "--master-key-file", key1_path.string()},
        {}, tmp("vorkd-old.log").string());
    REQUIRE(vork::tests::waitForSocket(socket, 5000));
    VorClient old_client("default", socket.string());
    VorCell missing;
    CHECK(!old_client.get("t", "seed-0", missing));
    old_daemon.stop();

    Process new_daemon = Process::launch(
        {VORK_BIN_VORKD, "--socket", socket.string(), "--data-dir", data.string(),
         "--save-interval", "1", "--master-key-file", key2_path.string()},
        {}, tmp("vorkd-new.log").string());
    REQUIRE(vork::tests::waitForSocket(socket, 5000));
    VorClient new_client("default", socket.string());
    for (int i = 0; i < 120; ++i) {
        VorCell cell;
        const bool ok = new_client.get("t", "seed-" + std::to_string(i), cell);
        REQUIRE(ok);
        CHECK(std::get<std::string>(cell) == "value-" + std::to_string(i));
    }
    new_daemon.stop();
    old_key->clear();
    new_key->clear();
}
