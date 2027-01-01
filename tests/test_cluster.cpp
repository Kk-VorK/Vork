#include "runner.hpp"
#include "test_process.hpp"
#include "test_temp.hpp"

#include "vork/cluster/replicator.hpp"
#include "vork/cluster/types.hpp"
#include "vork/core/platform.hpp"
#include "vork/ipc/client.hpp"
#include "vork/ipc/protocol.hpp"

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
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
using namespace vork::tests;
using namespace std::chrono_literals;

namespace {

constexpr std::string_view kClusterKeyA =
    "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
constexpr std::string_view kClusterKeyB =
    "fedcba9876543210fedcba9876543210fedcba9876543210fedcba9876543210";

template <typename Fn>
bool waitFor(Fn&& fn, int timeout_ms = 6000) {
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        if (fn()) return true;
        std::this_thread::sleep_for(20ms);
    }
    return fn();
}

std::vector<std::string> clusterEnvironment(const std::string& id,
                                            uint16_t port,
                                            const std::string& seeds,
                                            std::string_view key,
                                            const std::vector<std::string>& extra = {}) {
    std::vector<std::string> env = {
        "VORK_CLUSTER_ENABLED=true",
        "VORK_NODE_ID=" + id,
        "VORK_CLUSTER_BIND=127.0.0.1:" + std::to_string(port),
        "VORK_CLUSTER_ADVERTISE=127.0.0.1:" + std::to_string(port),
        "VORK_CLUSTER_KEY=" + std::string(key),
        "VORK_CLUSTER_HEARTBEAT_MS=50",
        "VORK_CLUSTER_SUSPECT_MS=200",
        "VORK_CLUSTER_DEAD_MS=700",
        "VORK_CLUSTER_QUEUE_MAX=64",
        "VORK_CLUSTER_SYNC_INTERVAL_MS=400"
    };
    if (!seeds.empty()) env.push_back("VORK_CLUSTER_SEEDS=" + seeds);
    for (const auto& entry : extra) env.push_back(entry);
    return env;
}

struct TestNode {
    std::string id;
    std::filesystem::path socket;
    std::filesystem::path data;
    uint16_t cluster_port{0};
    Process daemon;
};

struct ClusterHarness {
    TempDir tmp;
    std::vector<std::unique_ptr<TestNode>> nodes;

    explicit ClusterHarness(const char* suffix) : tmp(suffix) {}

    TestNode* startNode(const std::string& id,
                        const std::string& seeds,
                        std::string_view key = kClusterKeyA,
                        uint16_t port = 0,
                        const std::vector<std::string>& extra = {}) {
        auto node = std::make_unique<TestNode>();
        node->id = id;
        node->socket = tmp.path / (id + ".sock");
        node->data = tmp.path / (id + ".data");
        node->cluster_port = port != 0 ? port : freePort();
        const auto env = clusterEnvironment(id, node->cluster_port, seeds, key, extra);
        node->daemon = Process::launch(
            {VORK_BIN_VORKD, "--socket", node->socket.string(),
             "--data-dir", node->data.string(), "--save-interval", "1"},
            env, (tmp.path / (id + ".log")).string());
        if (!waitForSocket(node->socket, 4000) ||
            !waitForPort(node->cluster_port, 4000)) {
            node->daemon.stop();
            nodes.push_back(std::move(node));
            return nullptr;
        }
        TestNode* raw = node.get();
        nodes.push_back(std::move(node));
        return raw;
    }

    bool restartNode(TestNode* node,
                     const std::string& seeds,
                     std::string_view key = kClusterKeyA,
                     const std::vector<std::string>& extra = {}) {
        if (!node) return false;
        node->daemon.stop();
        std::error_code ec;
        std::filesystem::remove(node->socket, ec);
        const auto env =
            clusterEnvironment(node->id, node->cluster_port, seeds, key, extra);
        node->daemon = Process::launch(
            {VORK_BIN_VORKD, "--socket", node->socket.string(),
             "--data-dir", node->data.string(), "--save-interval", "1"},
            env, (tmp.path / (node->id + ".log")).string());
        return waitForSocket(node->socket, 4000) &&
               waitForPort(node->cluster_port, 4000);
    }
};

bool getString(VorClient& client,
               const std::string& table,
               const std::string& key,
               std::string& out) {
    VorCell cell;
    if (!client.get(table, key, cell)) return false;
    const auto* value = std::get_if<std::string>(&cell);
    if (!value) return false;
    out = *value;
    return true;
}

bool waitForString(VorClient& client,
                   const std::string& key,
                   const std::string& expected,
                   int timeout_ms = 6000) {
    return waitFor([&] {
        std::string value;
        return getString(client, "default", key, value) && value == expected;
    }, timeout_ms);
}

bool waitForMissing(VorClient& client,
                    const std::string& table,
                    const std::string& key,
                    int timeout_ms = 6000) {
    return waitFor([&] {
        VorCell cell;
        return !client.get(table, key, cell);
    }, timeout_ms);
}

bool waitForAlivePeers(VorClient& client, std::size_t count, int timeout_ms = 6000) {
    return waitFor([&] {
        cluster::ClusterStatusInfo status;
        return client.clusterStatus(status) && status.enabled &&
               status.alive_peers >= count;
    }, timeout_ms);
}

bool statusHasPeer(VorClient& client,
                   std::string_view peer_id,
                   cluster::PeerState expected) {
    cluster::ClusterStatusInfo status;
    if (!client.clusterStatus(status)) return false;
    for (const auto& peer : status.peers) {
        if (peer.node_id == peer_id && peer.state == expected) return true;
    }
    return false;
}

struct HttpReply {
    int status{-1};
    std::string body;
};

HttpReply httpRequest(uint16_t port,
                      std::string_view method,
                      std::string_view path,
                      std::string_view token = {}) {
    HttpReply reply;
    std::error_code ec;
    auto handle = platform::connect_tcp("127.0.0.1", port, &ec);
    if (!handle) return reply;
    const platform::SocketHandle fd = *handle;
    (void)platform::set_socket_timeouts(fd, 3000ms, 3000ms);

    std::string request = std::string(method) + " " + std::string(path) +
                          " HTTP/1.1\r\nHost: 127.0.0.1:" +
                          std::to_string(port) + "\r\nConnection: close\r\n";
    if (!token.empty()) {
        request += "Authorization: Bearer " + std::string(token) + "\r\n";
    }
    request += "\r\n";
    const auto request_bytes = std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(request.data()), request.size());
    if (!platform::send_all(fd, request_bytes)) {
        platform::close_socket(fd);
        return reply;
    }

    std::string raw;
    char buffer[4096];
    for (;;) {
        auto n = platform::recv_some(
            fd, std::span<std::uint8_t>(reinterpret_cast<std::uint8_t*>(buffer),
                                        sizeof(buffer)));
        if (!n || *n == 0) break;
        raw.append(buffer, *n);
    }
    platform::close_socket(fd);
    const std::size_t status_pos = raw.find("HTTP/1.1 ");
    if (status_pos != std::string::npos) {
        reply.status = std::atoi(raw.c_str() + status_pos + 9);
    }
    const std::size_t body_pos = raw.find("\r\n\r\n");
    if (body_pos != std::string::npos) {
        reply.body = raw.substr(body_pos + 4);
    }
    return reply;
}

} // namespace

VORK_TEST("cluster/two_node_discovery_replication_ttl_and_dead_detection") {
    ClusterHarness harness("cluster_two");
    const uint16_t port_a = freePort();
    REQUIRE(port_a != 0);
    TestNode* node_a = harness.startNode("node-a", "", kClusterKeyA, port_a);
    REQUIRE(node_a != nullptr);

    VorClient client_a("default", node_a->socket.string());
    REQUIRE(waitFor([&] { return client_a.ping(); }, 4000));
    cluster::ClusterStatusInfo initial;
    REQUIRE(client_a.clusterStatus(initial));
    CHECK(initial.enabled);
    CHECK(initial.node_id == "node-a");
    CHECK(initial.alive_peers == 0);
    CHECK(initial.heartbeat_ms == 50);
    CHECK(initial.suspect_timeout_ms == 200);
    CHECK(initial.dead_timeout_ms == 700);

    const std::string seeds = "127.0.0.1:" + std::to_string(port_a);
    TestNode* node_b = harness.startNode("node-b", seeds, kClusterKeyA);
    REQUIRE(node_b != nullptr);
    VorClient client_b("default", node_b->socket.string());
    REQUIRE(waitFor([&] { return client_b.ping(); }, 4000));

    REQUIRE(waitForAlivePeers(client_a, 1));
    REQUIRE(waitForAlivePeers(client_b, 1));
    CHECK(statusHasPeer(client_a, "node-b", cluster::PeerState::Alive));
    CHECK(statusHasPeer(client_b, "node-a", cluster::PeerState::Alive));

    // PUT propagates from A to B.
    REQUIRE(client_a.put("default", "alpha", std::string("from-a")));
    REQUIRE(waitForString(client_b, "alpha", "from-a"));

    // A newer write on B propagates back to A.
    REQUIRE(client_b.put("default", "alpha", std::string("from-b")));
    REQUIRE(waitForString(client_a, "alpha", "from-b"));

    // DEL propagates from A to B.
    REQUIRE(client_a.erase("default", "alpha"));
    REQUIRE(waitForMissing(client_b, "default", "alpha"));

    // TTL metadata keys replicate, and the purge/expiry cleanup propagates erases.
    REQUIRE(client_a.put("ttltable", "ttl-key", std::string("temporary")));
    REQUIRE(client_a.put("ttltable", "__ttl__:ttl-key", int64_t{123456}));
    REQUIRE(waitFor([&] {
        std::string value;
        VorCell ttl;
        return getString(client_b, "ttltable", "ttl-key", value) &&
               value == "temporary" && client_b.get("ttltable", "__ttl__:ttl-key", ttl);
    }));
    const auto purged = client_a.purgeBefore("ttltable",
                                             std::numeric_limits<int64_t>::max() / 2);
    CHECK(purged == 2);
    REQUIRE(waitForMissing(client_b, "ttltable", "ttl-key"));
    REQUIRE(waitForMissing(client_b, "ttltable", "__ttl__:ttl-key"));

    // Stopping a node is detected as DEAD after the configured timeout.
    node_b->daemon.stop();
    REQUIRE(waitFor([&] {
        return statusHasPeer(client_a, "node-b", cluster::PeerState::Dead);
    }, 6000));
    cluster::ClusterStatusInfo after_dead;
    REQUIRE(client_a.clusterStatus(after_dead));
    CHECK(after_dead.dead_peers >= 1);
    // Local writes remain non-blocking after peer death.
    REQUIRE(client_a.put("default", "after-dead", std::string("still-ok")));
    std::string local_value;
    CHECK(getString(client_a, "default", "after-dead", local_value));
}

VORK_TEST("cluster/three_node_gossip_and_deterministic_convergence") {
    ClusterHarness harness("cluster_three");
    const uint16_t port_a = freePort();
    REQUIRE(port_a != 0);
    TestNode* node_a = harness.startNode("node-a", "", kClusterKeyA, port_a);
    REQUIRE(node_a != nullptr);
    const std::string seeds = "127.0.0.1:" + std::to_string(port_a);
    TestNode* node_b = harness.startNode("node-b", seeds, kClusterKeyA);
    TestNode* node_c = harness.startNode("node-c", seeds, kClusterKeyA);
    REQUIRE(node_b != nullptr);
    REQUIRE(node_c != nullptr);

    VorClient client_a("default", node_a->socket.string());
    VorClient client_b("default", node_b->socket.string());
    VorClient client_c("default", node_c->socket.string());

    REQUIRE(waitForAlivePeers(client_a, 2));
    REQUIRE(waitForAlivePeers(client_b, 2));
    REQUIRE(waitForAlivePeers(client_c, 2));
    CHECK(statusHasPeer(client_a, "node-b", cluster::PeerState::Alive));
    CHECK(statusHasPeer(client_a, "node-c", cluster::PeerState::Alive));
    CHECK(statusHasPeer(client_b, "node-a", cluster::PeerState::Alive));
    CHECK(statusHasPeer(client_b, "node-c", cluster::PeerState::Alive));
    CHECK(statusHasPeer(client_c, "node-a", cluster::PeerState::Alive));
    CHECK(statusHasPeer(client_c, "node-b", cluster::PeerState::Alive));

    REQUIRE(client_c.put("default", "from-c", std::string("hello")));
    REQUIRE(waitForString(client_a, "from-c", "hello"));
    REQUIRE(waitForString(client_b, "from-c", "hello"));

    REQUIRE(client_a.erase("default", "from-c"));
    REQUIRE(waitForMissing(client_b, "default", "from-c"));
    REQUIRE(waitForMissing(client_c, "default", "from-c"));

    // Concurrent writes converge to the same deterministic LWW winner everywhere.
    REQUIRE(client_a.put("default", "conflict", std::string("from-a")));
    REQUIRE(client_c.put("default", "conflict", std::string("from-c")));
    std::string converged;
    REQUIRE(waitFor([&] {
        std::string a, b, c;
        if (!getString(client_a, "default", "conflict", a) ||
            !getString(client_b, "default", "conflict", b) ||
            !getString(client_c, "default", "conflict", c)) {
            return false;
        }
        if (a != b || b != c) return false;
        converged = a;
        return true;
    }, 8000));
    CHECK((converged == "from-a" || converged == "from-c"));

    // No echo loop after convergence.
    std::this_thread::sleep_for(200ms);
    std::string a, b, c;
    CHECK(getString(client_a, "default", "conflict", a));
    CHECK(getString(client_b, "default", "conflict", b));
    CHECK(getString(client_c, "default", "conflict", c));
    CHECK(a == converged);
    CHECK(b == converged);
    CHECK(c == converged);
}

VORK_TEST("cluster/invalid_key_and_mismatched_key_rejection") {
    ClusterHarness harness("cluster_keys");

    // A structurally invalid/short cluster key makes vorkd fail closed at startup.
    {
        const uint16_t port = freePort();
        REQUIRE(port != 0);
        const auto socket = harness.tmp.path / "invalid.sock";
        const auto data = harness.tmp.path / "invalid.data";
        auto env = clusterEnvironment("node-invalid", port, "", "short-key");
        const auto result = Process::run(
            {VORK_BIN_VORKD, "--socket", socket.string(), "--data-dir", data.string()},
            env);
        CHECK(result.code != 0);
        CHECK(result.text.find("VORK_CLUSTER_KEY") != std::string::npos);
    }

    // Different valid keys authenticate-fail: neither node joins the other.
    const uint16_t port_a = freePort();
    REQUIRE(port_a != 0);
    TestNode* node_a = harness.startNode("node-a", "", kClusterKeyA, port_a);
    REQUIRE(node_a != nullptr);
    const std::string seeds = "127.0.0.1:" + std::to_string(port_a);
    TestNode* node_b = harness.startNode("node-b", seeds, kClusterKeyB);
    REQUIRE(node_b != nullptr);
    VorClient client_a("default", node_a->socket.string());
    VorClient client_b("default", node_b->socket.string());
    REQUIRE(waitFor([&] { return client_a.ping() && client_b.ping(); }, 4000));

    std::this_thread::sleep_for(500ms);
    cluster::ClusterStatusInfo status_a, status_b;
    REQUIRE(client_a.clusterStatus(status_a));
    REQUIRE(client_b.clusterStatus(status_b));
    CHECK(status_a.enabled);
    CHECK(status_b.enabled);
    CHECK(status_a.alive_peers == 0);
    CHECK(status_b.alive_peers == 0);
    CHECK(status_a.peers.empty());
    CHECK(status_b.peers.empty());
}

VORK_TEST("cluster/status_ipc_cli_http_and_standalone_default") {
    ClusterHarness harness("cluster_status");

    // Standalone default: cluster disabled, no cluster listener required.
    auto standalone = std::make_unique<TestNode>();
    standalone->id = "standalone";
    standalone->socket = harness.tmp.path / "standalone.sock";
    standalone->data = harness.tmp.path / "standalone.data";
    standalone->daemon = Process::launch(
        {VORK_BIN_VORKD, "--socket", standalone->socket.string(),
         "--data-dir", standalone->data.string()},
        {}, (harness.tmp.path / "standalone.log").string());
    REQUIRE(waitForSocket(standalone->socket, 4000));
    VorClient standalone_client("default", standalone->socket.string());
    cluster::ClusterStatusInfo standalone_status;
    REQUIRE(standalone_client.clusterStatus(standalone_status));
    CHECK(!standalone_status.enabled);
    CHECK(standalone_status.node_id.empty());

    const auto cli_disabled = Process::run(
        {VORK_BIN_VORK_CLI, "cluster", "status", "--sock", standalone->socket.string()});
    CHECK(cli_disabled.code == 0);
    CHECK(cli_disabled.text.find("disabled") != std::string::npos);
    harness.nodes.push_back(std::move(standalone));

    // Enabled node: IPC data is rendered by CLI and authenticated HTTP.
    const uint16_t port = freePort();
    REQUIRE(port != 0);
    TestNode* node = harness.startNode("node-http", "", kClusterKeyA, port);
    REQUIRE(node != nullptr);
    const auto cli_enabled = Process::run(
        {VORK_BIN_VORK_CLI, "cluster", "status", "--sock", node->socket.string()});
    CHECK(cli_enabled.code == 0);
    CHECK(cli_enabled.text.find("enabled") != std::string::npos);
    CHECK(cli_enabled.text.find("node-http") != std::string::npos);
    CHECK(cli_enabled.text.find("Write quorum") != std::string::npos);
    CHECK(cli_enabled.text.find("Anti-entropy syncs") != std::string::npos);

    const auto cli_sync = Process::run(
        {VORK_BIN_VORK_CLI, "cluster", "sync", "--sock", node->socket.string()});
    CHECK(cli_sync.code == 0);
    CHECK(cli_sync.text.find("0 alive peer") != std::string::npos);

    const std::string token =
        "cluster-status-token-0123456789abcdef0123456789abcdef";
    const uint16_t http_port = freePort();
    REQUIRE(http_port != 0);
    Process http = Process::launch(
        {VORK_BIN_VORK_HTTP, "--host", "127.0.0.1", "--port",
         std::to_string(http_port), "--socket", node->socket.string()},
        {"VORK_HTTP_TOKEN=" + token},
        (harness.tmp.path / "http.log").string());
    REQUIRE(waitForPort(http_port, 4000));

    const auto unauthorized = httpRequest(http_port, "GET", "/v1/cluster/status");
    CHECK(unauthorized.status == 401);

    const auto authorized =
        httpRequest(http_port, "GET", "/v1/cluster/status", token);
    CHECK(authorized.status == 200);
    CHECK(authorized.body.find("\"ok\":true") != std::string::npos);
    CHECK(authorized.body.find("\"enabled\":true") != std::string::npos);
    CHECK(authorized.body.find("\"node_id\":\"node-http\"") != std::string::npos);
    CHECK(authorized.body.find("\"peers\":[") != std::string::npos);
    CHECK(authorized.body.find("\"write_mode\":\"async\"") != std::string::npos);
    CHECK(authorized.body.find("\"mutations_sent\":") != std::string::npos);
    CHECK(authorized.body.find("\"mutations_received\":") != std::string::npos);
    CHECK(authorized.body.find("\"conflicts_resolved\":") != std::string::npos);
    CHECK(authorized.body.find("\"anti_entropy_syncs\":") != std::string::npos);
    CHECK(authorized.body.find("\"replication_lag_ms\":") != std::string::npos);
    CHECK(authorized.body.find("\"ack_timeout_ms\":") != std::string::npos);

    const auto sync_unauthorized = httpRequest(http_port, "POST", "/v1/cluster/sync");
    CHECK(sync_unauthorized.status == 401);
    const auto sync_authorized =
        httpRequest(http_port, "POST", "/v1/cluster/sync", token);
    CHECK(sync_authorized.status == 200);
    CHECK(sync_authorized.body.find("\"sync\":true") != std::string::npos);
    http.stop();
}

VORK_TEST("cluster/anti_entropy_partition_reconnect_convergence") {
    ClusterHarness harness("cluster_partition");
    const uint16_t port_a = freePort();
    REQUIRE(port_a != 0);
    TestNode* node_a = harness.startNode("node-a", "", kClusterKeyA, port_a);
    REQUIRE(node_a != nullptr);
    const std::string seeds = "127.0.0.1:" + std::to_string(port_a);
    TestNode* node_b = harness.startNode("node-b", seeds, kClusterKeyA);
    REQUIRE(node_b != nullptr);

    VorClient client_a("default", node_a->socket.string());
    VorClient client_b("default", node_b->socket.string());
    REQUIRE(waitForAlivePeers(client_a, 1));
    REQUIRE(waitForAlivePeers(client_b, 1));

    // Seed state on both nodes before the partition.
    REQUIRE(client_a.put("default", "k-update", std::string("v1")));
    REQUIRE(client_a.put("default", "k-delete", std::string("d1")));
    REQUIRE(client_a.put("default", "k-stable", std::string("s1")));
    REQUIRE(waitForString(client_b, "k-update", "v1"));
    REQUIRE(waitForString(client_b, "k-delete", "d1"));
    REQUIRE(waitForString(client_b, "k-stable", "s1"));

    // Partition B by stopping it; A then updates, deletes and adds keys.
    node_b->daemon.stop();
    REQUIRE(waitFor([&] {
        return statusHasPeer(client_a, "node-b", cluster::PeerState::Dead);
    }, 6000));
    REQUIRE(client_a.put("default", "k-update", std::string("v2")));
    REQUIRE(client_a.erase("default", "k-delete"));
    REQUIRE(client_a.put("default", "k-new", std::string("n1")));

    // Reconnect B with its old persisted data (including the deleted key).
    REQUIRE(harness.restartNode(node_b, seeds, kClusterKeyA));
    VorClient client_b2("default", node_b->socket.string());
    REQUIRE(waitFor([&] { return client_b2.ping(); }, 4000));
    REQUIRE(waitFor([&] {
        return statusHasPeer(client_a, "node-b", cluster::PeerState::Alive);
    }, 8000));
    REQUIRE(waitForAlivePeers(client_b2, 1));

    // Manual anti-entropy trigger through the CLI works and reports the peer.
    const auto sync_cli = Process::run(
        {VORK_BIN_VORK_CLI, "cluster", "sync", "--sock", node_a->socket.string()});
    CHECK(sync_cli.code == 0);
    CHECK(sync_cli.text.find("1 alive peer") != std::string::npos);

    // Missed PUT, UPDATE and DEL all converge; the deleted key is not
    // resurrected from B's stale persisted copy.
    REQUIRE(waitForString(client_b2, "k-update", "v2", 8000));
    REQUIRE(waitForString(client_b2, "k-new", "n1", 8000));
    REQUIRE(waitForMissing(client_b2, "default", "k-delete", 8000));
    REQUIRE(waitForString(client_b2, "k-stable", "s1", 8000));

    std::string value;
    CHECK(getString(client_a, "default", "k-update", value) && value == "v2");
    VorCell removed{};
    CHECK(!client_a.get("default", "k-delete", removed));
    CHECK(getString(client_a, "default", "k-new", value) && value == "n1");

    cluster::ClusterStatusInfo status_a;
    REQUIRE(client_a.clusterStatus(status_a));
    CHECK(status_a.mutations_sent > 0);
    CHECK(status_a.anti_entropy_syncs > 0);
    CHECK(status_a.tracked_keys >= 3);
}

VORK_TEST("cluster/quorum_writes_majority_and_rejection") {
    ClusterHarness harness("cluster_quorum");
    const std::vector<std::string> quorum_env = {
        "VORK_CLUSTER_WRITE_QUORUM=majority",
        "VORK_CLUSTER_ACK_TIMEOUT_MS=600"
    };
    const uint16_t port_a = freePort();
    REQUIRE(port_a != 0);
    TestNode* node_a =
        harness.startNode("node-a", "", kClusterKeyA, port_a, quorum_env);
    REQUIRE(node_a != nullptr);
    const std::string seeds = "127.0.0.1:" + std::to_string(port_a);
    TestNode* node_b = harness.startNode("node-b", seeds, kClusterKeyA, 0, quorum_env);
    TestNode* node_c = harness.startNode("node-c", seeds, kClusterKeyA, 0, quorum_env);
    REQUIRE(node_b != nullptr);
    REQUIRE(node_c != nullptr);

    VorClient client_a("default", node_a->socket.string());
    VorClient client_b("default", node_b->socket.string());
    VorClient client_c("default", node_c->socket.string());
    REQUIRE(waitForAlivePeers(client_a, 2));
    REQUIRE(waitForAlivePeers(client_b, 2));
    REQUIRE(waitForAlivePeers(client_c, 2));

    cluster::ClusterStatusInfo status_a;
    REQUIRE(client_a.clusterStatus(status_a));
    CHECK(status_a.write_mode == "majority");
    CHECK(status_a.ack_timeout_ms == 600);

    // Majority (3 of 3) alive: quorum write succeeds and replicates.
    REQUIRE(client_a.put("default", "q1", std::string("v1")));
    REQUIRE(waitForString(client_b, "q1", "v1"));
    REQUIRE(waitForString(client_c, "q1", "v1"));

    // Concurrent writes still commit with a live majority and converge.
    REQUIRE(client_a.put("default", "race", std::string("from-a")));
    REQUIRE(client_c.put("default", "race", std::string("from-c")));
    std::string converged;
    REQUIRE(waitFor([&] {
        std::string a, b, c;
        if (!getString(client_a, "default", "race", a) ||
            !getString(client_b, "default", "race", b) ||
            !getString(client_c, "default", "race", c)) {
            return false;
        }
        if (a != b || b != c) return false;
        converged = a;
        return true;
    }, 8000));

    // Stop C: A+B remain a majority of the three known members.
    node_c->daemon.stop();
    REQUIRE(waitFor([&] {
        return statusHasPeer(client_a, "node-c", cluster::PeerState::Dead);
    }, 6000));
    REQUIRE(client_a.put("default", "q2", std::string("v2")));
    REQUIRE(waitForString(client_b, "q2", "v2"));

    cluster::ClusterStatusInfo status_b;
    REQUIRE(client_b.clusterStatus(status_b));
    CHECK(status_b.mutations_sent > 0 || status_b.mutations_received > 0);
    CHECK(status_b.mutations_received > 0);
    CHECK(status_b.anti_entropy_syncs > 0);
    CHECK(status_b.tracked_keys >= 2);
    CHECK(status_b.conflicts_resolved > 0);
    cluster::ClusterStatusInfo status_a_after;
    REQUIRE(client_a.clusterStatus(status_a_after));
    CHECK(status_a_after.mutations_sent > 0);

    // Stop B: only 1 of 3 is alive, so majority writes are rejected with a
    // clear error instead of silently succeeding.
    node_b->daemon.stop();
    REQUIRE(waitFor([&] {
        return statusHasPeer(client_a, "node-b", cluster::PeerState::Dead);
    }, 6000));
    CHECK(!client_a.put("default", "q3", std::string("v3")));
    CHECK(client_a.lastError().find("quorum") != std::string::npos);
}

VORK_TEST("cluster/tombstone_ttl_pruning_and_resurrection_guard") {
    int applied = 0;
    std::string applied_key;
    cluster::Replicator replicator(
        "node-a",
        cluster::WriteMode::Async,
        100ms,
        120ms,
        [&](const cluster::ReplicaMutation& mutation) {
            ++applied;
            applied_key = mutation.key;
            return true;
        },
        [] { return std::vector<std::string>{}; },
        [](std::string_view, std::span<const std::uint8_t>) { return true; });

    REQUIRE(replicator.recordLocalPut("default", "default", "ephemeral",
                                      VorCell{std::string("live")}));
    REQUIRE(replicator.recordLocalErase("default", "default", "ephemeral"));
    REQUIRE(replicator.trackedKeys() == 1); // erase tombstone retained

    // Build a remote PUT with an older HLC version: while the tombstone is
    // unexpired it must suppress resurrection.
    const auto makeStalePut = [&]() {
        ipc::BufferWriter w;
        w.writeU8(0x40); // kMsgMutation
        w.writeU64(0);   // ack id (no ACK expected from this peer)
        w.writeU8(static_cast<std::uint8_t>(cluster::ReplicaOp::Put));
        w.writeString("default");
        w.writeString("default");
        w.writeString("ephemeral");
        w.writeU64(1); // older physical_ns than local HLC
        w.writeU32(0);
        w.writeString("peer");
        w.writeCell(VorCell{std::string("stale-resurrect")});
        return std::move(w).extract();
    };
    const auto stale_frame = makeStalePut();

    CHECK(replicator.handleFrame("node-b", stale_frame));
    CHECK(applied == 0);
    CHECK(replicator.trackedKeys() == 1);

    // Periodic anti-entropy cycle before TTL keeps the tombstone.
    (void)replicator.triggerAntiEntropy();
    CHECK(replicator.trackedKeys() == 1);

    // Once TTL passes, the periodic cycle prunes the tombstone even with no
    // alive peers configured.
    REQUIRE(waitFor([&] {
        (void)replicator.triggerAntiEntropy();
        return replicator.trackedKeys() == 0;
    }, 2000));

    // With the tombstone pruned, the older PUT is now applied normally.
    CHECK(replicator.handleFrame("node-b", stale_frame));
    CHECK(applied == 1);
    CHECK(applied_key == "ephemeral");
    CHECK(replicator.trackedKeys() == 1);
}

VORK_TEST("cluster/tombstone_ttl_env_pruned_by_periodic_cycle") {
    ClusterHarness harness("cluster_tombstone_env");
    TestNode* node = harness.startNode(
        "node-tomb", "", kClusterKeyA, 0,
        {"VORK_CLUSTER_TOMBSTONE_TTL_MS=1000",
         "VORK_CLUSTER_SYNC_INTERVAL_MS=100"});
    REQUIRE(node != nullptr);
    VorClient client("default", node->socket.string());
    REQUIRE(waitFor([&] { return client.ping(); }, 4000));

    REQUIRE(client.put("default", "ephemeral", std::string("live")));
    REQUIRE(client.erase("default", "ephemeral"));
    cluster::ClusterStatusInfo status;
    REQUIRE(waitFor([&] {
        return client.clusterStatus(status) && status.tracked_keys == 1;
    }, 2000));

    // The periodic sync cycle prunes the expired tombstone even though this
    // single-node cluster has no alive peers to replicate to.
    REQUIRE(waitFor([&] {
        return client.clusterStatus(status) && status.tracked_keys == 0;
    }, 6000));
}
