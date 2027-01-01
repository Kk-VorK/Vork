// src/http.cpp
// Version: v3.2.1 — REST/JSON Plasma Membrane + Web Observability Panel
// Pure C++23 (zero external dependencies) | Raspberry Pi 5 (ARM64) | Debian 13 (Trixie)

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <cctype>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

#include "vork/core/metrics.hpp"
#include "vork/core/platform.hpp"
#include "vork/fs/acl.hpp"
#include "vork/fs/config.hpp"
#include "vork/ipc/client.hpp"
#include "vork/ipc/protocol.hpp"
#include "vork/math/space.hpp"
#include "vork/sys/moment.hpp"

namespace {

using namespace vork;

constexpr std::size_t MAX_CLIENTS = 128;
constexpr std::size_t MAX_HEADER_BYTES = 64 * 1024;
constexpr std::size_t MAX_BODY_BYTES = 1024 * 1024;
constexpr std::size_t MAX_HEADER_COUNT = 64;
constexpr std::size_t DEFAULT_LIST_LIMIT = 100;
constexpr std::size_t MAX_LIST_LIMIT = 1000;
constexpr std::chrono::milliseconds REQUEST_DEADLINE{15000};

inline constexpr std::string_view CSP_HEADER =
    "default-src 'self'; script-src 'self'; style-src 'self'; "
    "img-src 'self' data:; object-src 'none'; base-uri 'none'; "
    "frame-ancestors 'none'; form-action 'self'";

std::atomic<bool> g_running{true};
std::atomic<vork::platform::SocketHandle> g_server_fd{vork::platform::kInvalidSocket};
std::atomic<std::size_t> g_active_clients{0};
volatile std::sig_atomic_t g_reload_acl_flag = 0;

#if !defined(_WIN32)
void reload_acl_signal_handler(int) noexcept {
    g_reload_acl_flag = 1;
}
#endif

void signal_handler() noexcept {
    g_running.store(false, std::memory_order_release);
    const auto fd = g_server_fd.exchange(vork::platform::kInvalidSocket);
    if (fd != vork::platform::kInvalidSocket) {
        vork::platform::shutdown_socket(fd);
        vork::platform::close_socket(fd);
    }
}

bool constantTimeEquals(std::string_view a, std::string_view b) noexcept {
    if (a.empty() || b.empty()) return false;
    volatile uint8_t diff = (a.size() == b.size()) ? 0 : 1;
    const std::size_t max_len = std::max(a.size(), b.size());
    for (std::size_t i = 0; i < max_len; ++i) {
        const uint8_t ca = (i < a.size()) ? static_cast<uint8_t>(a[i]) : 0;
        const uint8_t cb = (i < b.size()) ? static_cast<uint8_t>(b[i]) : 0;
        diff |= static_cast<uint8_t>(ca ^ cb);
    }
    return diff == 0;
}

void secureZeroMemory(std::string& s) noexcept {
    volatile char* ptr = s.data();
    for (std::size_t i = 0; i < s.size(); ++i) {
        ptr[i] = '\0';
    }
    s.clear();
}

std::string trim(std::string_view sv) {
    size_t start = 0;
    while (start < sv.size() && std::isspace(static_cast<unsigned char>(sv[start]))) {
        ++start;
    }
    size_t end = sv.size();
    while (end > start && std::isspace(static_cast<unsigned char>(sv[end - 1]))) {
        --end;
    }
    return std::string(sv.substr(start, end - start));
}

std::string to_lower(std::string_view sv) {
    std::string out(sv);
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return out;
}

std::string json_escape(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 16);
    for (unsigned char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b";  break;
            case '\f': out += "\\f";  break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned int>(c));
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    return out;
}

std::vector<std::string> split_path(std::string_view path);

std::string httpMetricRoute(std::string_view path) {
    const auto parts = split_path(path);
    if (parts.size() >= 2 && parts[0] == "v1") {
        if (parts[1] == "kv") return "/v1/kv/*";
        if (parts[1] == "cluster") return "/v1/cluster/*";
        if (parts[1] == "overlay") return "/v1/overlay/*";
        if (parts[1] == "admin") return "/v1/admin/*";
        return "/v1/" + parts[1];
    }
    if (parts.empty()) return "/";
    return "/" + parts[0];
}

void recordHttpMetric(std::string_view route, int status,
                      std::chrono::steady_clock::time_point started) {
    const auto elapsed_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                std::chrono::steady_clock::now() - started).count();
    const std::uint64_t us = elapsed_ns <= 0
                                 ? 1
                                 : static_cast<std::uint64_t>((elapsed_ns + 999) / 1000);
    vork::core::MetricsRegistry::global().observe(
        httpMetricRoute(route), us, status >= 200 && status < 400);
}

std::string jsonEscapeMetric(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default: out.push_back(static_cast<char>(c)); break;
        }
    }
    return out;
}

std::string prometheusLabelEscape(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        if (c == '\\' || c == '"') out.push_back('\\');
        if (c == '\n') { out += "\\n"; continue; }
        out.push_back(c);
    }
    return out;
}

template <typename MetricLike>
std::string metricObjectJson(const MetricLike& m) {
    std::ostringstream oss;
    oss << "{\"requests\":" << m.requests
        << ",\"errors\":" << m.errors
        << ",\"mean_us\":" << m.mean_us
        << ",\"p50_us\":" << m.p50_us
        << ",\"p95_us\":" << m.p95_us
        << ",\"p99_us\":" << m.p99_us
        << ",\"max_us\":" << m.max_us << "}";
    return oss.str();
}

std::string buildMetricsJson(const std::vector<vork::ipc::RemoteMetric>& ipc,
                             const std::map<std::string, vork::core::MetricSnapshot>& http) {
    std::ostringstream oss;
    oss << "{\"ok\":true,\"format\":\"vork.metrics/v1\",\"ipc\":{";
    bool first = true;
    for (const auto& m : ipc) {
        if (!first) oss << ",";
        first = false;
        oss << "\"" << jsonEscapeMetric(m.name) << "\":" << metricObjectJson(m);
    }
    oss << "},\"http\":{";
    first = true;
    for (const auto& [name, m] : http) {
        if (!first) oss << ",";
        first = false;
        oss << "\"" << jsonEscapeMetric(name) << "\":" << metricObjectJson(m);
    }
    oss << "}}";
    return oss.str();
}

std::string buildMetricsPrometheus(
    const std::vector<vork::ipc::RemoteMetric>& ipc,
    const std::map<std::string, vork::core::MetricSnapshot>& http) {
    std::ostringstream oss;
    oss << "# HELP vork_ipc_requests_total Total IPC requests processed by vorkd\n"
        << "# TYPE vork_ipc_requests_total counter\n";
    for (const auto& m : ipc) {
        oss << "vork_ipc_requests_total{operation=\"" << prometheusLabelEscape(m.name)
            << "\"} " << m.requests << "\n";
    }
    oss << "# HELP vork_ipc_errors_total Total IPC requests returning a non-OK status\n"
        << "# TYPE vork_ipc_errors_total counter\n";
    for (const auto& m : ipc) {
        oss << "vork_ipc_errors_total{operation=\"" << prometheusLabelEscape(m.name)
            << "\"} " << m.errors << "\n";
    }
    oss << "# HELP vork_ipc_request_duration_microseconds IPC request latency in microseconds\n"
        << "# TYPE vork_ipc_request_duration_microseconds gauge\n";
    for (const auto& m : ipc) {
        const std::string op = prometheusLabelEscape(m.name);
        oss << "vork_ipc_request_duration_microseconds{operation=\"" << op
            << "\",quantile=\"mean\"} " << m.mean_us << "\n"
            << "vork_ipc_request_duration_microseconds{operation=\"" << op
            << "\",quantile=\"0.5\"} " << m.p50_us << "\n"
            << "vork_ipc_request_duration_microseconds{operation=\"" << op
            << "\",quantile=\"0.95\"} " << m.p95_us << "\n"
            << "vork_ipc_request_duration_microseconds{operation=\"" << op
            << "\",quantile=\"0.99\"} " << m.p99_us << "\n"
            << "vork_ipc_request_duration_microseconds{operation=\"" << op
            << "\",quantile=\"max\"} " << m.max_us << "\n";
    }
    oss << "# HELP vork_http_requests_total Total HTTP requests handled by vork-http\n"
        << "# TYPE vork_http_requests_total counter\n";
    for (const auto& [name, m] : http) {
        oss << "vork_http_requests_total{route=\"" << prometheusLabelEscape(name)
            << "\"} " << m.requests << "\n";
    }
    oss << "# HELP vork_http_errors_total Total HTTP requests returning 4xx/5xx\n"
        << "# TYPE vork_http_errors_total counter\n";
    for (const auto& [name, m] : http) {
        oss << "vork_http_errors_total{route=\"" << prometheusLabelEscape(name)
            << "\"} " << m.errors << "\n";
    }
    oss << "# HELP vork_http_request_duration_microseconds HTTP request latency in microseconds\n"
        << "# TYPE vork_http_request_duration_microseconds gauge\n";
    for (const auto& [name, m] : http) {
        const std::string route = prometheusLabelEscape(name);
        oss << "vork_http_request_duration_microseconds{route=\"" << route
            << "\",quantile=\"mean\"} " << m.mean_us << "\n"
            << "vork_http_request_duration_microseconds{route=\"" << route
            << "\",quantile=\"0.5\"} " << m.p50_us << "\n"
            << "vork_http_request_duration_microseconds{route=\"" << route
            << "\",quantile=\"0.95\"} " << m.p95_us << "\n"
            << "vork_http_request_duration_microseconds{route=\"" << route
            << "\",quantile=\"0.99\"} " << m.p99_us << "\n"
            << "vork_http_request_duration_microseconds{route=\"" << route
            << "\",quantile=\"max\"} " << m.max_us << "\n";
    }
    return oss.str();
}

// ============================================================================
// Native VorCell Serialization and Deserialization (including R3 and Moment)
// ============================================================================
std::string cellToJsonValue(const vork::VorCell& cell) {
    return std::visit([](const auto& v) -> std::string {
        using T = std::decay_t<decltype(v)>;
        if constexpr (std::is_same_v<T, bool>) {
            return v ? "true" : "false";
        } else if constexpr (std::is_arithmetic_v<T>) {
            std::ostringstream oss;
            oss << v;
            return oss.str();
        } else if constexpr (std::is_same_v<T, std::string>) {
            return "\"" + json_escape(v) + "\"";
        } else if constexpr (std::is_same_v<T, vork::R3>) {
            std::ostringstream oss;
            oss << "[" << v.x().value() << "," << v.y().value() << "," << v.z().value() << "]";
            return oss.str();
        } else if constexpr (std::is_same_v<T, vork::Moment>) {
            const auto format = [](const auto& x) -> std::string {
                std::ostringstream out;
                out << x;
                return out.str();
            };
            const auto num = [&](const auto& opt) -> std::string {
                return opt ? format(*opt) : std::string("null");
            };
            const auto mem = v.memory();
            const auto disk = v.disk();
            const auto uptime = v.uptime();
            std::ostringstream oss;
            oss << "{"
                << "\"label\":\"" << json_escape(v.timestamp().label()) << "\","
                << "\"timestamp\":\"" << json_escape(v.timestamp().toString()) << "\","
                << "\"cpu_temp_c\":" << num(v.cpuTemp()) << ","
                << "\"cpu_freq_mhz\":" << num(v.cpuFreqMhz()) << ","
                << "\"load_1m\":" << num(v.load1m()) << ","
                << "\"mem_used_mb\":" << (mem ? format(mem->used_mb) : "null") << ","
                << "\"mem_total_mb\":" << (mem ? format(mem->total_mb) : "null") << ","
                << "\"mem_percent\":" << (mem ? format(mem->usage_percent) : "null") << ","
                << "\"disk_used_gb\":" << (disk ? format(disk->used_gb) : "null") << ","
                << "\"disk_total_gb\":" << (disk ? format(disk->total_gb) : "null") << ","
                << "\"disk_percent\":" << (disk ? format(disk->usage_percent) : "null") << ","
                << "\"uptime\":"
                << (uptime ? "\"" + json_escape(*uptime) + "\"" : std::string("null"))
                << "}";
            return oss.str();
        } else if constexpr (std::is_same_v<T, std::vector<uint8_t>>) {
            static constexpr char hex[] = "0123456789abcdef";
            std::string h;
            h.reserve(v.size() * 2 + 4);
            h += "\"0x";
            for (uint8_t b : v) {
                h.push_back(hex[b >> 4]);
                h.push_back(hex[b & 0x0F]);
            }
            h += "\"";
            return h;
        } else {
            return "null";
        }
    }, cell);
}

std::string cellTypeName(const vork::VorCell& cell) {
    switch (cell.index()) {
        case 0: return "i64";
        case 1: return "f64";
        case 2: return "bool";
        case 3: return "string";
        case 4: return "r3";
        case 5: return "moment";
        case 6: return "bytes";
        default: return "unknown";
    }
}

std::optional<vork::R3> parseR3Array(std::string_view raw) {
    std::string s = trim(raw);
    if (s.size() >= 2 && s.front() == '[' && s.back() == ']') {
        s = s.substr(1, s.size() - 2);
    }
    std::array<double, 3> coords{0.0, 0.0, 0.0};
    size_t idx = 0;
    size_t start = 0;
    while (start < s.size() && idx < 3) {
        size_t comma = s.find(',', start);
        if (comma == std::string::npos) comma = s.size();
        std::string token = trim(std::string_view(s).substr(start, comma - start));
        if (token.empty()) return std::nullopt;
        char* endp = nullptr;
        double val = std::strtod(token.c_str(), &endp);
        if (endp == token.c_str()) return std::nullopt;
        coords[idx++] = val;
        start = comma + 1;
    }
    if (idx != 3) return std::nullopt;
    vork::R3 vec(coords[0], coords[1], coords[2]);
    if (!vork::VorTraits<vork::R3>::validate(vec)) return std::nullopt;
    return vec;
}

std::optional<std::vector<uint8_t>> parse_hex_bytes(std::string_view raw) {
    std::string s = trim(raw);
    if (s.rfind("0x", 0) == 0 || s.rfind("0X", 0) == 0) {
        s = s.substr(2);
    }
    if (s.size() % 2 != 0) return std::nullopt;
    std::vector<uint8_t> out;
    out.reserve(s.size() / 2);
    for (size_t i = 0; i < s.size(); i += 2) {
        char hex[3] = {s[i], s[i + 1], '\0'};
        char* endp = nullptr;
        long v = std::strtol(hex, &endp, 16);
        if (endp != hex + 2) return std::nullopt;
        out.push_back(static_cast<uint8_t>(v));
    }
    return out;
}

std::optional<vork::VorCell> jsonToCell(std::string_view raw_val, std::string_view type_hint) {
    if (type_hint == "int" || type_hint == "i64") {
        char* endp = nullptr;
        std::string s = trim(raw_val);
        long long v = std::strtoll(s.c_str(), &endp, 10);
        if (endp == s.c_str()) return std::nullopt;
        return vork::VorCell{static_cast<int64_t>(v)};
    } else if (type_hint == "float" || type_hint == "double" || type_hint == "f64") {
        char* endp = nullptr;
        std::string s = trim(raw_val);
        double v = std::strtod(s.c_str(), &endp);
        if (endp == s.c_str()) return std::nullopt;
        return vork::VorCell{v};
    } else if (type_hint == "bool") {
        std::string lw = to_lower(trim(raw_val));
        return vork::VorCell{lw == "true" || lw == "1"};
    } else if (type_hint == "r3") {
        auto vec = parseR3Array(raw_val);
        if (!vec.has_value()) return std::nullopt;
        return vork::VorCell{*vec};
    } else if (type_hint == "moment") {
        std::string lbl = trim(raw_val);
        if (lbl.empty() || lbl == "now" || lbl == "auto") lbl = "http_snapshot";
        vork::Moment m = vork::Moment::capture(lbl);
        if (!vork::VorTraits<vork::Moment>::validate(m)) return std::nullopt;
        return vork::VorCell{std::move(m)};
    } else if (type_hint == "bytes" || type_hint == "hex") {
        auto bytes = parse_hex_bytes(raw_val);
        if (!bytes.has_value()) return std::nullopt;
        return vork::VorCell{std::move(*bytes)};
    }
    return vork::VorCell{std::string(raw_val)};
}

std::string url_decode(std::string_view encoded) {
    std::string out;
    out.reserve(encoded.size());
    for (size_t i = 0; i < encoded.size(); ++i) {
        if (encoded[i] == '%' && i + 2 < encoded.size()) {
            char hex[3] = {encoded[i + 1], encoded[i + 2], '\0'};
            char* endp = nullptr;
            long val = std::strtol(hex, &endp, 16);
            if (endp == hex + 2) {
                out.push_back(static_cast<char>(val));
                i += 2;
                continue;
            }
        } else if (encoded[i] == '+') {
            out.push_back(' ');
            continue;
        }
        out.push_back(encoded[i]);
    }
    return out;
}

// Extracts a JSON value associated with "key" only at the top level (avoids confusion
// with nested keys or text inside values).
std::optional<std::string> extract_json_value_raw(std::string_view json, std::string_view key) {
    const std::string pattern = "\"" + std::string(key) + "\"";
    bool in_str = false;
    int depth = 0;
    size_t pos = std::string_view::npos;
    for (size_t i = 0; i < json.size(); ++i) {
        const char c = json[i];
        if (in_str) {
            if (c == '\\') { ++i; continue; }
            if (c == '"') in_str = false;
            continue;
        }
        if (c == '"') {
            if (depth == 1 && json.substr(i, pattern.size()) == pattern) {
                pos = i + pattern.size();
                break;
            }
            in_str = true;
            continue;
        }
        if (c == '[' || c == '{') ++depth;
        else if (c == ']' || c == '}') --depth;
    }
    if (pos == std::string_view::npos) return std::nullopt;
    while (pos < json.size() && std::isspace(static_cast<unsigned char>(json[pos]))) ++pos;
    if (pos >= json.size() || json[pos] != ':') return std::nullopt;
    ++pos;
    while (pos < json.size() && std::isspace(static_cast<unsigned char>(json[pos]))) ++pos;
    if (pos >= json.size()) return std::nullopt;

    // Case 1: Quoted string
    if (json[pos] == '"') {
        std::string result;
        for (size_t i = pos + 1; i < json.size(); ++i) {
            if (json[i] == '\\' && i + 1 < json.size()) {
                char next = json[++i];
                switch (next) {
                    case '"':  result.push_back('"'); break;
                    case '\\': result.push_back('\\'); break;
                    case '/':  result.push_back('/'); break;
                    case 'b':  result.push_back('\b'); break;
                    case 'f':  result.push_back('\f'); break;
                    case 'n':  result.push_back('\n'); break;
                    case 'r':  result.push_back('\r'); break;
                    case 't':  result.push_back('\t'); break;
                    default:   result.push_back(next); break;
                }
            } else if (json[i] == '"') {
                return result;
            } else {
                result.push_back(json[i]);
            }
        }
        return std::nullopt;
    }

    // Case 2: Array [...] or Object {...}
    if (json[pos] == '[' || json[pos] == '{') {
        char open_ch = json[pos];
        char close_ch = (open_ch == '[') ? ']' : '}';
        int container_depth = 0;
        bool container_in_str = false;
        for (size_t i = pos; i < json.size(); ++i) {
            if (json[i] == '\\' && container_in_str) { ++i; continue; }
            if (json[i] == '"') {
                container_in_str = !container_in_str;
            } else if (!container_in_str) {
                if (json[i] == open_ch) ++container_depth;
                else if (json[i] == close_ch) {
                    --container_depth;
                    if (container_depth == 0) {
                        return std::string(json.substr(pos, i - pos + 1));
                    }
                }
            }
        }
        return std::nullopt;
    }

    // Case 3: Number, boolean or null
    size_t end = pos;
    while (end < json.size() && json[end] != ',' && json[end] != '}' &&
           !std::isspace(static_cast<unsigned char>(json[end]))) {
        ++end;
    }
    if (end > pos) {
        return std::string(json.substr(pos, end - pos));
    }
    return std::nullopt;
}

std::optional<int64_t> extract_json_int(std::string_view json, std::string_view key) {
    auto raw = extract_json_value_raw(json, key);
    if (!raw.has_value() || raw->empty()) return std::nullopt;
    char* endp = nullptr;
    long long v = std::strtoll(raw->c_str(), &endp, 10);
    if (endp == raw->c_str()) return std::nullopt;
    return static_cast<int64_t>(v);
}

std::vector<std::string> split_path(std::string_view path) {
    std::vector<std::string> parts;
    size_t start = 0;
    while (start < path.size()) {
        while (start < path.size() && path[start] == '/') ++start;
        if (start >= path.size()) break;
        size_t end = path.find('/', start);
        if (end == std::string_view::npos) end = path.size();
        parts.push_back(url_decode(path.substr(start, end - start)));
        start = end;
    }
    return parts;
}

std::map<std::string, std::string> parse_query(std::string_view query) {
    std::map<std::string, std::string> params;
    size_t start = 0;
    while (start < query.size()) {
        size_t amp = query.find('&', start);
        if (amp == std::string_view::npos) amp = query.size();
        std::string_view pair = query.substr(start, amp - start);
        size_t eq = pair.find('=');
        if (eq != std::string_view::npos) {
            params[url_decode(pair.substr(0, eq))] = url_decode(pair.substr(eq + 1));
        } else if (!pair.empty()) {
            params[url_decode(pair)] = "";
        }
        start = amp + 1;
    }
    return params;
}

// ============================================================================
// Web Panel: minimal login shell (public) + API panel/JS (authenticated)
// ============================================================================
constexpr std::string_view LOGIN_HTML = R"HTML(<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1.0">
<title>vork — Sign in</title>
<link rel="stylesheet" href="/ui/style.css">
</head>
<body>
<div class="container login-container">
  <div class="panel login-box">
    <h1>Sign in to vork</h1>
    <p class="muted">Enter the Bearer token to open the panel.</p>
    <form id="login-form" class="form-row">
      <input type="password" id="token" placeholder="Bearer token" autocomplete="off" required>
      <input type="text" id="vault" value="default" placeholder="Vault" size="12">
      <button type="submit">Connect</button>
    </form>
    <div id="status-msg"></div>
  </div>
</div>
<script src="/ui/login.js"></script>
</body>
</html>
)HTML";

constexpr std::string_view LOGIN_JS = R"JS(
const $ = id => document.getElementById(id);
$('vault').value = sessionStorage.getItem('vork_vault') || 'default';
$('login-form').addEventListener('submit', async ev => {
  ev.preventDefault();
  const tok = $('token').value.trim();
  $('status-msg').textContent = 'Verifying...';
  try {
    const res = await fetch('/ui/login', {
      method: 'POST',
      headers: { 'Authorization': 'Bearer ' + tok }
    });
    if (!res.ok) throw new Error('Invalid token');
    sessionStorage.setItem('vork_vault', $('vault').value.trim() || 'default');
    $('token').value = '';
    location.reload();
  } catch (e) {
    $('status-msg').textContent = e.message;
  }
});
)JS";

constexpr std::string_view DASHBOARD_HTML = R"HTML(<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1.0">
<title>vork — Cellular Observability Panel</title>
<link rel="stylesheet" href="/ui/style.css">
</head>
<body>
<div class="container">
  <header>
    <div>
      <h1>vork <span class="badge">Plasma Membrane</span></h1>
    </div>
    <div class="auth-bar">
      <input type="text" id="vault" value="default" placeholder="Vault" size="12">
      <button id="btn-connect" type="button">Connect</button>
      <button id="btn-save" class="sec" type="button">Flush .k</button>
      <button id="btn-logout" class="sec" type="button">Log out</button>
    </div>
  </header>

  <div id="status-msg">Session active. Press Connect to load telemetry and vaults.</div>

  <div class="grid">
    <div class="card"><h3>ARM64 Kernel Page</h3><div class="val" id="m-page">—</div><div class="sub">memguard alignment</div></div>
    <div class="card"><h3>mlock / NoDump Blocks</h3><div class="val" id="m-mlock">—</div><div class="sub" id="m-deg">Degradations: —</div></div>
    <div class="card"><h3>CPU &amp; RPi 5 Frequency</h3><div class="val" id="m-cpu">—</div><div class="sub" id="m-load">Load 1m: —</div></div>
    <div class="card"><h3>RAM &amp; Root Disk</h3><div class="val" id="m-ram">—</div><div class="sub" id="m-disk">Disk: —</div></div>
  </div>

  <div class="panel">
    <div class="panel-head">
      <h2>Multi-Table Explorer and Typed Cells</h2>
      <div class="form-row form-inline">
        <select id="table-select"></select>
        <input type="text" id="new-table" placeholder="New table..." size="14">
        <button id="btn-create-table" class="sec" type="button">+ Table</button>
        <button id="btn-capture-moment" class="sec" type="button">Capture Moment</button>
      </div>
    </div>

    <div class="form-row">
      <input type="text" id="kv-key" placeholder="Key (e.g. vector_pos)" size="18">
      <select id="kv-type">
        <option value="string">string</option>
        <option value="i64">i64 (int)</option>
        <option value="f64">f64 (float)</option>
        <option value="bool">bool</option>
        <option value="r3">r3 ([x,y,z])</option>
        <option value="moment">moment (snapshot)</option>
        <option value="bytes">bytes (0xhex)</option>
      </select>
      <input type="text" id="kv-val" placeholder='Value (e.g. [1.5, -2.0, 9.8] or "now")' size="30">
      <button id="btn-put" type="button">Save Cell</button>
    </div>

    <table>
      <thead>
        <tr><th>Key</th><th>Type</th><th>Serialized Value</th><th>Timestamp (ns)</th><th>Action</th></tr>
      </thead>
      <tbody id="kv-tbody"></tbody>
    </table>
  </div>
</div>
<script src="/ui/app.js"></script>
</body>
</html>
)HTML";

constexpr std::string_view DASHBOARD_CSS = R"CSS(
  :root {
    --bg: #0b1120; --card: #111827; --border: #1f2937;
    --text: #f3f4f6; --muted: #9ca3af; --accent: #0ea5e9;
    --ok: #10b981; --warn: #f59e0b; --err: #ef4444;
  }
  * { box-sizing: border-box; margin: 0; padding: 0; }
  body { font-family: system-ui, -apple-system, sans-serif; background: var(--bg); color: var(--text); padding: 20px; }
  .container { max-width: 1120px; margin: 0 auto; }
  .login-container { max-width: 520px; padding-top: 12vh; }
  .login-box h1 { font-size: 1.3rem; margin-bottom: 8px; }
  .muted { color: var(--muted); font-size: 0.88rem; margin-bottom: 16px; }
  header { display: flex; flex-wrap: wrap; justify-content: space-between; align-items: center; gap: 12px; padding-bottom: 16px; border-bottom: 1px solid var(--border); margin-bottom: 20px; }
  h1 { font-size: 1.35rem; display: flex; align-items: center; gap: 10px; }
  .badge { background: rgba(14,165,233,0.15); color: var(--accent); border: 1px solid rgba(14,165,233,0.4); padding: 3px 8px; border-radius: 6px; font-size: 0.78rem; font-weight: 600; }
  .auth-bar { display: flex; gap: 8px; flex-wrap: wrap; }
  input, select, button { background: #1e293b; color: var(--text); border: 1px solid #334155; padding: 7px 11px; border-radius: 6px; font-size: 0.85rem; }
  input:focus, select:focus { outline: none; border-color: var(--accent); }
  button { cursor: pointer; background: var(--accent); color: #0b1120; font-weight: 600; border: none; }
  button:hover { opacity: 0.9; }
  button.sec { background: #334155; color: var(--text); }
  button.danger { background: rgba(239,68,68,0.2); color: #fca5a5; border: 1px solid rgba(239,68,68,0.4); }
  .grid { display: grid; grid-template-columns: repeat(auto-fit, minmax(210px, 1fr)); gap: 14px; margin-bottom: 20px; }
  .card { background: var(--card); border: 1px solid var(--border); border-radius: 10px; padding: 14px; }
  .card h3 { font-size: 0.75rem; text-transform: uppercase; color: var(--muted); letter-spacing: 0.05em; margin-bottom: 6px; }
  .card .val { font-size: 1.45rem; font-weight: 700; font-family: ui-monospace, monospace; }
  .card .sub { font-size: 0.78rem; color: var(--muted); margin-top: 4px; }
  .panel { background: var(--card); border: 1px solid var(--border); border-radius: 10px; padding: 16px; margin-bottom: 18px; }
  .panel-head { display: flex; justify-content: space-between; align-items: center; margin-bottom: 12px; flex-wrap: wrap; gap: 8px; }
  .form-row { display: flex; gap: 8px; flex-wrap: wrap; margin-bottom: 12px; }
  .form-inline { margin: 0; }
  table { width: 100%; border-collapse: collapse; font-size: 0.84rem; }
  th { text-align: left; color: var(--muted); border-bottom: 1px solid var(--border); padding: 8px; font-weight: 600; }
  td { padding: 8px; border-bottom: 1px solid #1e293b; font-family: ui-monospace, monospace; word-break: break-all; }
  .pill { padding: 2px 6px; border-radius: 4px; font-size: 0.74rem; background: #1e293b; color: #38bdf8; }
  #status-msg { font-size: 0.82rem; color: var(--muted); margin-bottom: 12px; }
)CSS";

constexpr std::string_view DASHBOARD_JS = R"JS(
const $ = id => document.getElementById(id);
$('vault').value = sessionStorage.getItem('vork_vault') || 'default';

async function api(path, opts = {}) {
  const vault = $('vault').value.trim() || 'default';
  sessionStorage.setItem('vork_vault', vault);
  const sep = path.includes('?') ? '&' : '?';
  const res = await fetch(`${path}${sep}vault=${encodeURIComponent(vault)}`, {
    ...opts,
    credentials: 'same-origin',
    headers: { 'Content-Type': 'application/json', ...(opts.headers || {}) }
  });
  const data = await res.json();
  if (!res.ok) throw new Error(data.error || `HTTP ${res.status}`);
  return data;
}

async function connect() {
  try {
    const [stats, hw, tbls] = await Promise.all([
      api('/v1/stats'),
      api('/v1/hardware'),
      api('/v1/tables')
    ]);
    $('m-page').textContent = `${stats.page_size_bytes} B`;
    $('m-mlock').textContent = `${stats.mlock_locked_blocks} / ${stats.dump_excluded_blocks}`;
    $('m-deg').textContent = `Degradations: ${stats.mlock_degradations} | Records: ${stats.total_records}`;
    const m = hw.moment;
    $('m-cpu').textContent = `${m.cpu_temp_c.toFixed(1)} °C`;
    $('m-load').textContent = `${m.cpu_freq_mhz} MHz | Load: ${m.load_1m.toFixed(2)}`;
    $('m-ram').textContent = `${m.mem_used_mb}/${m.mem_total_mb} MB`;
    $('m-disk').textContent = `Disk: ${m.disk_used_gb.toFixed(1)}/${m.disk_total_gb.toFixed(1)} GB (${m.disk_percent.toFixed(0)}%)`;

    const sel = $('table-select');
    const prev = sel.value;
    sel.innerHTML = '';
    const list = tbls.tables.length ? tbls.tables : ['default'];
    list.forEach(t => {
      const opt = document.createElement('option');
      opt.value = t; opt.textContent = t;
      sel.appendChild(opt);
    });
    if (list.includes(prev)) sel.value = prev;
    $('status-msg').textContent = `Connected to vault "${$('vault').value}" — Uptime: ${m.uptime}`;
    await loadKeys();
  } catch (e) {
    $('status-msg').textContent = `Error: ${e.message}`;
  }
}

async function loadKeys() {
  const table = $('table-select').value || 'default';
  try {
    const data = await api(`/v1/kv/${encodeURIComponent(table)}?limit=100`);
    const tbody = $('kv-tbody');
    tbody.innerHTML = '';
    data.items.forEach(it => {
      const tr = document.createElement('tr');
      const valStr = typeof it.value === 'object' ? JSON.stringify(it.value) : String(it.value);
      const add = (text, cls) => {
        const td = document.createElement('td');
        if (cls) td.className = cls;
        td.textContent = text;
        tr.appendChild(td);
      };
      add(it.key);
      add(it.type, 'pill');
      add(valStr);
      add(String(it.timestamp_ns));
      const tdAct = document.createElement('td');
      const btn = document.createElement('button');
      btn.className = 'danger';
      btn.type = 'button';
      btn.textContent = 'Delete';
      btn.addEventListener('click', () => delKey(it.key));
      tdAct.appendChild(btn);
      tr.appendChild(tdAct);
      tbody.appendChild(tr);
    });
  } catch (e) {
    $('status-msg').textContent = `Error loading keys: ${e.message}`;
  }
}

async function createTable() {
  const name = $('new-table').value.trim();
  if (!name) return;
  await api(`/v1/tables/${encodeURIComponent(name)}`, { method: 'POST' });
  $('new-table').value = '';
  await connect();
  $('table-select').value = name;
  await loadKeys();
}

async function putKey() {
  const table = $('table-select').value || 'default';
  const key = $('kv-key').value.trim();
  const type = $('kv-type').value;
  let value = $('kv-val').value;
  if (!key) return;
  const body = (type === 'r3' && value.trim().startsWith('['))
    ? `{"type":"r3","value":${value}}`
    : JSON.stringify({ type, value });
  await api(`/v1/kv/${encodeURIComponent(table)}/${encodeURIComponent(key)}`, { method: 'PUT', body });
  $('kv-key').value = '';
  await connect();
}

async function captureMoment() {
  const table = $('table-select').value || 'default';
  const key = `moment_${Date.now()}`;
  await api(`/v1/kv/${encodeURIComponent(table)}/${key}`, {
    method: 'PUT',
    body: JSON.stringify({ type: 'moment', value: 'panel_ui' })
  });
  await connect();
}

async function delKey(key) {
  const table = $('table-select').value || 'default';
  await api(`/v1/kv/${encodeURIComponent(table)}/${encodeURIComponent(key)}`, { method: 'DELETE' });
  await connect();
}

async function saveVault() {
  const res = await api('/v1/save', { method: 'POST' });
  $('status-msg').textContent = `Atomic flush completed for vault "${res.vault}".`;
}

async function logout() {
  await fetch('/ui/logout', { method: 'POST', credentials: 'same-origin' });
  location.reload();
}

$('btn-connect').addEventListener('click', connect);
$('btn-save').addEventListener('click', saveVault);
$('btn-logout').addEventListener('click', logout);
$('btn-create-table').addEventListener('click', createTable);
$('btn-capture-moment').addEventListener('click', captureMoment);
$('btn-put').addEventListener('click', putKey);
$('table-select').addEventListener('change', loadKeys);
connect();
)JS";

struct HttpRequest {
    std::string method;
    std::string path;
    std::map<std::string, std::string> query;
    std::map<std::string, std::string> headers;
    std::string body;
};

struct HttpResponse {
    int status = 200;
    std::string status_text = "OK";
    std::string content_type = "application/json; charset=utf-8";
    std::string body = "{}";
    std::string set_cookie;

    HttpResponse() = default;
    HttpResponse(int s, std::string st, std::string ct, std::string b)
        : status(s), status_text(std::move(st)), content_type(std::move(ct)), body(std::move(b)) {}

    std::string serialize() const {
        std::ostringstream oss;
        oss << "HTTP/1.1 " << status << " " << status_text << "\r\n"
            << "Content-Type: " << content_type << "\r\n"
            << "Content-Length: " << body.size() << "\r\n"
            << "Server: vork-http\r\n"
            << "X-Content-Type-Options: nosniff\r\n"
            << "X-Frame-Options: DENY\r\n"
            << "Cache-Control: no-store\r\n"
            << "Referrer-Policy: no-referrer\r\n"
            << "Permissions-Policy: geolocation=(), microphone=(), camera=()\r\n"
            << "Content-Security-Policy: " << CSP_HEADER << "\r\n";
        if (!set_cookie.empty()) oss << "Set-Cookie: " << set_cookie << "\r\n";
        oss << "Connection: close\r\n\r\n" << body;
        return oss.str();
    }
};

std::string load_token(const std::string& token_file) {
    if (const char* env_tok = vork::platform::env_value("VORK_HTTP_TOKEN", "KLIB_HTTP_TOKEN")) {
        return trim(env_tok);
    }
    std::string loaded;
    if (!vork::fs::ConfigFile::loadTextAuto(token_file, loaded, nullptr, nullptr)) {
        return {};
    }
    std::istringstream ifs(loaded);
    std::string line;
    std::string token;
    while (std::getline(ifs, line)) {
        line = trim(line);
        if (line.empty() || line[0] == '#') continue;
        if (line.rfind("VORK_HTTP_TOKEN=", 0) == 0 ||
            line.rfind("KLIB_HTTP_TOKEN=", 0) == 0) {
            token = trim(line.substr(16));
        } else {
            token = line;
        }
        break;
    }
    vork::security::secureZeroRAM(loaded.data(), loaded.size());
    return token;
}

class HttpBridgeServer {
public:
    HttpBridgeServer(std::string host, uint16_t port, std::string socket_path,
                     std::string token, std::string acl_path = {},
                     std::shared_ptr<const vork::fs::TokenAcl> acl = {})
        : host_(std::move(host)),
          port_(port),
          socket_path_(std::move(socket_path)),
          token_(std::move(token)),
          acl_path_(std::move(acl_path)),
          acl_(std::move(acl)) {
        if (acl_ && !acl_path_.empty()) {
            std::error_code ec;
            const auto mtime = std::filesystem::last_write_time(acl_path_, ec);
            if (!ec) {
                acl_mtime_ = mtime;
                std::error_code size_ec;
                const auto size = std::filesystem::file_size(acl_path_, size_ec);
                acl_size_ = size_ec ? 0 : size;
                acl_stamp_valid_ = true;
            }
        }
    }

    ~HttpBridgeServer() {
        secureZeroMemory(token_);
    }

    int run() {
        std::error_code ec;
        auto server = platform::listen_tcp(host_, port_, 128, &ec);
        if (!server) {
            if (ec == std::errc::invalid_argument) {
                std::cerr << "[vork-http] Invalid IP address: " << host_ << "\n";
            } else {
                std::cerr << "[vork-http] Error opening TCP " << host_ << ":" << port_
                          << ": " << ec.message() << "\n";
            }
            return 1;
        }
        const platform::SocketHandle fd = *server;
        g_server_fd.store(fd);

        std::cout << "[vork-http] REST/JSON Plasma Membrane + UI active at http://"
                  << host_ << ":" << port_ << " -> IPC(" << socket_path_ << ")\n";

        while (g_running.load(std::memory_order_acquire)) {
            if (g_reload_acl_flag != 0) {
                g_reload_acl_flag = 0;
                reloadAcl(true);
            }
            if (!platform::wait_readable(fd, std::chrono::milliseconds(500))) continue;
            auto client_fd = platform::accept_socket(fd);
            if (!client_fd) {
                if (!g_running.load(std::memory_order_acquire)) break;
                continue;
            }
            if (g_active_clients.load(std::memory_order_relaxed) >= MAX_CLIENTS) {
                send_response(*client_fd, {503, "Service Unavailable", "application/json",
                                           R"({"ok":false,"error":"too_many_connections"})"});
                platform::close_socket(*client_fd);
                continue;
            }
            g_active_clients.fetch_add(1, std::memory_order_relaxed);
            std::thread(&HttpBridgeServer::handle_client, this, *client_fd).detach();
        }
        const auto current_fd = g_server_fd.exchange(platform::kInvalidSocket);
        if (current_fd != platform::kInvalidSocket) platform::close_socket(current_fd);
        return 0;
    }

private:
    struct Session {
        std::string token;
        std::chrono::steady_clock::time_point expires;
    };
    static constexpr std::chrono::seconds SESSION_TTL{3600};
    static constexpr std::string_view SESSION_COOKIE = "vork_session";
    static constexpr std::string_view LEGACY_SESSION_COOKIE = "klib_session";

    std::string host_;
    uint16_t port_;
    std::string socket_path_;
    std::string token_;
    std::string acl_path_;
    mutable std::mutex mtx_acl_;
    std::shared_ptr<const vork::fs::TokenAcl> acl_;
    std::filesystem::file_time_type acl_mtime_{};
    std::uintmax_t acl_size_{0};
    bool acl_stamp_valid_{false};
    mutable std::mutex mtx_sessions_;
    std::unordered_map<std::string, Session> sessions_;

    struct ClientGuard {
        ~ClientGuard() { g_active_clients.fetch_sub(1, std::memory_order_relaxed); }
    };

    [[nodiscard]] static std::string generateSessionId() {
        std::array<uint8_t, 32> bytes{};
        if (!platform::secure_random_bytes(bytes)) return {};
        static constexpr char HEX[] = "0123456789abcdef";
        std::string id;
        id.reserve(bytes.size() * 2);
        for (uint8_t b : bytes) {
            id.push_back(HEX[b >> 4]);
            id.push_back(HEX[b & 0x0F]);
        }
        return id;
    }

    [[nodiscard]] std::string createSession(std::string_view auth_token) {
        const auto now = std::chrono::steady_clock::now();
        std::lock_guard lock(mtx_sessions_);
        for (auto it = sessions_.begin(); it != sessions_.end();) {
            it = (it->second.expires <= now) ? sessions_.erase(it) : std::next(it);
        }
        const std::string id = generateSessionId();
        if (!id.empty()) sessions_[id] = {std::string(auth_token), now + SESSION_TTL};
        return id;
    }

    [[nodiscard]] std::optional<std::string> sessionToken(std::string_view id) const {
        if (id.empty()) return std::nullopt;
        std::lock_guard lock(mtx_sessions_);
        const auto it = sessions_.find(std::string(id));
        if (it == sessions_.end() || it->second.expires <= std::chrono::steady_clock::now()) {
            return std::nullopt;
        }
        return it->second.token;
    }

    void invalidateSession(std::string_view id) {
        if (id.empty()) return;
        std::lock_guard lock(mtx_sessions_);
        sessions_.erase(std::string(id));
    }

    [[nodiscard]] static std::string cookieValue(const HttpRequest& req, std::string_view name) {
        const auto it = req.headers.find("cookie");
        if (it == req.headers.end()) return {};
        std::string_view cookies = it->second;
        while (!cookies.empty()) {
            const auto semi = cookies.find(';');
            const std::string pair = trim(cookies.substr(0, semi));
            cookies = (semi == std::string_view::npos) ? std::string_view{} : cookies.substr(semi + 1);
            const auto eq = pair.find('=');
            if (eq != std::string_view::npos && trim(std::string_view(pair).substr(0, eq)) == name) {
                return trim(std::string_view(pair).substr(eq + 1));
            }
        }
        return {};
    }

    [[nodiscard]] static std::optional<std::string> extractBearer(const HttpRequest& req) {
        const auto it = req.headers.find("authorization");
        if (it == req.headers.end()) return std::nullopt;
        const std::string_view auth = it->second;
        constexpr std::string_view prefix = "Bearer ";
        if (auth.size() <= prefix.size()) return std::nullopt;
        if (to_lower(auth.substr(0, prefix.size())) != "bearer ") return std::nullopt;
        const std::string token = trim(auth.substr(prefix.size()));
        if (token.empty()) return std::nullopt;
        return token;
    }

    void refreshAclLocked(bool force) {
        if (acl_path_.empty()) return;
        std::error_code ec;
        const auto mtime = std::filesystem::last_write_time(acl_path_, ec);
        if (ec) {
            if (force) {
                std::cerr << "[vork-http] ACL reload failed (" << acl_path_
                          << "): cannot read modification time (keeping previous rules)\n";
            }
            return;
        }
        std::error_code size_ec;
        const auto size = std::filesystem::file_size(acl_path_, size_ec);
        const auto observed_size = size_ec ? 0 : size;
        const bool changed = force || !acl_stamp_valid_ || mtime != acl_mtime_ ||
                             (!size_ec && observed_size != acl_size_);
        if (!changed) return;

        acl_mtime_ = mtime;
        acl_size_ = observed_size;
        acl_stamp_valid_ = true;
        std::string error;
        std::size_t skipped = 0;
        auto loaded = vork::fs::TokenAcl::loadFile(acl_path_, &error, &skipped);
        if (!loaded) {
            std::cerr << "[vork-http] ACL reload failed (" << acl_path_ << "): "
                      << (error.empty() ? std::string("invalid file") : error)
                      << " (keeping previous rules)\n";
            return;
        }
        acl_ = std::make_shared<vork::fs::TokenAcl>(std::move(*loaded));
        std::cerr << "[vork-http] ACL reloaded (" << acl_path_ << "): "
                  << acl_->entryCount() << " token rule(s)\n";
    }

    [[nodiscard]] std::shared_ptr<const vork::fs::TokenAcl> currentAcl() {
        if (acl_path_.empty()) return acl_;
        std::lock_guard lock(mtx_acl_);
        refreshAclLocked(false);
        return acl_;
    }

    void reloadAcl(bool force) {
        if (acl_path_.empty()) return;
        std::lock_guard lock(mtx_acl_);
        refreshAclLocked(force);
    }

    [[nodiscard]] bool tokenIsValid(std::string_view token,
                                    const std::shared_ptr<const vork::fs::TokenAcl>& acl) const {
        if (acl) return acl->tokenValid(token);
        return token_.size() >= 32 && constantTimeEquals(token, token_);
    }

    [[nodiscard]] std::optional<std::string> authenticatedToken(
        const HttpRequest& req,
        const std::shared_ptr<const vork::fs::TokenAcl>& acl) const {
        if (const auto bearer = extractBearer(req); bearer && tokenIsValid(*bearer, acl)) {
            return bearer;
        }
        if (const auto tok = sessionToken(cookieValue(req, SESSION_COOKIE));
            tok && tokenIsValid(*tok, acl)) {
            return tok;
        }
        if (const auto tok = sessionToken(cookieValue(req, LEGACY_SESSION_COOKIE));
            tok && tokenIsValid(*tok, acl)) {
            return tok;
        }
        return std::nullopt;
    }

    void handle_client(platform::SocketHandle client_fd) {
        ClientGuard guard;
        const auto deadline = std::chrono::steady_clock::now() + REQUEST_DEADLINE;
        (void)platform::set_socket_timeouts(client_fd, std::chrono::seconds(5),
                                            std::chrono::seconds(5));
        (void)platform::set_tcp_nodelay(client_fd, true);

        std::string raw;
        raw.reserve(4096);
        std::array<uint8_t, 4096> buf{};
        size_t header_end = std::string::npos;
        size_t content_length = 0;
        bool error_cl = false;
        bool timeout = false;

        while (true) {
            if (std::chrono::steady_clock::now() >= deadline) {
                timeout = true;
                break;
            }
            const auto n = platform::recv_some(client_fd, buf);
            if (!n) break;
            raw.append(reinterpret_cast<const char*>(buf.data()), *n);
            if (header_end == std::string::npos) {
                header_end = raw.find("\r\n\r\n");
                if (header_end != std::string::npos) {
                    if (header_end > MAX_HEADER_BYTES) {
                        send_response(client_fd, {431, "Request Header Fields Too Large", "application/json",
                                                  R"({"ok":false,"error":"headers_too_large"})"});
                        platform::close_socket(client_fd);
                        return;
                    }
                    std::string_view hdr_block(raw.data(), header_end);
                    std::string lower_hdr = to_lower(hdr_block);
                    if (const size_t cl_pos = lower_hdr.find("content-length:"); cl_pos != std::string::npos) {
                        const size_t line_end = lower_hdr.find("\r\n", cl_pos);
                        const std::string val = trim(lower_hdr.substr(cl_pos + 15, line_end - (cl_pos + 15)));
                        unsigned long long parsed = 0;
                        const auto [fin, ec] = std::from_chars(val.data(), val.data() + val.size(), parsed);
                        if (ec != std::errc{} || fin != val.data() + val.size() || parsed > MAX_BODY_BYTES) {
                            error_cl = true;
                            break;
                        }
                        content_length = static_cast<std::size_t>(parsed);
                    }
                }
            }
            if (raw.size() > MAX_HEADER_BYTES + MAX_BODY_BYTES) {
                send_response(client_fd, {413, "Payload Too Large", "application/json", R"({"ok":false,"error":"payload_too_large"})"});
                platform::close_socket(client_fd);
                return;
            }
            if (header_end != std::string::npos && raw.size() >= header_end + 4 + content_length) {
                break;
            }
        }

        if (timeout) {
            send_response(client_fd, {408, "Request Timeout", "application/json", R"({"ok":false,"error":"request_timeout"})"});
            platform::close_socket(client_fd);
            return;
        }
        if (error_cl) {
            send_response(client_fd, {400, "Bad Request", "application/json", R"({"ok":false,"error":"invalid_content_length"})"});
            platform::close_socket(client_fd);
            return;
        }
        if (header_end == std::string::npos) {
            send_response(client_fd, {400, "Bad Request", "application/json", R"({"ok":false,"error":"malformed_http"})"});
            platform::close_socket(client_fd);
            return;
        }

        HttpRequest req;
        if (!parse_request(raw, header_end, content_length, req)) {
            send_response(client_fd, {400, "Bad Request", "application/json", R"({"ok":false,"error":"invalid_request_line"})"});
            platform::close_socket(client_fd);
            return;
        }

        const auto metric_start = std::chrono::steady_clock::now();
        HttpResponse res = route_request(req);
        recordHttpMetric(req.path, res.status, metric_start);
        if (req.method == "HEAD") res.body.clear();
        send_response(client_fd, res);
        platform::close_socket(client_fd);
    }

    static void send_response(platform::SocketHandle fd, const HttpResponse& res) {
        const std::string payload = res.serialize();
        (void)platform::send_all(
            fd, std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(payload.data()),
                                         payload.size()));
    }

    static bool parse_request(const std::string& raw, size_t header_end, size_t content_length, HttpRequest& req) {
        std::string_view hdr_view(raw.data(), header_end);
        size_t first_line_end = hdr_view.find("\r\n");
        std::string_view req_line = hdr_view.substr(0, first_line_end);

        size_t sp1 = req_line.find(' ');
        if (sp1 == std::string_view::npos) return false;
        size_t sp2 = req_line.find(' ', sp1 + 1);
        if (sp2 == std::string_view::npos) return false;

        req.method = std::string(req_line.substr(0, sp1));
        std::string_view target = req_line.substr(sp1 + 1, sp2 - (sp1 + 1));

        size_t qpos = target.find('?');
        if (qpos != std::string_view::npos) {
            req.path = std::string(target.substr(0, qpos));
            req.query = parse_query(target.substr(qpos + 1));
        } else {
            req.path = std::string(target);
        }

        size_t line_start = (first_line_end == std::string_view::npos) ? hdr_view.size() : first_line_end + 2;
        std::size_t num_headers = 0;
        while (line_start < hdr_view.size()) {
            const size_t line_end = hdr_view.find("\r\n", line_start);
            const size_t fin = (line_end == std::string_view::npos) ? hdr_view.size() : line_end;
            std::string_view line = hdr_view.substr(line_start, fin - line_start);
            const size_t colon = line.find(':');
            if (colon != std::string_view::npos) {
                if (++num_headers > MAX_HEADER_COUNT) return false;
                req.headers[to_lower(trim(line.substr(0, colon)))] = trim(line.substr(colon + 1));
            }
            line_start = fin + 2;
        }

        if (raw.size() >= header_end + 4) {
            size_t avail = raw.size() - (header_end + 4);
            req.body = raw.substr(header_end + 4, std::min(avail, content_length));
        }
        return true;
    }

    [[nodiscard]] bool is_authorized(const HttpRequest& req) {
        const auto acl = currentAcl();
        return authenticatedToken(req, acl).has_value();
    }

    [[nodiscard]] static bool isMutatingCommand(std::string_view command) {
        std::string cmd = to_lower(trim(command));
        if (cmd.empty()) return false;
        static constexpr std::array<std::string_view, 25> kMutating = {
            "put", "set", "del", "delete", "erase", "remove", "drop", "drop_table",
            "create", "create_table", "clear", "purge", "save", "write", "update",
            "patch", "rename", "truncate", "append", "incr", "decr", "mount",
            "unmount", "merge", "math"
        };
        return std::find(kMutating.begin(), kMutating.end(), cmd) != kMutating.end();
    }

    [[nodiscard]] static bool requestRequiresWrite(const HttpRequest& req) {
        const std::string method = to_lower(req.method);
        if (method != "get" && method != "head" && method != "options") return true;
        for (const char* key : {"command", "cmd", "op", "action"}) {
            if (auto it = req.query.find(key); it != req.query.end() &&
                isMutatingCommand(it->second)) {
                return true;
            }
        }
        const auto parts = split_path(req.path);
        if (parts.size() >= 3 && parts[0] == "v1" &&
            (parts[1] == "command" || parts[1] == "cmd") &&
            isMutatingCommand(parts[2])) {
            return true;
        }
        return false;
    }

    [[nodiscard]] static std::string cookieSession(std::string_view id, int max_age) {
        std::string c(SESSION_COOKIE);
        c += '=';
        c += id;
        c += "; HttpOnly; SameSite=Strict; Path=/; Max-Age=";
        c += std::to_string(max_age);
        return c;
    }

    HttpResponse route_request(const HttpRequest& req) {
        const std::string method = (req.method == "HEAD") ? "GET" : req.method;
        // Static login shell assets (no endpoint or configuration information)
        if (method == "GET" && req.path == "/ui/style.css") {
            return {200, "OK", "text/css; charset=utf-8", std::string(DASHBOARD_CSS)};
        }
        if (method == "GET" && req.path == "/ui/login.js") {
            return {200, "OK", "application/javascript; charset=utf-8", std::string(LOGIN_JS)};
        }

        // Login: validates Bearer and issues an HttpOnly session cookie (used by the API and panel)
        if (method == "POST" && req.path == "/ui/login") {
            const auto acl = currentAcl();
            const auto bearer = extractBearer(req);
            if (!bearer || !tokenIsValid(*bearer, acl)) {
                return {401, "Unauthorized", "application/json", R"({"ok":false,"error":"unauthorized"})"};
            }
            const std::string id = createSession(*bearer);
            if (id.empty()) {
                return {503, "Service Unavailable", "application/json", R"({"ok":false,"error":"session_unavailable"})"};
            }
            HttpResponse res{200, "OK", "application/json", R"({"ok":true})"};
            res.set_cookie = cookieSession(id, static_cast<int>(SESSION_TTL.count()));
            return res;
        }
        if (method == "POST" && req.path == "/ui/logout") {
            invalidateSession(cookieValue(req, SESSION_COOKIE));
            invalidateSession(cookieValue(req, LEGACY_SESSION_COOKIE));
            HttpResponse res{200, "OK", "application/json", R"({"ok":true})"};
            res.set_cookie = cookieSession("", 0);
            return res;
        }

        // Web panel: minimal unauthenticated shell; full HTML/JS only with a valid session
        if (method == "GET" && (req.path == "/" || req.path == "/ui")) {
            if (!is_authorized(req)) {
                return {200, "OK", "text/html; charset=utf-8", std::string(LOGIN_HTML)};
            }
            return {200, "OK", "text/html; charset=utf-8", std::string(DASHBOARD_HTML)};
        }
        if (method == "GET" && req.path == "/ui/app.js") {
            if (!is_authorized(req)) {
                return {401, "Unauthorized", "application/json", R"({"ok":false,"error":"unauthorized"})"};
            }
            return {200, "OK", "application/javascript; charset=utf-8", std::string(DASHBOARD_JS)};
        }

        const auto acl = currentAcl();
        const auto auth_token = authenticatedToken(req, acl);
        if (!auth_token) {
            return {401, "Unauthorized", "application/json", R"({"ok":false,"error":"unauthorized"})"};
        }

        std::string vault = "default";
        if (auto it = req.query.find("vault"); it != req.query.end() && !it->second.empty()) {
            vault = it->second;
        } else if (auto hit = req.headers.find("x-vork-vault"); hit != req.headers.end() && !hit->second.empty()) {
            vault = hit->second;
        } else if (auto legacy_hit = req.headers.find("x-klib-vault"); legacy_hit != req.headers.end() && !legacy_hit->second.empty()) {
            vault = legacy_hit->second;
        }

        if (!vork::ipc::isValidVaultName(vault)) {
            return {400, "Bad Request", "application/json", R"({"ok":false,"error":"invalid_vault_name"})"};
        }

        if (acl) {
            const auto decision = acl->authorize(*auth_token, vault);
            if (!decision.token_valid) {
                return {401, "Unauthorized", "application/json", R"({"ok":false,"error":"unauthorized"})"};
            }
            if (!decision.vault_allowed) {
                return {403, "Forbidden", "application/json", R"({"ok":false,"error":"forbidden_vault"})"};
            }
            if (requestRequiresWrite(req) && !decision.can_write) {
                return {403, "Forbidden", "application/json", R"({"ok":false,"error":"read_only"})"};
            }
        }

        vork::ipc::VorClient client(vault, socket_path_);
        auto parts = split_path(req.path);

        // GET /v1/health
        if (method == "GET" && parts.size() == 2 && parts[0] == "v1" && parts[1] == "health") {
            bool alive = client.ping();
            return {alive ? 200 : 503, alive ? "OK" : "Service Unavailable", "application/json",
                    std::string("{\"ok\":") + (alive ? "true" : "false") +
                    ",\"service\":\"vork-http\",\"version\":\"3.2.1\",\"vault\":\"" + json_escape(vault) + "\"}"};
        }

        // GET /v1/stats
        if (method == "GET" && parts.size() == 2 && parts[0] == "v1" && parts[1] == "stats") {
            vork::ipc::RemoteTelemetry tel{};
            if (!client.telemetry(tel)) {
                return {502, "Bad Gateway", "application/json", R"({"ok":false,"error":"ipc_telemetry_failed"})"};
            }
            std::ostringstream oss;
            oss << "{\"ok\":true,\"vault\":\"" << json_escape(vault) << "\","
                << "\"page_size_bytes\":" << tel.page_size_bytes << ","
                << "\"mlock_locked_blocks\":" << tel.mlock_locked_blocks << ","
                << "\"dump_excluded_blocks\":" << tel.dump_excluded_blocks << ","
                << "\"mlock_degradations\":" << tel.mlock_degradations << ","
                << "\"active_vaults\":" << tel.active_vaults << ","
                << "\"total_records\":" << client.totalRecords() << "}";
            return {200, "OK", "application/json", oss.str()};
        }

        // GET /v1/metrics -> JSON or Prometheus format latency metrics
        if (method == "GET" && parts.size() == 2 && parts[0] == "v1" && parts[1] == "metrics") {
            vork::ipc::RemoteMetrics ipc;
            if (!client.metrics(ipc)) {
                return {502, "Bad Gateway", "application/json",
                        R"({"ok":false,"error":"metrics_failed"})"};
            }
            const auto http = vork::core::MetricsRegistry::global().snapshotAll();
            const auto format = req.query.contains("format") ? req.query.at("format") : "json";
            if (format == "prometheus" || format == "prom") {
                return {200, "OK", "text/plain; version=0.0.4; charset=utf-8",
                        buildMetricsPrometheus(ipc.ipc, http)};
            }
            return {200, "OK", "application/json", buildMetricsJson(ipc.ipc, http)};
        }

        // POST /v1/admin/backup -> atomic .k backup + manifest
        if (method == "POST" && parts.size() == 3 && parts[0] == "v1" &&
            parts[1] == "admin" && parts[2] == "backup") {
            std::string output_path;
            if (auto raw = extract_json_value_raw(req.body, "path")) {
                if (*raw != "null") output_path = trim(*raw);
            } else if (auto raw = extract_json_value_raw(req.body, "output")) {
                if (*raw != "null") output_path = trim(*raw);
            }
            std::string json;
            if (!client.backup(json, output_path)) {
                return {502, "Bad Gateway", "application/json",
                        "{\"ok\":false,\"error\":\"" +
                            json_escape(client.lastError().empty() ? "backup_failed"
                                                                   : client.lastError()) +
                            "\"}"};
            }
            const bool ok = json.rfind("{\"ok\":true", 0) == 0;
            return {ok ? 200 : 400, ok ? "OK" : "Bad Request", "application/json", json};
        }

        // POST /v1/admin/backup/verify -> online/offline verification
        if (method == "POST" && parts.size() == 4 && parts[0] == "v1" &&
            parts[1] == "admin" && parts[2] == "backup" && parts[3] == "verify") {
            std::string path;
            if (auto raw = extract_json_value_raw(req.body, "path")) {
                if (*raw != "null") path = trim(*raw);
            } else if (auto raw = extract_json_value_raw(req.body, "file")) {
                if (*raw != "null") path = trim(*raw);
            }
            std::string json;
            if (!client.backupVerify(json, path)) {
                return {502, "Bad Gateway", "application/json",
                        "{\"ok\":false,\"error\":\"" +
                            json_escape(client.lastError().empty() ? "backup_verify_failed"
                                                                   : client.lastError()) +
                            "\"}"};
            }
            const bool ok = json.rfind("{\"ok\":true", 0) == 0;
            return {ok ? 200 : 400, ok ? "OK" : "Bad Request", "application/json", json};
        }

        // POST /v1/admin/rekey -> hot master-key rotation
        if (method == "POST" && parts.size() == 3 && parts[0] == "v1" &&
            parts[1] == "admin" && parts[2] == "rekey") {
            std::string new_key;
            if (auto raw = extract_json_value_raw(req.body, "new_key")) {
                if (*raw != "null") new_key = trim(*raw);
            }
            if (new_key.empty()) {
                if (auto raw = extract_json_value_raw(req.body, "new_master_key")) {
                    if (*raw != "null") new_key = trim(*raw);
                }
            }
            if (new_key.empty()) {
                if (auto raw = extract_json_value_raw(req.body, "key")) {
                    if (*raw != "null") new_key = trim(*raw);
                }
            }
            if (new_key.empty()) {
                return {400, "Bad Request", "application/json",
                        R"({"ok":false,"error":"missing_new_key"})"};
            }
            std::string old_key;
            if (auto raw = extract_json_value_raw(req.body, "old_key")) {
                if (*raw != "null") old_key = trim(*raw);
            }
            std::string safety_backup;
            if (auto raw = extract_json_value_raw(req.body, "safety_backup")) {
                if (*raw != "null" && *raw != "false") safety_backup = trim(*raw);
            }
            std::string json;
            if (!client.rekey(json, new_key, old_key, safety_backup)) {
                return {502, "Bad Gateway", "application/json",
                        "{\"ok\":false,\"error\":\"" +
                            json_escape(client.lastError().empty() ? "rekey_failed"
                                                                   : client.lastError()) +
                            "\"}"};
            }
            const bool ok = json.rfind("{\"ok\":true", 0) == 0;
            return {ok ? 200 : 400, ok ? "OK" : "Bad Request", "application/json", json};
        }

        // GET /v1/cluster/status -> authenticated cluster membership view
        if (method == "GET" && parts.size() == 3 && parts[0] == "v1" &&
            parts[1] == "cluster" && parts[2] == "status") {
            vork::cluster::ClusterStatusInfo info{};
            if (!client.clusterStatus(info)) {
                return {502, "Bad Gateway", "application/json",
                        R"({"ok":false,"error":"cluster_status_failed"})"};
            }
            std::ostringstream oss;
            oss << "{\"ok\":true,\"enabled\":"
                << (info.enabled ? "true" : "false")
                << ",\"node_id\":\"" << json_escape(info.node_id) << "\""
                << ",\"bind_address\":\"" << json_escape(info.bind_address) << "\""
                << ",\"advertise_address\":\"" << json_escape(info.advertise_address) << "\""
                << ",\"heartbeat_ms\":" << info.heartbeat_ms
                << ",\"suspect_timeout_ms\":" << info.suspect_timeout_ms
                << ",\"dead_timeout_ms\":" << info.dead_timeout_ms
                << ",\"alive_peers\":" << info.alive_peers
                << ",\"suspect_peers\":" << info.suspect_peers
                << ",\"dead_peers\":" << info.dead_peers
                << ",\"queued_messages\":" << info.queued_messages
                << ",\"dropped_messages\":" << info.dropped_messages
                << ",\"applied_mutations\":" << info.applied_mutations
                << ",\"ignored_mutations\":" << info.ignored_mutations
                << ",\"mutations_sent\":" << info.mutations_sent
                << ",\"mutations_received\":" << info.mutations_received
                << ",\"conflicts_resolved\":" << info.conflicts_resolved
                << ",\"anti_entropy_syncs\":" << info.anti_entropy_syncs
                << ",\"replication_lag_ms\":" << info.replication_lag_ms
                << ",\"tracked_keys\":" << info.tracked_keys
                << ",\"write_mode\":\"" << json_escape(info.write_mode) << "\""
                << ",\"ack_timeout_ms\":" << info.ack_timeout_ms
                << ",\"peers\":[";
            for (std::size_t i = 0; i < info.peers.size(); ++i) {
                const auto& peer = info.peers[i];
                if (i > 0) oss << ",";
                oss << "{\"node_id\":\"" << json_escape(peer.node_id)
                    << "\",\"address\":\"" << json_escape(peer.address)
                    << "\",\"state\":\""
                    << vork::cluster::peerStateName(peer.state)
                    << "\",\"incarnation\":" << peer.incarnation
                    << ",\"last_seen_ms_ago\":" << peer.last_seen_ms_ago << "}";
            }
            oss << "]}";
            return {200, "OK", "application/json", oss.str()};
        }

        // POST /v1/cluster/sync -> trigger an immediate anti-entropy round
        if (method == "POST" && parts.size() == 3 && parts[0] == "v1" &&
            parts[1] == "cluster" && parts[2] == "sync") {
            uint64_t targeted = 0;
            if (!client.clusterSync(&targeted)) {
                return {502, "Bad Gateway", "application/json",
                        R"({"ok":false,"error":"cluster_sync_failed"})"};
            }
            return {200, "OK", "application/json",
                    "{\"ok\":true,\"sync\":true,\"targeted_peers\":" +
                    std::to_string(targeted) + "}"};
        }

        // GET /v1/hardware -> live Moment snapshot from the Raspberry Pi 5
        if (method == "GET" && parts.size() == 2 && parts[0] == "v1" && parts[1] == "hardware") {
            vork::Moment snap = vork::Moment::capture("live_telemetry");
            vork::VorCell cell{snap};
            return {200, "OK", "application/json",
                    "{\"ok\":true,\"moment\":" + cellToJsonValue(cell) + "}"};
        }

        // POST /v1/save
        if (method == "POST" && parts.size() == 2 && parts[0] == "v1" && parts[1] == "save") {
            if (!client.saveNow()) {
                return {502, "Bad Gateway", "application/json", R"({"ok":false,"error":"save_failed"})"};
            }
            return {200, "OK", "application/json", "{\"ok\":true,\"saved\":true,\"vault\":\"" + json_escape(vault) + "\"}"};
        }

        // /v1/overlay/{view} -> mount (POST), status (GET), unmount (DELETE)
        if (parts.size() == 3 && parts[0] == "v1" && parts[1] == "overlay") {
            const std::string& view = parts[2];
            if (!vork::ipc::isValidVaultName(view)) {
                return {400, "Bad Request", "application/json", R"({"ok":false,"error":"invalid_vault_name"})"};
            }
            if (method == "GET") {
                vork::ipc::OverlayInfo info;
                if (!client.overlayInfo(view, info)) {
                    return {502, "Bad Gateway", "application/json", R"({"ok":false,"error":"overlay_status_failed"})"};
                }
                return {200, "OK", "application/json",
                        std::string("{\"ok\":true,\"mounted\":") +
                        (info.mounted ? "true" : "false") +
                        ",\"view\":\"" + json_escape(info.view) +
                        "\",\"upper\":\"" + json_escape(info.upper) +
                        "\",\"base\":\"" + json_escape(info.base) + "\"}"};
            }
            if (method == "POST") {
                auto upper = extract_json_value_raw(req.body, "upper");
                auto base = extract_json_value_raw(req.body, "base");
                if (!upper || !base || !vork::ipc::isValidVaultName(*upper) ||
                    !vork::ipc::isValidVaultName(*base) || *upper == *base || view == *base) {
                    return {400, "Bad Request", "application/json", R"({"ok":false,"error":"invalid_overlay_mount"})"};
                }
                if (!client.mountOverlay(view, *upper, *base)) {
                    return {400, "Bad Request", "application/json", R"({"ok":false,"error":"mount_failed"})"};
                }
                return {200, "OK", "application/json",
                        "{\"ok\":true,\"mounted\":true,\"view\":\"" + json_escape(view) +
                        "\",\"upper\":\"" + json_escape(*upper) +
                        "\",\"base\":\"" + json_escape(*base) + "\"}"};
            }
            if (method == "DELETE") {
                if (!client.unmountOverlay(view)) {
                    return {404, "Not Found", "application/json", R"({"ok":false,"error":"overlay_not_mounted"})"};
                }
                return {200, "OK", "application/json",
                        "{\"ok\":true,\"unmounted\":true,\"view\":\"" + json_escape(view) + "\"}"};
            }
        }

        // POST /v1/overlay/{view}/merge -> materialize overlay view
        if (method == "POST" && parts.size() == 4 && parts[0] == "v1" &&
            parts[1] == "overlay" && parts[3] == "merge") {
            const std::string& view = parts[2];
            if (!vork::ipc::isValidVaultName(view)) {
                return {400, "Bad Request", "application/json", R"({"ok":false,"error":"invalid_vault_name"})"};
            }
            std::string target;
            if (auto raw_target = extract_json_value_raw(req.body, "target")) {
                target = trim(*raw_target);
            }
            if (!target.empty() && !vork::ipc::isValidVaultName(target)) {
                return {400, "Bad Request", "application/json", R"({"ok":false,"error":"invalid_target"})"};
            }
            uint64_t records = 0;
            if (!client.mergeOverlay(view, target, &records)) {
                return {400, "Bad Request", "application/json", R"({"ok":false,"error":"merge_failed"})"};
            }
            return {200, "OK", "application/json",
                    "{\"ok\":true,\"merged\":true,\"view\":\"" + json_escape(view) +
                    "\",\"target\":\"" + json_escape(target) +
                    "\",\"records\":" + std::to_string(records) + "}"};
        }

        // GET /v1/tables
        if (method == "GET" && parts.size() == 2 && parts[0] == "v1" && parts[1] == "tables") {
            auto tbls = client.tables();
            std::ostringstream oss;
            oss << "{\"ok\":true,\"vault\":\"" << json_escape(vault) << "\",\"tables\":[";
            for (size_t i = 0; i < tbls.size(); ++i) {
                if (i > 0) oss << ",";
                oss << "\"" << json_escape(tbls[i]) << "\"";
            }
            oss << "]}";
            return {200, "OK", "application/json", oss.str()};
        }

        // POST /v1/tables/{table} | DELETE /v1/tables/{table}
        if (parts.size() == 3 && parts[0] == "v1" && parts[1] == "tables") {
            const std::string& table = parts[2];
            if (!vork::ipc::isValidTableName(table)) {
                return {400, "Bad Request", "application/json", R"({"ok":false,"error":"invalid_table_name"})"};
            }
            if (method == "POST") {
                bool ok = client.createTable(table);
                return {ok ? 201 : 400, ok ? "Created" : "Bad Request", "application/json",
                        std::string("{\"ok\":") + (ok ? "true" : "false") +
                        ",\"table\":\"" + json_escape(table) + "\"}"};
            }
            if (method == "DELETE") {
                bool ok = client.dropTable(table);
                return {ok ? 200 : 404, ok ? "OK" : "Not Found", "application/json",
                        std::string("{\"ok\":") + (ok ? "true" : "false") +
                        ",\"dropped\":\"" + json_escape(table) + "\"}"};
            }
        }

        // POST /v1/kv/{table}/purge
        if (method == "POST" && parts.size() == 4 && parts[0] == "v1" && parts[1] == "kv" && parts[3] == "purge") {
            const std::string& table = parts[2];
            if (!vork::ipc::isValidTableName(table)) {
                return {400, "Bad Request", "application/json", R"({"ok":false,"error":"invalid_table_name"})"};
            }
            auto before_ns = extract_json_int(req.body, "before_ns");
            if (!before_ns.has_value()) {
                return {400, "Bad Request", "application/json", R"({"ok":false,"error":"missing_before_ns"})"};
            }
            std::size_t purged = client.purgeBefore(table, *before_ns);
            return {200, "OK", "application/json",
                    "{\"ok\":true,\"table\":\"" + json_escape(table) +
                    "\",\"purged\":" + std::to_string(purged) + "}"};
        }

        // GET /v1/kv/{table}
        if (method == "GET" && parts.size() == 3 && parts[0] == "v1" && parts[1] == "kv") {
            const std::string& table = parts[2];
            if (!vork::ipc::isValidTableName(table)) {
                return {400, "Bad Request", "application/json", R"({"ok":false,"error":"invalid_table_name"})"};
            }
            auto parseLimit = [](std::string_view sv, std::size_t default_value) -> std::optional<std::size_t> {
                if (sv.empty()) return default_value;
                unsigned long long v = 0;
                const auto [fin, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), v);
                if (ec != std::errc{} || fin != sv.data() + sv.size()) return std::nullopt;
                return std::clamp(static_cast<std::size_t>(v), std::size_t{1}, MAX_LIST_LIMIT);
            };
            const std::size_t limit = req.query.contains("limit")
                                          ? parseLimit(req.query.at("limit"), DEFAULT_LIST_LIMIT).value_or(0)
                                          : DEFAULT_LIST_LIMIT;
            if (limit == 0) {
                return {400, "Bad Request", "application/json", R"({"ok":false,"error":"invalid_limit"})"};
            }

            std::string start_key = req.query.contains("start") ? req.query.at("start") : "";
            std::string end_key = req.query.contains("end") ? req.query.at("end") : "\xFF";
            std::string prefix = req.query.contains("prefix") ? req.query.at("prefix") : "";
            if (!vork::ipc::isValidKeyText(start_key, true) ||
                !vork::ipc::isValidKeyText(end_key, true) ||
                !vork::ipc::isValidKeyText(prefix, true)) {
                return {400, "Bad Request", "application/json", R"({"ok":false,"error":"invalid_key_filter"})"};
            }

            std::vector<vork::VorDB::QueryResult> items;
            if (auto it_last = req.query.find("last"); it_last != req.query.end()) {
                const auto n = parseLimit(it_last->second, DEFAULT_LIST_LIMIT);
                if (!n) {
                    return {400, "Bad Request", "application/json", R"({"ok":false,"error":"invalid_last"})"};
                }
                items = client.lastN(table, *n);
            } else if (req.query.contains("start") || req.query.contains("end")) {
                items = client.scanRange(table, start_key, end_key, limit);
            } else {
                items = client.scanPrefix(table, prefix, limit);
            }

            std::ostringstream oss;
            oss << "{\"ok\":true,\"table\":\"" << json_escape(table) << "\",\"count\":" << items.size() << ",\"items\":[";
            for (size_t i = 0; i < items.size(); ++i) {
                if (i > 0) oss << ",";
                oss << "{\"key\":\"" << json_escape(items[i].key) << "\","
                    << "\"type\":\"" << cellTypeName(items[i].value) << "\","
                    << "\"value\":" << cellToJsonValue(items[i].value) << ","
                    << "\"timestamp_ns\":" << items[i].timestamp_ns << "}";
            }
            oss << "]}";
            return {200, "OK", "application/json", oss.str()};
        }

        // /v1/kv/{table}/{key}
        if (parts.size() == 4 && parts[0] == "v1" && parts[1] == "kv") {
            const std::string& table = parts[2];
            const std::string& key = parts[3];
            if (!vork::ipc::isValidTableName(table) || !vork::ipc::isValidKey(key)) {
                return {400, "Bad Request", "application/json", R"({"ok":false,"error":"invalid_table_or_key"})"};
            }

            if (method == "GET") {
                vork::VorCell output{};
                if (!client.get(table, key, output)) {
                    return {404, "Not Found", "application/json", R"({"ok":false,"error":"key_not_found"})"};
                }
                return {200, "OK", "application/json",
                        "{\"ok\":true,\"table\":\"" + json_escape(table) +
                        "\",\"key\":\"" + json_escape(key) +
                        "\",\"type\":\"" + cellTypeName(output) +
                        "\",\"value\":" + cellToJsonValue(output) + "}"};
            }

            if (method == "PUT" || method == "POST") {
                std::string type_hint = extract_json_value_raw(req.body, "type").value_or("string");
                auto val = extract_json_value_raw(req.body, "value");

                if (!val.has_value()) {
                    if (type_hint == "moment") {
                        val = "http_snapshot";
                    } else if (!req.body.empty() && req.body.front() != '{') {
                        val = req.body;
                    } else {
                        return {400, "Bad Request", "application/json", R"({"ok":false,"error":"missing_value_field"})"};
                    }
                }

                auto cell = jsonToCell(*val, type_hint);
                if (!cell.has_value()) {
                    return {400, "Bad Request", "application/json", R"({"ok":false,"error":"invalid_value_for_type"})"};
                }

                if (!client.put(table, key, *cell)) {
                    const std::string error = client.lastError();
                    if (error.rfind("cluster write quorum", 0) == 0) {
                        return {503, "Service Unavailable", "application/json",
                                "{\"ok\":false,\"error\":\"quorum_not_reached\",\"detail\":\"" +
                                    json_escape(error) + "\"}"};
                    }
                    return {502, "Bad Gateway", "application/json", R"({"ok":false,"error":"put_failed"})"};
                }
                return {200, "OK", "application/json",
                        "{\"ok\":true,\"table\":\"" + json_escape(table) +
                        "\",\"key\":\"" + json_escape(key) +
                        "\",\"type\":\"" + cellTypeName(*cell) +
                        "\",\"value\":" + cellToJsonValue(*cell) + "}"};
            }

            if (method == "DELETE") {
                if (!client.erase(table, key)) {
                    const std::string error = client.lastError();
                    if (error.rfind("cluster write quorum", 0) == 0) {
                        return {503, "Service Unavailable", "application/json",
                                "{\"ok\":false,\"error\":\"quorum_not_reached\",\"detail\":\"" +
                                    json_escape(error) + "\"}"};
                    }
                    return {404, "Not Found", "application/json", R"({"ok":false,"error":"key_not_found"})"};
                }
                return {200, "OK", "application/json",
                        "{\"ok\":true,\"deleted\":true,\"table\":\"" + json_escape(table) +
                        "\",\"key\":\"" + json_escape(key) + "\"}"};
            }
        }

        return {404, "Not Found", "application/json", R"({"ok":false,"error":"route_not_found"})"};
    }
};

} // namespace

void print_help() {
    std::cout << R"(vork-http - REST/JSON Plasma Membrane and Web UI over vorkd

Usage:
  vork-http [--host IP] [--port PORT] [--socket PATH]
            [--acl-file PATH | --token-file PATH] [--help]

Options:
  --host <ip>          Bind address (default: 127.0.0.1)
  --port <port>        TCP port (default: 8085)
  --socket <path>      vorkd Unix socket path
  --acl-file <path>    Load per-token/per-vault ACL rules from a VORCFG01
                       (kind=acl) or plain-text file. Each line is:
                         <bearer-token>:<vault-pattern>:<rw|r|ro>
                       Supports hot reload on SIGHUP or file mtime change.
  --token-file <path>  Legacy single-token file (default: system http.token)
  --help, -h           Show this help and exit

Environment:
  VORK_ACL_FILE        ACL file path (legacy alias: KLIB_ACL_FILE)
  VORK_HTTP_TOKEN      Legacy shared Bearer token (legacy alias: KLIB_HTTP_TOKEN)
  VORK_SOCKET          Default vorkd socket path (legacy: KLIB_SOCKET)
  VORK_TOKEN_FILE      Legacy token file path (legacy: KLIB_TOKEN_FILE)

Precedence:
  --acl-file takes precedence over VORK_ACL_FILE, which takes precedence over
  VORK_HTTP_TOKEN/--token-file. In ACL mode VORK_HTTP_TOKEN is not required and
  is ignored when both are configured; without an ACL file the legacy single
  token mode is used unchanged (tokens must be at least 32 characters).
)";
}

int main(int argc, char* argv[]) {
    const auto paths = vork::platform::default_paths();
    std::string host = "127.0.0.1";
    uint16_t port = 8085;
    std::string socket_path = paths.socket.string();
    std::string token_file = paths.token_file.string();
    std::string acl_path;

    for (int i = 1; i < argc; ++i) {
        std::string_view arg = argv[i];
        if (arg == "--help" || arg == "-h") {
            print_help();
            return 0;
        } else if (arg == "--host" && i + 1 < argc) {
            host = argv[++i];
        } else if (arg == "--port" && i + 1 < argc) {
            int value = 0;
            const std::string_view sv(argv[++i]);
            const auto [end, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), value);
            if (ec != std::errc{} || end != sv.data() + sv.size() || value < 1 || value > 65535) {
                std::cerr << "[vork-http] invalid --port: " << sv << "\n";
                return 1;
            }
            port = static_cast<uint16_t>(value);
        } else if (arg == "--socket" && i + 1 < argc) {
            socket_path = argv[++i];
        } else if (arg == "--token-file" && i + 1 < argc) {
            token_file = argv[++i];
        } else if (arg == "--acl-file" && i + 1 < argc) {
            acl_path = argv[++i];
        } else if (arg == "--acl-file" || arg == "--token-file" ||
                   arg == "--host" || arg == "--port" || arg == "--socket") {
            std::cerr << "[vork-http] missing value for " << arg << "\n";
            return 1;
        } else {
            std::cerr << "[vork-http] unknown option: " << arg << "\n";
            print_help();
            return 1;
        }
    }

    if (acl_path.empty()) {
        if (const char* env_acl = vork::platform::env_value("VORK_ACL_FILE", "KLIB_ACL_FILE")) {
            acl_path = trim(env_acl);
        }
    }

    std::string token;
    std::shared_ptr<const vork::fs::TokenAcl> acl;
    if (!acl_path.empty()) {
        std::string error;
        std::size_t skipped = 0;
        auto loaded = vork::fs::TokenAcl::loadFile(acl_path, &error, &skipped);
        if (!loaded) {
            std::cerr << "[vork-http] Fatal error: could not load --acl-file "
                      << acl_path << ": " << error << "\n";
            return 1;
        }
        acl = std::make_shared<vork::fs::TokenAcl>(std::move(*loaded));
        std::cout << "[vork-http] ACL active (" << acl_path << "): "
                  << acl->entryCount() << " token rule(s)";
        if (skipped != 0) std::cout << ", " << skipped << " ignored line(s)";
        std::cout << "\n";
    } else {
        token = load_token(token_file);
        if (token.size() < 32) {
            std::cerr << "[vork-http] Fatal error: missing or too-short token (<32 chars). "
                      << "Configure VORK_HTTP_TOKEN, " << token_file << ", or --acl-file/VORK_ACL_FILE\n";
            return 1;
        }
    }

    vork::platform::install_shutdown_handler(signal_handler);
    vork::platform::suppress_sigpipe();
#if !defined(_WIN32) && defined(SIGHUP)
    (void)std::signal(SIGHUP, reload_acl_signal_handler);
#endif

    HttpBridgeServer server(host, port, socket_path, std::move(token),
                            std::move(acl_path), std::move(acl));
    return server.run();
}
