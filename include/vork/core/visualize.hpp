#pragma once

#include "platform.hpp"
#include "../ipc/client.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#if defined(VORK_ENABLE_MATH) && defined(VORK_ENABLE_RAYLIB)
#include <raylib.h>
#endif

namespace vork::viz {

struct Options {
    std::string socket_path;
    std::string url;
    std::string nodes;
    std::string token;
    std::chrono::milliseconds interval{1000};
    bool once{false};
    bool use_socket{false};
};

namespace detail {

struct ParsedUrl {
    std::string host;
    std::uint16_t port{80};
    std::string base_path;
};

inline std::optional<ParsedUrl> parseUrl(std::string_view url) {
    if (url.rfind("http://", 0) == 0) url.remove_prefix(7);
    else if (url.rfind("https://", 0) == 0) return std::nullopt;
    const auto slash = url.find('/');
    std::string authority(url.substr(0, slash));
    std::string base = slash == std::string_view::npos
                           ? std::string()
                           : std::string(url.substr(slash));
    if (!base.empty() && base.back() == '/') base.pop_back();
    std::string host = authority;
    std::uint16_t port = 80;
    const auto colon = authority.rfind(':');
    if (colon != std::string::npos) {
        host = authority.substr(0, colon);
        std::string_view port_sv = authority.substr(colon + 1);
        unsigned value = 0;
        const auto [fin, ec] = std::from_chars(port_sv.data(),
                                               port_sv.data() + port_sv.size(), value);
        if (ec != std::errc{} || fin != port_sv.data() + port_sv.size() ||
            value == 0 || value > 65535) {
            return std::nullopt;
        }
        port = static_cast<std::uint16_t>(value);
    }
    if (host.empty()) return std::nullopt;
    if (host == "localhost") host = "127.0.0.1";
    return ParsedUrl{std::move(host), port, std::move(base)};
}

inline bool httpGet(const std::string& url,
                    const std::string& path,
                    const std::string& token,
                    std::string& body,
                    std::string& error) {
    const auto parsed = parseUrl(url);
    if (!parsed) {
        error = "invalid http URL (expected http://host:port)";
        return false;
    }
    auto fd = platform::connect_tcp(parsed->host, parsed->port);
    if (!fd) {
        error = "connection failed";
        return false;
    }
    (void)platform::set_socket_timeouts(*fd, std::chrono::seconds(2),
                                        std::chrono::seconds(2));
    std::ostringstream req;
    req << "GET " << parsed->base_path << path << " HTTP/1.1\r\n"
        << "Host: " << parsed->host << ":" << parsed->port << "\r\n"
        << "Connection: close\r\n";
    if (!token.empty()) req << "Authorization: Bearer " << token << "\r\n";
    req << "\r\n";
    const std::string text = req.str();
    if (!platform::send_all(*fd, std::span<const std::uint8_t>(
                                    reinterpret_cast<const std::uint8_t*>(text.data()),
                                    text.size()))) {
        platform::close_socket(*fd);
        error = "send failed";
        return false;
    }
    std::string raw;
    std::array<std::uint8_t, 4096> buf{};
    while (true) {
        auto n = platform::recv_some(*fd, buf);
        if (!n) break;
        if (*n == 0) break;
        raw.append(reinterpret_cast<const char*>(buf.data()), *n);
        if (raw.size() > 4 * 1024 * 1024) break;
    }
    platform::close_socket(*fd);
    const auto header_end = raw.find("\r\n\r\n");
    if (header_end == std::string::npos) {
        error = "malformed HTTP response";
        return false;
    }
    const auto first_line_end = raw.find("\r\n");
    const std::string_view status_line(raw.data(),
                                       first_line_end == std::string::npos
                                           ? raw.size()
                                           : first_line_end);
    const auto sp1 = status_line.find(' ');
    if (sp1 == std::string_view::npos || sp1 + 4 > status_line.size()) {
        error = "missing HTTP status";
        return false;
    }
    int status = 0;
    const auto [fin, ec] = std::from_chars(status_line.data() + sp1 + 1,
                                           status_line.data() + sp1 + 4, status);
    if (ec != std::errc{} || fin != status_line.data() + sp1 + 4) {
        error = "invalid HTTP status";
        return false;
    }
    body = raw.substr(header_end + 4);
    if (status < 200 || status >= 300) {
        error = "HTTP " + std::to_string(status);
        return false;
    }
    return true;
}

inline std::string jsonFieldRaw(std::string_view json, std::string_view key) {
    const std::string needle = "\"" + std::string(key) + "\"";
    const auto pos = json.find(needle);
    if (pos == std::string_view::npos) return {};
    auto p = pos + needle.size();
    while (p < json.size() && std::isspace(static_cast<unsigned char>(json[p]))) ++p;
    if (p >= json.size() || json[p] != ':') return {};
    ++p;
    while (p < json.size() && std::isspace(static_cast<unsigned char>(json[p]))) ++p;
    if (p >= json.size()) return {};
    if (json[p] == '"') {
        ++p;
        std::string value;
        while (p < json.size()) {
            const char c = json[p++];
            if (c == '"') break;
            if (c == '\\' && p < json.size()) {
                const char esc = json[p++];
                if (esc == 'n') value.push_back('\n');
                else if (esc == 't') value.push_back('\t');
                else if (esc == 'r') value.push_back('\r');
                else value.push_back(esc);
            } else {
                value.push_back(c);
            }
        }
        return value;
    }
    std::size_t end = p;
    while (end < json.size() && json[end] != ',' && json[end] != '}' &&
           !std::isspace(static_cast<unsigned char>(json[end]))) {
        ++end;
    }
    return std::string(json.substr(p, end - p));
}

inline std::string jsonRawContainer(std::string_view json, std::string_view key) {
    const std::string needle = "\"" + std::string(key) + "\"";
    auto pos = json.find(needle);
    if (pos == std::string_view::npos) return {};
    pos = json.find('[', pos);
    if (pos == std::string_view::npos) return {};
    int depth = 0;
    bool in_str = false;
    for (std::size_t i = pos; i < json.size(); ++i) {
        const char c = json[i];
        if (in_str) {
            if (c == '\\') { ++i; continue; }
            if (c == '"') in_str = false;
            continue;
        }
        if (c == '"') in_str = true;
        else if (c == '[') ++depth;
        else if (c == ']') {
            --depth;
            if (depth == 0) return std::string(json.substr(pos, i - pos + 1));
        }
    }
    return {};
}

struct MetricRow {
    std::string name;
    std::string requests;
    std::string errors;
    std::string p50;
    std::string p95;
    std::string p99;
};

inline std::vector<MetricRow> parseMetricSection(std::string_view json,
                                                 std::string_view section) {
    std::vector<MetricRow> rows;
    const std::string needle = "\"" + std::string(section) + "\":{";
    auto pos = json.find(needle);
    if (pos == std::string_view::npos) return rows;
    pos += needle.size();
    while (pos < json.size()) {
        while (pos < json.size() &&
               (std::isspace(static_cast<unsigned char>(json[pos])) || json[pos] == ',')) {
            ++pos;
        }
        if (pos >= json.size() || json[pos] == '}') break;
        if (json[pos] != '"') break;
        const auto name_start = pos + 1;
        const auto name_end = json.find('"', name_start);
        if (name_end == std::string_view::npos) break;
        const std::string name(json.substr(name_start, name_end - name_start));
        pos = json.find('{', name_end);
        if (pos == std::string_view::npos) break;
        const auto obj_end = json.find('}', pos);
        if (obj_end == std::string_view::npos) break;
        const std::string_view obj = json.substr(pos, obj_end - pos + 1);
        rows.push_back(MetricRow{
            name,
            jsonFieldRaw(obj, "requests"),
            jsonFieldRaw(obj, "errors"),
            jsonFieldRaw(obj, "p50_us"),
            jsonFieldRaw(obj, "p95_us"),
            jsonFieldRaw(obj, "p99_us")});
        pos = obj_end + 1;
    }
    return rows;
}

struct Snapshot {
    std::string url;
    bool reachable{false};
    std::string error;
    std::string stats;
    std::string cluster;
    std::string metrics;
};

inline Snapshot captureHttp(const std::string& url, const std::string& token) {
    Snapshot snap;
    snap.url = url;
    std::string error;
    if (!httpGet(url, "/v1/metrics", token, snap.metrics, error)) {
        snap.error = error;
        return snap;
    }
    (void)httpGet(url, "/v1/stats", token, snap.stats, error);
    (void)httpGet(url, "/v1/cluster/status", token, snap.cluster, error);
    snap.reachable = true;
    return snap;
}

inline Snapshot captureSocket(const std::string& socket_path,
                              const std::string& vault) {
    Snapshot snap;
    snap.url = "ipc://" + socket_path;
    ipc::VorClient client(vault, socket_path);
    ipc::RemoteTelemetry tm{};
    if (!client.telemetry(tm)) {
        snap.error = "IPC telemetry failed";
        return snap;
    }
    snap.stats = "{\"active_vaults\":" + std::to_string(tm.active_vaults) +
                 ",\"total_records\":" + std::to_string(client.totalRecords()) + "}";
    vork::cluster::ClusterStatusInfo info{};
    if (client.clusterStatus(info)) {
        std::ostringstream oss;
        oss << "{\"enabled\":" << (info.enabled ? "true" : "false")
            << ",\"node_id\":\"" << info.node_id << "\""
            << ",\"alive_peers\":" << info.alive_peers
            << ",\"suspect_peers\":" << info.suspect_peers
            << ",\"dead_peers\":" << info.dead_peers
            << ",\"mutations_sent\":" << info.mutations_sent
            << ",\"mutations_received\":" << info.mutations_received
            << ",\"replication_lag_ms\":" << info.replication_lag_ms
            << ",\"peers\":[";
        for (std::size_t i = 0; i < info.peers.size(); ++i) {
            if (i) oss << ",";
            oss << "{\"node_id\":\"" << info.peers[i].node_id
                << "\",\"address\":\"" << info.peers[i].address
                << "\",\"state\":\""
                << vork::cluster::peerStateName(info.peers[i].state) << "\"}";
        }
        oss << "]}";
        snap.cluster = oss.str();
    }
    ipc::RemoteMetrics metrics;
    if (client.metrics(metrics)) {
        std::ostringstream oss;
        oss << "{\"ipc\":{";
        for (std::size_t i = 0; i < metrics.ipc.size(); ++i) {
            const auto& m = metrics.ipc[i];
            if (i) oss << ",";
            oss << "\"" << m.name << "\":{\"requests\":" << m.requests
                << ",\"errors\":" << m.errors << ",\"p50_us\":" << m.p50_us
                << ",\"p95_us\":" << m.p95_us << ",\"p99_us\":" << m.p99_us << "}";
        }
        oss << "}}";
        snap.metrics = oss.str();
    }
    snap.reachable = true;
    return snap;
}

inline void renderSnapshot(const Snapshot& snap) {
    std::cout << "=== Vork Visualizer (" << snap.url << ") ===\n";
    if (!snap.reachable) {
        std::cout << "  Status: UNREACHABLE (" << snap.error << ")\n";
        return;
    }
    const std::string active = jsonFieldRaw(snap.stats, "active_vaults");
    const std::string records = jsonFieldRaw(snap.stats, "total_records");
    std::cout << "  Telemetry: active_vaults=" << (active.empty() ? "?" : active)
              << " total_records=" << (records.empty() ? "?" : records) << "\n";
    if (!snap.cluster.empty()) {
        std::cout << "  Cluster: node=" << jsonFieldRaw(snap.cluster, "node_id")
                  << " enabled=" << jsonFieldRaw(snap.cluster, "enabled")
                  << " ALIVE=" << jsonFieldRaw(snap.cluster, "alive_peers")
                  << " SUSPECT=" << jsonFieldRaw(snap.cluster, "suspect_peers")
                  << " DEAD=" << jsonFieldRaw(snap.cluster, "dead_peers") << "\n";
        const std::string peers = jsonRawContainer(snap.cluster, "peers");
        if (!peers.empty() && peers != "[]") {
            std::cout << "  Topology: " << peers << "\n";
        }
        std::cout << "  Replication: sent=" << jsonFieldRaw(snap.cluster, "mutations_sent")
                  << " recv=" << jsonFieldRaw(snap.cluster, "mutations_received")
                  << " lag_ms=" << jsonFieldRaw(snap.cluster, "replication_lag_ms")
                  << " queued=" << jsonFieldRaw(snap.cluster, "queued_messages") << "\n";
    }
    if (!snap.metrics.empty()) {
        for (const char* section : {"ipc", "http"}) {
            const auto rows = parseMetricSection(snap.metrics, section);
            if (rows.empty()) continue;
            std::cout << "  Latency [" << section << "] (microseconds):\n";
            for (const auto& row : rows) {
                std::cout << "    " << row.name << ": req=" << row.requests
                          << " err=" << row.errors
                          << " p50=" << row.p50
                          << " p95=" << row.p95
                          << " p99=" << row.p99 << "\n";
            }
        }
    }
}

inline std::vector<std::string> splitNodes(const Options& opts) {
    std::vector<std::string> urls;
    std::string combined = opts.nodes;
    if (!opts.url.empty()) {
        if (!combined.empty()) combined += ",";
        combined += opts.url;
    }
    std::size_t start = 0;
    while (start < combined.size()) {
        auto comma = combined.find(',', start);
        if (comma == std::string::npos) comma = combined.size();
        std::string item = combined.substr(start, comma - start);
        while (!item.empty() && std::isspace(static_cast<unsigned char>(item.front())))
            item.erase(item.begin());
        while (!item.empty() && std::isspace(static_cast<unsigned char>(item.back())))
            item.pop_back();
        if (!item.empty()) urls.push_back(std::move(item));
        start = comma + 1;
    }
    return urls;
}

} // namespace detail

inline int run(const Options& opts) {
#if defined(VORK_ENABLE_MATH) && defined(VORK_ENABLE_RAYLIB)
    if (!opts.use_socket && !opts.once) {
        const auto urls = detail::splitNodes(opts);
        if (!urls.empty()) {
            InitWindow(1100, 700, "Vork Visualizer");
            SetTargetFPS(10);
            auto last_poll = std::chrono::steady_clock::now() - opts.interval;
            std::vector<detail::Snapshot> snapshots;
            while (!WindowShouldClose()) {
                const auto now = std::chrono::steady_clock::now();
                if (now - last_poll >= opts.interval) {
                    last_poll = now;
                    snapshots.clear();
                    for (const auto& url : urls) {
                        snapshots.push_back(detail::captureHttp(url, opts.token));
                    }
                }
                BeginDrawing();
                ClearBackground(Color{15, 18, 24, 255});
                DrawText("Vork Visualizer", 20, 16, 24, RAYWHITE);
                int y = 56;
                for (const auto& snap : snapshots) {
                    const Color state = snap.reachable
                                            ? Color{80, 220, 140, 255}
                                            : Color{240, 90, 90, 255};
                    DrawText(snap.url.c_str(), 20, y, 18, state);
                    y += 22;
                    if (y > 660) break;
                    if (!snap.reachable) {
                        DrawText(("state: DEAD (" + snap.error + ")").c_str(), 40, y,
                                 16, state);
                        y += 24;
                        continue;
                    }
                    const std::string active = detail::jsonFieldRaw(snap.stats, "active_vaults");
                    const std::string records = detail::jsonFieldRaw(snap.stats, "total_records");
                    DrawText(("Telemetry: active_vaults=" + active + " total_records=" + records).c_str(),
                             40, y, 16, LIGHTGRAY);
                    y += 20;
                    if (!snap.cluster.empty()) {
                        const std::string topology =
                            "Cluster: node=" + detail::jsonFieldRaw(snap.cluster, "node_id") +
                            " ALIVE=" + detail::jsonFieldRaw(snap.cluster, "alive_peers") +
                            " SUSPECT=" + detail::jsonFieldRaw(snap.cluster, "suspect_peers") +
                            " DEAD=" + detail::jsonFieldRaw(snap.cluster, "dead_peers");
                        DrawText(topology.c_str(), 40, y, 16, Color{110, 190, 255, 255});
                        y += 20;
                        const std::string peers = detail::jsonRawContainer(snap.cluster, "peers");
                        if (!peers.empty() && peers != "[]" && y <= 660) {
                            const std::string topology_line = "Topology: " + peers;
                            DrawText(topology_line.c_str(), 40, y, 14, LIGHTGRAY);
                            y += 18;
                        }
                        const std::string flows =
                            "Replication: sent=" + detail::jsonFieldRaw(snap.cluster, "mutations_sent") +
                            " recv=" + detail::jsonFieldRaw(snap.cluster, "mutations_received") +
                            " lag_ms=" + detail::jsonFieldRaw(snap.cluster, "replication_lag_ms");
                        if (y <= 660) DrawText(flows.c_str(), 40, y, 16, LIGHTGRAY);
                        y += 22;
                    }
                    for (const char* section : {"ipc", "http"}) {
                        const auto rows = detail::parseMetricSection(snap.metrics, section);
                        if (rows.empty()) continue;
                        if (y > 660) break;
                        DrawText((std::string("Latency [") + section +
                                  "] p50/p95/p99 (us)").c_str(), 40, y, 15, RAYWHITE);
                        y += 20;
                        for (const auto& row : rows) {
                            if (y > 660) break;
                            const std::string line = row.name + " req=" + row.requests +
                                                     " err=" + row.errors + " p50=" + row.p50 +
                                                     " p95=" + row.p95 + " p99=" + row.p99;
                            DrawText(line.c_str(), 40, y, 14, LIGHTGRAY);
                            const unsigned long long p50 =
                                std::strtoull(row.p50.c_str(), nullptr, 10);
                            const unsigned long long p95 =
                                std::strtoull(row.p95.c_str(), nullptr, 10);
                            const unsigned long long p99 =
                                std::strtoull(row.p99.c_str(), nullptr, 10);
                            const double scale = static_cast<double>(
                                std::max<unsigned long long>({p50, p95, p99, 1}));
                            const int bx = 520;
                            const int bw = 170;
                            const int bar = [&](unsigned long long value) {
                                return static_cast<int>(
                                    static_cast<double>(std::min(value, p99)) / scale * bw);
                            };
                            DrawRectangle(bx, y + 2, bar(p50), 4, Color{80, 200, 120, 255});
                            DrawRectangle(bx, y + 7, bar(p95), 4, Color{230, 180, 70, 255});
                            DrawRectangle(bx, y + 12, bar(p99), 4, Color{230, 80, 80, 255});
                            y += 20;
                        }
                    }
                    y += 8;
                }
                EndDrawing();
            }
            CloseWindow();
            return 0;
        }
    }
#endif

    std::cout << "Note: graphical visualizer unavailable (built without VORK_ENABLE_MATH + "
                 "raylib); using ASCII fallback.\n";
    const auto urls = opts.use_socket ? std::vector<std::string>{}
                                      : detail::splitNodes(opts);
    auto capture = [&]() {
        std::vector<detail::Snapshot> snapshots;
        if (urls.empty() || opts.use_socket) {
            snapshots.push_back(detail::captureSocket(opts.socket_path, "default"));
        } else {
            for (const auto& url : urls) {
                snapshots.push_back(detail::captureHttp(url, opts.token));
            }
        }
        return snapshots;
    };
    for (const auto& snap : capture()) detail::renderSnapshot(snap);
    if (opts.once) return 0;
    while (true) {
        std::this_thread::sleep_for(opts.interval);
        for (const auto& snap : capture()) detail::renderSnapshot(snap);
    }
}

} // namespace vork::viz
