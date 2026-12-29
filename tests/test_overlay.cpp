#ifndef _WIN32

#include "runner.hpp"
#include "test_process.hpp"
#include "test_temp.hpp"

#include "vork/db/overlay.hpp"
#include "vork/db/wal.hpp"
#include "vork/fs/inspector.hpp"
#include "vork/fs/vault.hpp"
#include "vork/ipc/client.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>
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

void seedBase(VorDB& base) {
    REQUIRE(base.putWithTimestamp("t", "a", std::string("base-a"), 100));
    REQUIRE(base.putWithTimestamp("t", "b", int64_t{2}, 200));
    REQUIRE(base.putWithTimestamp("t", "c", std::string("base-c"), 150));
    REQUIRE(base.putWithTimestamp("other", "x", std::string("base-x"), 120));
    REQUIRE(base.createTable("empty"));
}

std::string cellString(const VorCell& cell) {
    if (!std::holds_alternative<std::string>(cell)) return {};
    return std::get<std::string>(cell);
}

std::vector<std::string> keysOf(const std::vector<VorDB::QueryResult>& rows) {
    std::vector<std::string> keys;
    keys.reserve(rows.size());
    for (const auto& row : rows) keys.push_back(row.key);
    return keys;
}

std::string fileBytes(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    return std::string(std::istreambuf_iterator<char>(in), {});
}

struct OverlayEnv {
    TempDir tmp;
    std::filesystem::path socket;
    std::filesystem::path data;
    Process daemon;

    explicit OverlayEnv(const char* suffix)
        : tmp(suffix), socket(tmp("vortex.sock")), data(tmp("data")) {
        std::filesystem::create_directories(data);
    }

    Process startDaemon(const std::vector<std::string>& extra = {}) {
        std::vector<std::string> args{VORK_BIN_VORKD,
                                      "--socket", socket.string(),
                                      "--data-dir", data.string(),
                                      "--save-interval", "1"};
        args.insert(args.end(), extra.begin(), extra.end());
        auto p = Process::launch(args, {}, tmp("vorkd.log").string());
        if (!vork::tests::waitForSocket(socket, 4000)) p.stop();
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

VORK_TEST("overlay/engine_layered_reads_shadowing_and_queries") {
    VorDB base;
    seedBase(base);

    VorDB upper;
    REQUIRE(upper.putWithTimestamp("t", "b", int64_t{22}, 300));
    REQUIRE(upper.putWithTimestamp("t", "u", std::string("upper-u"), 250));
    REQUIRE(upper.createTable("local"));

    OverlayDB view(upper, base);
    VorCell cell;

    REQUIRE(view.get("t", "a", cell));
    CHECK(cellString(cell) == "base-a");
    REQUIRE(view.get("t", "b", cell));
    CHECK(std::get<int64_t>(cell) == 22);
    REQUIRE(view.get("t", "c", cell));
    CHECK(cellString(cell) == "base-c");
    REQUIRE(view.get("t", "u", cell));
    CHECK(cellString(cell) == "upper-u");

    CHECK(view.contains("a", "t"));
    CHECK(view.contains("b", "t"));
    CHECK(view.contains("u", "t"));
    CHECK(!view.contains("missing", "t"));
    CHECK(view.hasTable("t"));
    CHECK(view.hasTable("other"));
    CHECK(view.hasTable("empty"));
    CHECK(view.hasTable("local"));

    auto tables = view.tables();
    CHECK(tables == std::vector<std::string>({"empty", "local", "other", "t"}));
    auto keys = view.keys("t");
    CHECK(keys == std::vector<std::string>({"a", "b", "c", "u"}));
    CHECK(view.size("t") == 4);
    CHECK(view.totalRecords() == 5);

    auto all = view.scanRange("t", "", "", 0);
    CHECK(keysOf(all) == std::vector<std::string>({"a", "b", "c", "u"}));
    auto pref = view.scanPrefix("t", "b", 0);
    CHECK(keysOf(pref) == std::vector<std::string>({"b"}));
    auto range = view.scanRange("t", "b", "u", 0);
    CHECK(keysOf(range) == std::vector<std::string>({"b", "c"}));
    auto limited = view.scanPrefix("t", "", 2);
    CHECK(keysOf(limited) == std::vector<std::string>({"a", "b"}));

    auto recent = view.lastN("t", 3);
    CHECK(keysOf(recent) == std::vector<std::string>({"b", "u", "c"}));
    REQUIRE(recent.size() == 3);
    CHECK(recent[0].timestamp_ns == 300);
    CHECK(recent[1].timestamp_ns == 250);
    CHECK(recent[2].timestamp_ns == 150);
}

VORK_TEST("overlay/engine_key_table_tombstones_clear_and_materialize") {
    VorDB base;
    seedBase(base);

    VorDB upper;
    OverlayDB view(upper, base);
    VorCell cell;

    // Erasing a base key records a key tombstone and never falls back to base.
    REQUIRE(view.erase("t", "a"));
    CHECK(!view.get("t", "a", cell));
    CHECK(!view.contains("a", "t"));
    CHECK(view.lookup("t", "a", cell) == VorDB::LookupState::Tombstone);
    CHECK(!view.erase("t", "a"));
    CHECK(upper.tombstones("t").size() == 1);
    CHECK(base.contains("a", "t"));

    // A put clears the earlier tombstone.
    REQUIRE(view.put("t", "a", std::string("new-a")));
    REQUIRE(view.get("t", "a", cell));
    CHECK(cellString(cell) == "new-a");
    CHECK(upper.tombstones("t").empty());

    // Shadowed base key erasure removes upper active + records tombstone.
    REQUIRE(view.put("t", "b", int64_t{99}));
    REQUIRE(view.erase("t", "b"));
    CHECK(!view.get("t", "b", cell));
    CHECK(upper.tombstones("t").size() == 1);
    CHECK(!view.erase("t", "b"));

    // Table tombstone hides a base table; createTable revives as empty Detached.
    REQUIRE(view.dropTable("other"));
    CHECK(!view.hasTable("other"));
    CHECK(!view.get("other", "x", cell));
    auto visible_tables = view.tables();
    CHECK(std::find(visible_tables.begin(), visible_tables.end(), "other") ==
          visible_tables.end());
    CHECK(!view.dropTable("other"));
    REQUIRE(view.createTable("other"));
    CHECK(view.hasTable("other"));
    CHECK(view.keys("other").empty());
    CHECK(!view.get("other", "x", cell)); // detached: base keys stay hidden
    REQUIRE(view.put("other", "fresh", std::string("fresh-v")));
    REQUIRE(view.get("other", "fresh", cell));
    CHECK(cellString(cell) == "fresh-v");
    CHECK(base.contains("x", "other"));

    // Dropping a purely upper table removes it entirely (no tombstone).
    REQUIRE(view.createTable("local"));
    REQUIRE(view.put("local", "k", int64_t{1}));
    REQUIRE(view.dropTable("local"));
    CHECK(!view.hasTable("local"));
    CHECK(!upper.hasTable("local"));
    CHECK(!upper.isTableDeleted("local"));

    // Clear hides every base table; subsequent writes remain upper-only.
    VorDB base2;
    seedBase(base2);
    VorDB upper2;
    REQUIRE(upper2.put("t", "shadow", std::string("u")));
    OverlayDB view2(upper2, base2);
    view2.clear();
    CHECK(view2.tables().empty());
    CHECK(view2.totalRecords() == 0);
    CHECK(!view2.hasTable("t"));
    CHECK(!view2.get("t", "a", cell));
    REQUIRE(view2.put("t", "fresh", std::string("after-clear")));
    CHECK(view2.keys("t") == std::vector<std::string>({"fresh"}));
    CHECK(!view2.get("t", "a", cell));
    CHECK(view2.hasTable("t"));
    CHECK(!view2.hasTable("other"));

    // Materializing produces a clean VORDB002 snapshot with timestamps preserved.
    VorDB merged;
    view.materialize(merged);
    CHECK(!merged.hasOverlayMetadata());
    auto raw = merged.packDB();
    CHECK(std::memcmp(raw.data(), vault_format::MAGIC_V2.data(), 8) == 0);
    REQUIRE(merged.get("t", "a", cell));
    CHECK(cellString(cell) == "new-a");
    CHECK(!merged.get("t", "b", cell));
    REQUIRE(merged.get("t", "c", cell));
    CHECK(cellString(cell) == "base-c");
    CHECK(merged.get("other", "fresh", cell));
    CHECK(!merged.get("other", "x", cell));
    CHECK(merged.hasTable("empty"));
}

VORK_TEST("overlay/vordb003_and_overlay_wal_roundtrip") {
    VorDB base;
    seedBase(base);

    VorDB upper;
    REQUIRE(upper.putWithTimestamp("t", "b", int64_t{222}, 400));
    REQUIRE(upper.putWithTimestamp("t", "u", std::string("upper-u"), 500));
    REQUIRE(upper.markKeyTombstone("t", "a"));
    REQUIRE(upper.markTableDeleted("other"));
    REQUIRE(upper.hasOverlayMetadata());

    auto raw = upper.packDB();
    REQUIRE(raw.size() > vault_format::HEADER_SIZE);
    CHECK(std::memcmp(raw.data(), vault_format::MAGIC_V3.data(), 8) == 0);

    VorDB restored;
    REQUIRE(restored.unpackDB(raw));
    CHECK(restored.hasOverlayMetadata());
    CHECK(restored.tombstones("t").size() == 1);
    CHECK(restored.isTableDeleted("other"));

    OverlayDB view(restored, base);
    VorCell cell;
    CHECK(!view.get("t", "a", cell));
    REQUIRE(view.get("t", "b", cell));
    CHECK(std::get<int64_t>(cell) == 222);
    REQUIRE(view.get("t", "c", cell));
    CHECK(cellString(cell) == "base-c");
    CHECK(!view.hasTable("other"));
    CHECK(view.keys("t") == std::vector<std::string>({"b", "c", "u"}));

    VorDB merged;
    view.materialize(merged);
    CHECK(!merged.hasOverlayMetadata());
    auto merged_raw = merged.packDB();
    CHECK(std::memcmp(merged_raw.data(), vault_format::MAGIC_V2.data(), 8) == 0);
    CHECK(merged.totalRecords() == 3);
    CHECK(merged.hasTable("empty"));
    CHECK(!merged.hasTable("other"));
    auto rows = merged.scanRange("t", "", "", 0);
    REQUIRE(rows.size() == 3);
    bool saw_b = false;
    for (const auto& row : rows) {
        if (row.key == "b") {
            saw_b = true;
            CHECK(row.timestamp_ns == 400);
            CHECK(std::get<int64_t>(row.value) == 222);
        }
    }
    CHECK(saw_b);

    // WAL operations reconstruct tombstones in an upper layer on replay.
    TempDir tmp("overlay_wal");
    const auto wal_path = tmp("upper.w");
    {
        db::WriteAheadLog wal(wal_path, true);
        REQUIRE(wal.recordPut("t", "b", int64_t{222}));
        REQUIRE(wal.recordPut("t", "u", std::string("upper-u")));
        REQUIRE(wal.recordTombstoneKey("t", "a"));
        REQUIRE(wal.recordTombstoneTable("other"));
        wal.close();
    }
    VorDB replayed;
    CHECK(db::WriteAheadLog::replay(wal_path, replayed) == 4);
    OverlayDB wal_view(replayed, base);
    CHECK(!wal_view.get("t", "a", cell));
    CHECK(wal_view.get("t", "b", cell));
    CHECK(!wal_view.hasTable("other"));
    CHECK(wal_view.get("t", "c", cell));
}

VORK_TEST("overlay/daemon_persistence_and_readonly_base") {
    OverlayEnv env("overlay_daemon");
    VorDB base;
    seedBase(base);
    const auto base_path = env.data / "base.k";
    REQUIRE(fs::KFileVault::saveDB(base, base_path.string()));
    const std::string base_before = fileBytes(base_path);
    REQUIRE(!base_before.empty());

    env.daemon = env.startDaemon();
    REQUIRE(env.daemon.pid > 0);

    VorClient view("view", env.socket.string());
    REQUIRE(view.mountOverlay("view", "up", "base"));
    OverlayInfo info;
    REQUIRE(view.overlayInfo("view", info));
    CHECK(info.mounted);
    CHECK(info.view == "view");
    CHECK(info.upper == "up");
    CHECK(info.base == "base");

    // Direct access to base/upper names is denied while mounted.
    {
        VorClient base_client("base", env.socket.string());
        VorCell cell;
        CHECK(!base_client.get("t", "a", cell));
        CHECK(!base_client.put("t", "intrude", std::string("no")));
    }
    {
        VorClient upper_client("up", env.socket.string());
        CHECK(!upper_client.put("t", "intrude", std::string("no")));
    }

    VorCell cell;
    REQUIRE(view.get("t", "a", cell));
    CHECK(cellString(cell) == "base-a");
    CHECK(view.erase("t", "b")); // tombstone hides base key
    REQUIRE(view.put("t", "a", std::string("overlay-a")));
    REQUIRE(view.put("t", "upkey", int64_t{77}));
    CHECK(view.dropTable("other")); // table tombstone hides base table
    CHECK(!view.hasTable("other"));
    CHECK(!view.get("other", "x", cell));
    CHECK(!view.get("t", "b", cell));
    REQUIRE(view.get("t", "a", cell));
    CHECK(cellString(cell) == "overlay-a");

    REQUIRE(view.saveNow());
    CHECK(std::filesystem::exists(env.data / "up.k"));
    CHECK(std::filesystem::exists(env.data / "up.w"));
    CHECK(std::filesystem::file_size(env.data / "up.w") == 8);
    CHECK(fileBytes(env.data / "up.k").starts_with("VORDB003"));
    CHECK(fileBytes(base_path) == base_before);
    CHECK(!std::filesystem::exists(env.data / "base.w"));

    env.daemon.stop();

    // Restart with the startup overlay flag; tombstones persist in upper.
    env.daemon = env.startDaemon({"--overlay", "view:up:base"});
    REQUIRE(env.daemon.pid > 0);
    {
        VorClient restarted("view", env.socket.string());
        REQUIRE(restarted.overlayInfo("view", info));
        CHECK(info.mounted);
        CHECK(info.upper == "up");
        CHECK(info.base == "base");
        CHECK(!restarted.get("t", "b", cell));
        REQUIRE(restarted.get("t", "a", cell));
        CHECK(cellString(cell) == "overlay-a");
        REQUIRE(restarted.get("t", "c", cell));
        CHECK(cellString(cell) == "base-c");
        REQUIRE(restarted.get("t", "upkey", cell));
        CHECK(std::get<int64_t>(cell) == 77);
        CHECK(!restarted.hasTable("other"));
        CHECK(!restarted.get("other", "x", cell));
        CHECK(fileBytes(base_path) == base_before);
        CHECK(!std::filesystem::exists(env.data / "base.w"));

        REQUIRE(restarted.unmountOverlay("view"));
        REQUIRE(restarted.overlayInfo("view", info));
        CHECK(!info.mounted);
        CHECK(fileBytes(base_path) == base_before);
        CHECK(!std::filesystem::exists(env.data / "base.w"));
    }
    env.daemon.stop();
}

VORK_TEST("overlay/daemon_merge_modes_and_snapshots") {
    OverlayEnv env("overlay_merge");
    VorDB base;
    seedBase(base);
    const auto base_path = env.data / "base.k";
    REQUIRE(fs::KFileVault::saveDB(base, base_path.string()));
    const std::string base_before = fileBytes(base_path);

    env.daemon = env.startDaemon();
    REQUIRE(env.daemon.pid > 0);

    VorClient view("view", env.socket.string());
    REQUIRE(view.mountOverlay("view", "up", "base"));
    VorCell cell;
    REQUIRE(view.put("t", "a", std::string("merged-a")));
    REQUIRE(view.put("t", "z", int64_t{9}));
    CHECK(view.erase("t", "b"));
    CHECK(view.dropTable("other"));

    uint64_t records = 0;
    REQUIRE(view.mergeOverlay("view", "", &records));
    CHECK(records == 3); // t: a, c, z

    OverlayInfo info;
    REQUIRE(view.overlayInfo("view", info));
    CHECK(!info.mounted); // detached standalone view
    CHECK(fileBytes(base_path) == base_before);
    CHECK(!std::filesystem::exists(env.data / "base.w"));
    CHECK(std::filesystem::exists(env.data / "up.k"));
    CHECK(fileBytes(env.data / "up.k").starts_with("VORDB002"));
    CHECK(std::filesystem::file_size(env.data / "up.w") == 8);

    VorDB merged_upper;
    REQUIRE(fs::KFileVault::loadDB(merged_upper, (env.data / "up.k").string()));
    CHECK(!merged_upper.hasOverlayMetadata());
    CHECK(merged_upper.totalRecords() == 3);
    CHECK(!merged_upper.contains("b", "t"));
    CHECK(!merged_upper.hasTable("other"));
    REQUIRE(view.get("t", "a", cell));
    CHECK(cellString(cell) == "merged-a");
    REQUIRE(view.get("t", "z", cell));
    CHECK(std::get<int64_t>(cell) == 9);
    REQUIRE(view.get("t", "c", cell));
    CHECK(cellString(cell) == "base-c");

    // Named standalone snapshot: overlay remains mounted over untouched base.
    VorClient view2("view2", env.socket.string());
    REQUIRE(view2.mountOverlay("view2", "up2", "base"));
    CHECK(view2.erase("t", "c"));
    REQUIRE(view2.mergeOverlay("view2", "snap", &records));
    CHECK(records == 3); // t: a,b + other:x
    REQUIRE(view2.overlayInfo("view2", info));
    CHECK(info.mounted);
    CHECK(fileBytes(base_path) == base_before);
    CHECK(std::filesystem::exists(env.data / "snap.k"));
    CHECK(fileBytes(env.data / "snap.k").starts_with("VORDB002"));
    {
        VorClient snap("snap", env.socket.string());
        CHECK(!snap.get("t", "c", cell));
        REQUIRE(snap.get("t", "a", cell));
        CHECK(cellString(cell) == "base-a");
        REQUIRE(snap.get("other", "x", cell));
        CHECK(cellString(cell) == "base-x");
    }

    // Controlled base promotion: replace base atomically, clear upper, keep mounted.
    REQUIRE(view2.mergeOverlay("view2", "base", &records));
    CHECK(records == 3);
    REQUIRE(view2.overlayInfo("view2", info));
    CHECK(info.mounted);
    CHECK(fileBytes(base_path) != base_before);
    CHECK(fileBytes(base_path).starts_with("VORDB002"));
    REQUIRE(view2.get("t", "a", cell));
    CHECK(cellString(cell) == "base-a");
    REQUIRE(view2.get("other", "x", cell));
    CHECK(cellString(cell) == "base-x");
    CHECK(!view2.get("t", "c", cell));
    CHECK(std::filesystem::exists(env.data / "up2.k"));
    CHECK(fileBytes(env.data / "up2.k").starts_with("VORDB002"));

    env.daemon.stop();
}

VORK_TEST("overlay/cli_and_http_overlay_routes") {
    OverlayEnv env("overlay_cli_http");
    VorDB base;
    seedBase(base);
    REQUIRE(fs::KFileVault::saveDB(base, (env.data / "base.k").string()));
    VorDB base2;
    REQUIRE(base2.put("t", "hkey", std::string("from-base")));
    REQUIRE(fs::KFileVault::saveDB(base2, (env.data / "hbase.k").string()));
    const std::string base_before = fileBytes(env.data / "base.k");

    env.daemon = env.startDaemon();
    REQUIRE(env.daemon.pid > 0);

    const std::string bin = VORK_BIN_VORK_CLI;
    const std::vector<std::string> env_vars = {"VORK_SOCKET=" + env.socket.string(),
                                               "VORK_VAULT="};

    auto res = Process::run({bin, "overlay", "mount", "view", "up", "base"}, env_vars);
    CHECK(res.code == 0);
    CHECK(res.text.find("OK") != std::string::npos);

    res = Process::run({bin, "overlay", "status", "view"}, env_vars);
    CHECK(res.code == 0);
    CHECK(res.text.find("MOUNTED") != std::string::npos);
    CHECK(res.text.find("upper=up") != std::string::npos);
    CHECK(res.text.find("base=base") != std::string::npos);

    res = Process::run({bin, "put", "clikey", "clivalue", "--vault", "view", "--table", "t"},
                       env_vars);
    CHECK(res.code == 0);
    res = Process::run({bin, "get", "clikey", "--vault", "view", "--table", "t"}, env_vars);
    CHECK(res.code == 0);
    CHECK(res.text.find("clivalue") != std::string::npos);

    // CLI merge materializes then detaches the view.
    res = Process::run({bin, "overlay", "merge", "view"}, env_vars);
    CHECK(res.code == 0);
    CHECK(res.text.find("merged") != std::string::npos);
    res = Process::run({bin, "overlay", "status", "view"}, env_vars);
    CHECK(res.code == 0);
    CHECK(res.text.find("UNMOUNTED") != std::string::npos);
    CHECK(fileBytes(env.data / "base.k") == base_before);
    CHECK(!std::filesystem::exists(env.data / "base.w"));

    // CLI unmount path on a fresh view.
    res = Process::run({bin, "overlay", "mount", "view3", "up3", "base"}, env_vars);
    CHECK(res.code == 0);
    res = Process::run({bin, "overlay", "unmount", "view3"}, env_vars);
    CHECK(res.code == 0);
    CHECK(res.text.find("unmounted") != std::string::npos);
    res = Process::run({bin, "overlay", "status", "view3"}, env_vars);
    CHECK(res.code == 0);
    CHECK(res.text.find("UNMOUNTED") != std::string::npos);

    // HTTP overlay routes use Bearer auth and the existing IPC daemon.
    const uint16_t port = vork::tests::freePort();
    REQUIRE(port != 0);
    const std::string token = "vork_overlay_http_bearer_token_0123456789abcdef";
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

    auto r = httpRequest(port, "GET", "/v1/overlay/hview", token);
    CHECK(r.status == 200);
    CHECK(r.body.find("\"mounted\":false") != std::string::npos);

    r = httpRequest(port, "POST", "/v1/overlay/hview", token,
                    R"({"upper":"hup","base":"hbase"})");
    CHECK(r.status == 200);
    CHECK(r.body.find("\"mounted\":true") != std::string::npos);

    r = httpRequest(port, "GET", "/v1/overlay/hview", token);
    CHECK(r.status == 200);
    CHECK(r.body.find("\"upper\":\"hup\"") != std::string::npos);
    CHECK(r.body.find("\"base\":\"hbase\"") != std::string::npos);

    r = httpRequest(port, "PUT", "/v1/kv/t/hkey?vault=hview", token,
                    R"({"type":"string","value":"from-http-overlay"})");
    CHECK(r.status == 200);
    r = httpRequest(port, "GET", "/v1/kv/t/hkey?vault=hview", token);
    CHECK(r.status == 200);
    CHECK(r.body.find("\"value\":\"from-http-overlay\"") != std::string::npos);

    r = httpRequest(port, "POST", "/v1/overlay/hview/merge", token, R"({})");
    CHECK(r.status == 200);
    CHECK(r.body.find("\"merged\":true") != std::string::npos);
    CHECK(r.body.find("\"records\":1") != std::string::npos);
    r = httpRequest(port, "GET", "/v1/overlay/hview", token);
    CHECK(r.status == 200);
    CHECK(r.body.find("\"mounted\":false") != std::string::npos);
    r = httpRequest(port, "GET", "/v1/kv/t/hkey?vault=hview", token);
    CHECK(r.status == 200);
    CHECK(r.body.find("\"value\":\"from-http-overlay\"") != std::string::npos);

    http.stop();
    env.daemon.stop();
}

#endif // !_WIN32
