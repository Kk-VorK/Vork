// src/klib_http.cpp
// Capa 3 (Membrana Plasmática) - Puente REST/JSON HTTP sobre klibd (IPC KIPC0001)
// Compilación: C++23 puro (cero dependencias externas) | Raspberry Pi 5 (ARM64) | Debian 13 (Trixie)

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <variant>
#include <vector>

#include "klib/ipc/client.hpp"
#include "klib/ipc/protocol.hpp"

namespace {

std::atomic<bool> g_running{true};
int g_server_fd = -1;

void signal_handler(int) {
    g_running.store(false, std::memory_order_release);
    if (g_server_fd >= 0) {
        ::shutdown(g_server_fd, SHUT_RDWR);
        ::close(g_server_fd);
        g_server_fd = -1;
    }
}

bool comparacionConstante(std::string_view a, std::string_view b) noexcept {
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

void limpiezaSeguraMemoria(std::string& s) noexcept {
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

// VorCelda: 0=int64_t, 1=double, 2=bool, 3=std::string, 4=R3 (klib::R<3>), 5=Moment, 6=std::vector<uint8_t>
std::string celda_to_json_value(const klib::VorCelda& celda) {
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
            // R3 (klib::R<3>) y klib::Moment
            std::ostringstream oss;
            oss << v;
            return "\"" + json_escape(oss.str()) + "\"";
        }
    }, celda);
}

std::string celda_tipo_nombre(const klib::VorCelda& celda) {
    switch (celda.index()) {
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

klib::VorCelda json_to_celda(std::string_view raw_val, std::string_view type_hint) {
    if (type_hint == "int" || type_hint == "i64") {
        return klib::VorCelda{static_cast<int64_t>(std::strtoll(std::string(raw_val).c_str(), nullptr, 10))};
    } else if (type_hint == "float" || type_hint == "double" || type_hint == "f64") {
        return klib::VorCelda{std::strtod(std::string(raw_val).c_str(), nullptr)};
    } else if (type_hint == "bool") {
        std::string lw = to_lower(trim(raw_val));
        return klib::VorCelda{lw == "true" || lw == "1"};
    }
    return klib::VorCelda{std::string(raw_val)};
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

std::optional<std::string> extract_json_string(std::string_view json, std::string_view key) {
    std::string pattern = "\"" + std::string(key) + "\"";
    size_t pos = json.find(pattern);
    if (pos == std::string_view::npos) return std::nullopt;
    pos = json.find(':', pos + pattern.size());
    if (pos == std::string_view::npos) return std::nullopt;
    ++pos;
    while (pos < json.size() && std::isspace(static_cast<unsigned char>(json[pos]))) {
        ++pos;
    }
    if (pos >= json.size()) return std::nullopt;

    if (json[pos] != '"') {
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

std::optional<int64_t> extract_json_int(std::string_view json, std::string_view key) {
    auto raw = extract_json_string(json, key);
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
    std::string body = "{}";

    std::string serialize() const {
        std::ostringstream oss;
        oss << "HTTP/1.1 " << status << " " << status_text << "\r\n"
            << "Content-Type: application/json; charset=utf-8\r\n"
            << "Content-Length: " << body.size() << "\r\n"
            << "Server: klib-http/2.3.0\r\n"
            << "X-Content-Type-Options: nosniff\r\n"
            << "Connection: close\r\n\r\n"
            << body;
        return oss.str();
    }
};

std::string load_token(const std::string& token_file) {
    if (const char* env_tok = std::getenv("KLIB_HTTP_TOKEN"); env_tok && *env_tok) {
        return trim(env_tok);
    }
    std::ifstream ifs(token_file);
    if (!ifs.is_open()) {
        return {};
    }
    std::string line;
    while (std::getline(ifs, line)) {
        line = trim(line);
        if (line.empty() || line[0] == '#') continue;
        if (line.rfind("KLIB_HTTP_TOKEN=", 0) == 0) {
            return trim(line.substr(16));
        }
        return line;
    }
    return {};
}

class HttpBridgeServer {
public:
    HttpBridgeServer(std::string host, uint16_t port, std::string socket_path, std::string token)
        : host_(std::move(host)),
          port_(port),
          socket_path_(std::move(socket_path)),
          token_(std::move(token)) {}

    ~HttpBridgeServer() {
        limpiezaSeguraMemoria(token_);
    }

    int run() {
        g_server_fd = ::socket(AF_INET, SOCK_STREAM, 0);
        if (g_server_fd < 0) {
            std::cerr << "[klib-http] Error creando socket TCP\n";
            return 1;
        }

        int opt = 1;
        ::setsockopt(g_server_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(port_);
        if (::inet_pton(AF_INET, host_.c_str(), &addr.sin_addr) <= 0) {
            std::cerr << "[klib-http] Dirección IP inválida: " << host_ << "\n";
            ::close(g_server_fd);
            return 1;
        }

        if (::bind(g_server_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
            std::cerr << "[klib-http] Error en bind(" << host_ << ":" << port_ << ")\n";
            ::close(g_server_fd);
            return 1;
        }

        if (::listen(g_server_fd, 128) < 0) {
            std::cerr << "[klib-http] Error en listen()\n";
            ::close(g_server_fd);
            return 1;
        }

        std::cout << "[klib-http] Membrana Plasmática REST/JSON activa en http://"
                  << host_ << ":" << port_ << " -> IPC(" << socket_path_ << ")\n";

        while (g_running.load(std::memory_order_acquire)) {
            sockaddr_in client_addr{};
            socklen_t client_len = sizeof(client_addr);
            int client_fd = ::accept(g_server_fd, reinterpret_cast<sockaddr*>(&client_addr), &client_len);
            if (client_fd < 0) {
                if (!g_running.load(std::memory_order_acquire)) break;
                continue;
            }
            std::thread(&HttpBridgeServer::handle_client, this, client_fd).detach();
        }
        return 0;
    }

private:
    std::string host_;
    uint16_t port_;
    std::string socket_path_;
    std::string token_;

    void handle_client(int client_fd) {
        timeval tv{};
        tv.tv_sec = 5;
        tv.tv_usec = 0;
        ::setsockopt(client_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        ::setsockopt(client_fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

        int nodelay = 1;
        ::setsockopt(client_fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));

        std::string raw;
        raw.reserve(4096);
        char buf[4096];
        size_t header_end = std::string::npos;
        size_t content_length = 0;

        while (true) {
            ssize_t n = ::recv(client_fd, buf, sizeof(buf), 0);
            if (n <= 0) break;
            raw.append(buf, static_cast<size_t>(n));
            if (raw.size() > 1024 * 1024) {
                send_response(client_fd, {413, "Payload Too Large", R"({"ok":false,"error":"payload_too_large"})"});
                ::close(client_fd);
                return;
            }
            if (header_end == std::string::npos) {
                header_end = raw.find("\r\n\r\n");
                if (header_end != std::string::npos) {
                    std::string_view hdr_block(raw.data(), header_end);
                    std::string lower_hdr = to_lower(hdr_block);
                    size_t cl_pos = lower_hdr.find("content-length:");
                    if (cl_pos != std::string::npos) {
                        size_t line_end = lower_hdr.find("\r\n", cl_pos);
                        std::string val = trim(lower_hdr.substr(cl_pos + 15, line_end - (cl_pos + 15)));
                        content_length = std::strtoull(val.c_str(), nullptr, 10);
                    }
                }
            }
            if (header_end != std::string::npos && raw.size() >= header_end + 4 + content_length) {
                break;
            }
        }

        if (header_end == std::string::npos) {
            send_response(client_fd, {400, "Bad Request", R"({"ok":false,"error":"malformed_http"})"});
            ::close(client_fd);
            return;
        }

        HttpRequest req;
        if (!parse_request(raw, header_end, content_length, req)) {
            send_response(client_fd, {400, "Bad Request", R"({"ok":false,"error":"invalid_request_line"})"});
            ::close(client_fd);
            return;
        }

        HttpResponse res = route_request(req);
        send_response(client_fd, res);
        ::close(client_fd);
    }

    static void send_response(int fd, const HttpResponse& res) {
        std::string payload = res.serialize();
        size_t sent = 0;
        while (sent < payload.size()) {
            ssize_t n = ::send(fd, payload.data() + sent, payload.size() - sent, MSG_NOSIGNAL);
            if (n <= 0) break;
            sent += static_cast<size_t>(n);
        }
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
        while (line_start < hdr_view.size()) {
            size_t line_end = hdr_view.find("\r\n", line_start);
            if (line_end == std::string_view::npos) line_end = hdr_view.size();
            std::string_view line = hdr_view.substr(line_start, line_end - line_start);
            size_t colon = line.find(':');
            if (colon != std::string_view::npos) {
                req.headers[to_lower(trim(line.substr(0, colon)))] = trim(line.substr(colon + 1));
            }
            line_start = line_end + 2;
        }

        if (raw.size() >= header_end + 4) {
            size_t avail = raw.size() - (header_end + 4);
            req.body = raw.substr(header_end + 4, std::min(avail, content_length));
        }
        return true;
    }

    bool is_authorized(const HttpRequest& req) const {
        auto it = req.headers.find("authorization");
        if (it == req.headers.end()) return false;
        std::string_view auth = it->second;
        constexpr std::string_view prefix = "Bearer ";
        if (auth.size() <= prefix.size()) return false;
        if (to_lower(auth.substr(0, prefix.size())) != "bearer ") return false;
        std::string_view provided = auth.substr(prefix.size());
        return comparacionConstante(provided, token_);
    }

    HttpResponse route_request(const HttpRequest& req) {
        if (!is_authorized(req)) {
            return {401, "Unauthorized", R"({"ok":false,"error":"unauthorized"})"};
        }

        std::string vault = "default";
        if (auto it = req.query.find("vault"); it != req.query.end() && !it->second.empty()) {
            vault = it->second;
        } else if (auto hit = req.headers.find("x-klib-vault"); hit != req.headers.end() && !hit->second.empty()) {
            vault = hit->second;
        }

        if (!klib::ipc::nombreBovedaValido(vault)) {
            return {400, "Bad Request", R"({"ok":false,"error":"invalid_vault_name"})"};
        }

        klib::ipc::VorClient client(vault, socket_path_);
        auto parts = split_path(req.path);

        // GET /v1/health
        if (req.method == "GET" && parts.size() == 2 && parts[0] == "v1" && parts[1] == "health") {
            bool alive = client.ping();
            return {alive ? 200 : 503, alive ? "OK" : "Service Unavailable",
                    std::string("{\"ok\":") + (alive ? "true" : "false") +
                    ",\"service\":\"klib-http\",\"version\":\"2.3.0\",\"vault\":\"" + json_escape(vault) + "\"}"};
        }

        // GET /v1/stats
        if (req.method == "GET" && parts.size() == 2 && parts[0] == "v1" && parts[1] == "stats") {
            klib::ipc::TelemetriaRemota tel{};
            if (!client.telemetria(tel)) {
                return {502, "Bad Gateway", R"({"ok":false,"error":"ipc_telemetry_failed"})"};
            }
            std::ostringstream oss;
            oss << "{\"ok\":true,\"vault\":\"" << json_escape(vault) << "\","
                << "\"tamano_pagina_bytes\":" << tel.tamano_pagina_bytes << ","
                << "\"bloques_anclados_mlock\":" << tel.bloques_anclados_mlock << ","
                << "\"bloques_excluidos_dump\":" << tel.bloques_excluidos_dump << ","
                << "\"degradaciones_mlock\":" << tel.degradaciones_mlock << ","
                << "\"bovedas_activas\":" << tel.bovedas_activas << ","
                << "\"total_records\":" << client.totalRecords() << "}";
            return {200, "OK", oss.str()};
        }

        // POST /v1/save
        if (req.method == "POST" && parts.size() == 2 && parts[0] == "v1" && parts[1] == "save") {
            bool ok = client.saveNow();
            if (!ok) {
                return {502, "Bad Gateway", R"({"ok":false,"error":"save_failed"})"};
            }
            return {200, "OK", "{\"ok\":true,\"saved\":true,\"vault\":\"" + json_escape(vault) + "\"}"};
        }

        // GET /v1/tables
        if (req.method == "GET" && parts.size() == 2 && parts[0] == "v1" && parts[1] == "tables") {
            auto tbls = client.tables();
            std::ostringstream oss;
            oss << "{\"ok\":true,\"vault\":\"" << json_escape(vault) << "\",\"tables\":[";
            for (size_t i = 0; i < tbls.size(); ++i) {
                if (i > 0) oss << ",";
                oss << "\"" << json_escape(tbls[i]) << "\"";
            }
            oss << "]}";
            return {200, "OK", oss.str()};
        }

        // POST /v1/tables/{table} | DELETE /v1/tables/{table}
        if (parts.size() == 3 && parts[0] == "v1" && parts[1] == "tables") {
            const std::string& table = parts[2];
            if (req.method == "POST") {
                bool ok = client.createTable(table);
                return {ok ? 201 : 400, ok ? "Created" : "Bad Request",
                        std::string("{\"ok\":") + (ok ? "true" : "false") +
                        ",\"table\":\"" + json_escape(table) + "\"}"};
            }
            if (req.method == "DELETE") {
                bool ok = client.dropTable(table);
                return {ok ? 200 : 404, ok ? "OK" : "Not Found",
                        std::string("{\"ok\":") + (ok ? "true" : "false") +
                        ",\"dropped\":\"" + json_escape(table) + "\"}"};
            }
        }

        // POST /v1/kv/{table}/purge -> purgarAnterioresA(table, before_ns)
        if (req.method == "POST" && parts.size() == 4 && parts[0] == "v1" && parts[1] == "kv" && parts[3] == "purge") {
            const std::string& table = parts[2];
            auto before_ns = extract_json_int(req.body, "before_ns");
            if (!before_ns.has_value()) {
                return {400, "Bad Request", R"({"ok":false,"error":"missing_before_ns"})"};
            }
            std::size_t purged = client.purgarAnterioresA(table, *before_ns);
            return {200, "OK",
                    "{\"ok\":true,\"table\":\"" + json_escape(table) +
                    "\",\"purged\":" + std::to_string(purged) + "}"};
        }

        // GET /v1/kv/{table} -> scanPrefix / scanRange / ultimosN
        if (req.method == "GET" && parts.size() == 3 && parts[0] == "v1" && parts[1] == "kv") {
            const std::string& table = parts[2];
            std::size_t limit = 0;
            if (auto it_lim = req.query.find("limit"); it_lim != req.query.end()) {
                limit = std::strtoull(it_lim->second.c_str(), nullptr, 10);
            }

            std::vector<klib::VorDB::ResultadoConsulta> items;
            if (auto it_last = req.query.find("last"); it_last != req.query.end()) {
                std::size_t n = std::strtoull(it_last->second.c_str(), nullptr, 10);
                items = client.ultimosN(table, n > 0 ? n : 10);
            } else if (req.query.contains("start") || req.query.contains("end")) {
                std::string start_k = req.query.contains("start") ? req.query.at("start") : "";
                std::string end_k = req.query.contains("end") ? req.query.at("end") : "\xFF";
                items = client.scanRange(table, start_k, end_k, limit);
            } else {
                std::string prefix = req.query.contains("prefix") ? req.query.at("prefix") : "";
                items = client.scanPrefix(table, prefix, limit);
            }

            std::ostringstream oss;
            oss << "{\"ok\":true,\"table\":\"" << json_escape(table) << "\",\"count\":" << items.size() << ",\"items\":[";
            for (size_t i = 0; i < items.size(); ++i) {
                if (i > 0) oss << ",";
                oss << "{\"key\":\"" << json_escape(items[i].clave) << "\","
                    << "\"type\":\"" << celda_tipo_nombre(items[i].valor) << "\","
                    << "\"value\":" << celda_to_json_value(items[i].valor) << ","
                    << "\"timestamp_ns\":" << items[i].timestamp_ns << "}";
            }
            oss << "]}";
            return {200, "OK", oss.str()};
        }

        // /v1/kv/{table}/{key} -> GET, PUT, POST, DELETE
        if (parts.size() == 4 && parts[0] == "v1" && parts[1] == "kv") {
            const std::string& table = parts[2];
            const std::string& key = parts[3];

            if (req.method == "GET") {
                klib::VorCelda salida{};
                if (!client.get(table, key, salida)) {
                    return {404, "Not Found", R"({"ok":false,"error":"key_not_found"})"};
                }
                return {200, "OK",
                        "{\"ok\":true,\"table\":\"" + json_escape(table) +
                        "\",\"key\":\"" + json_escape(key) +
                        "\",\"type\":\"" + celda_tipo_nombre(salida) +
                        "\",\"value\":" + celda_to_json_value(salida) + "}"};
            }

            if (req.method == "PUT" || req.method == "POST") {
                auto val = extract_json_string(req.body, "value");
                if (!val.has_value()) {
                    if (!req.body.empty() && req.body.front() != '{') {
                        val = req.body;
                    } else {
                        return {400, "Bad Request", R"({"ok":false,"error":"missing_value_field"})"};
                    }
                }
                std::string type_hint = extract_json_string(req.body, "type").value_or("string");
                klib::VorCelda celda = json_to_celda(*val, type_hint);

                if (!client.put(table, key, celda)) {
                    return {502, "Bad Gateway", R"({"ok":false,"error":"put_failed"})"};
                }
                return {200, "OK",
                        "{\"ok\":true,\"table\":\"" + json_escape(table) +
                        "\",\"key\":\"" + json_escape(key) +
                        "\",\"type\":\"" + celda_tipo_nombre(celda) + "\"}"};
            }

            if (req.method == "DELETE") {
                if (!client.erase(table, key)) {
                    return {404, "Not Found", R"({"ok":false,"error":"key_not_found"})"};
                }
                return {200, "OK",
                        "{\"ok\":true,\"deleted\":true,\"table\":\"" + json_escape(table) +
                        "\",\"key\":\"" + json_escape(key) + "\"}"};
            }
        }

        return {404, "Not Found", R"({"ok":false,"error":"route_not_found"})"};
    }
};

} // namespace

int main(int argc, char* argv[]) {
    std::string host = "127.0.0.1";
    uint16_t port = 8085;
    std::string socket_path = "/run/klibd/vortex.sock";
    std::string token_file = "/etc/klibd/http.token";

    for (int i = 1; i < argc; ++i) {
        std::string_view arg = argv[i];
        if (arg == "--host" && i + 1 < argc) {
            host = argv[++i];
        } else if (arg == "--port" && i + 1 < argc) {
            port = static_cast<uint16_t>(std::stoi(argv[++i]));
        } else if (arg == "--socket" && i + 1 < argc) {
            socket_path = argv[++i];
        } else if (arg == "--token-file" && i + 1 < argc) {
            token_file = argv[++i];
        }
    }

    std::string token = load_token(token_file);
    if (token.size() < 32) {
        std::cerr << "[klib-http] Error fatal: Token ausente o demasiado corto (<32 chars). "
                  << "Configure KLIB_HTTP_TOKEN o " << token_file << "\n";
        return 1;
    }

    std::signal(SIGINT, signal_handler);
    std::signal(SIGTERM, signal_handler);
    std::signal(SIGPIPE, SIG_IGN);

    HttpBridgeServer server(host, port, socket_path, std::move(token));
    return server.run();
}
