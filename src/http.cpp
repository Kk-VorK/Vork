// src/klib_http.cpp
// Versión: v2.5.0 — Membrana Plasmática REST/JSON + Panel Web de Observabilidad
// C++23 puro (cero dependencias externas) | Raspberry Pi 5 (ARM64) | Debian 13 (Trixie)

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <cctype>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <map>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

#include "klib/ipc/client.hpp"
#include "klib/ipc/protocol.hpp"
#include "klib/math/space.hpp"
#include "klib/sys/moment.hpp"

namespace {

constexpr std::size_t MAX_CLIENTES = 128;
constexpr std::size_t MAX_HEADER_BYTES = 64 * 1024;
constexpr std::size_t MAX_BODY_BYTES = 1024 * 1024;
constexpr std::size_t MAX_HEADER_COUNT = 64;
constexpr std::size_t DEFAULT_LIST_LIMIT = 100;
constexpr std::size_t MAX_LIST_LIMIT = 1000;
constexpr std::chrono::milliseconds REQUEST_DEADLINE{15000};

inline constexpr std::string_view CABECERA_CSP =
    "default-src 'self'; script-src 'self'; style-src 'self'; "
    "img-src 'self' data:; object-src 'none'; base-uri 'none'; "
    "frame-ancestors 'none'; form-action 'self'";

std::atomic<bool> g_running{true};
std::atomic<int> g_server_fd{-1};
std::atomic<std::size_t> g_clientes_activos{0};

void signal_handler(int) {
    g_running.store(false, std::memory_order_release);
    const int fd = g_server_fd.exchange(-1);
    if (fd >= 0) {
        ::shutdown(fd, SHUT_RDWR);
        ::close(fd);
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

// ============================================================================
// Serialización y Deserialización Nativa de VorCelda (incluye R3 y Moment)
// ============================================================================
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
        } else if constexpr (std::is_same_v<T, klib::R3>) {
            std::ostringstream oss;
            oss << "[" << v.x().value() << "," << v.y().value() << "," << v.z().value() << "]";
            return oss.str();
        } else if constexpr (std::is_same_v<T, klib::Moment>) {
            const auto valor = [](const auto& x) -> std::string {
                std::ostringstream out;
                out << x;
                return out.str();
            };
            const auto num = [&](const auto& opt) -> std::string {
                return opt ? valor(*opt) : std::string("null");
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
                << "\"mem_used_mb\":" << (mem ? valor(mem->used_mb) : "null") << ","
                << "\"mem_total_mb\":" << (mem ? valor(mem->total_mb) : "null") << ","
                << "\"mem_percent\":" << (mem ? valor(mem->usage_percent) : "null") << ","
                << "\"disk_used_gb\":" << (disk ? valor(disk->used_gb) : "null") << ","
                << "\"disk_total_gb\":" << (disk ? valor(disk->total_gb) : "null") << ","
                << "\"disk_percent\":" << (disk ? valor(disk->usage_percent) : "null") << ","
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

std::optional<klib::R3> parse_r3_array(std::string_view raw) {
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
    klib::R3 vec(coords[0], coords[1], coords[2]);
    if (!klib::VortexTraits<klib::R3>::validar(vec)) return std::nullopt;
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

std::optional<klib::VorCelda> json_to_celda(std::string_view raw_val, std::string_view type_hint) {
    if (type_hint == "int" || type_hint == "i64") {
        char* endp = nullptr;
        std::string s = trim(raw_val);
        long long v = std::strtoll(s.c_str(), &endp, 10);
        if (endp == s.c_str()) return std::nullopt;
        return klib::VorCelda{static_cast<int64_t>(v)};
    } else if (type_hint == "float" || type_hint == "double" || type_hint == "f64") {
        char* endp = nullptr;
        std::string s = trim(raw_val);
        double v = std::strtod(s.c_str(), &endp);
        if (endp == s.c_str()) return std::nullopt;
        return klib::VorCelda{v};
    } else if (type_hint == "bool") {
        std::string lw = to_lower(trim(raw_val));
        return klib::VorCelda{lw == "true" || lw == "1"};
    } else if (type_hint == "r3") {
        auto vec = parse_r3_array(raw_val);
        if (!vec.has_value()) return std::nullopt;
        return klib::VorCelda{*vec};
    } else if (type_hint == "moment") {
        std::string lbl = trim(raw_val);
        if (lbl.empty() || lbl == "now" || lbl == "auto") lbl = "http_snapshot";
        klib::Moment m = klib::Moment::capture(lbl);
        if (!klib::VortexTraits<klib::Moment>::validar(m)) return std::nullopt;
        return klib::VorCelda{std::move(m)};
    } else if (type_hint == "bytes" || type_hint == "hex") {
        auto bytes = parse_hex_bytes(raw_val);
        if (!bytes.has_value()) return std::nullopt;
        return klib::VorCelda{std::move(*bytes)};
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

// Extrae un valor JSON asociado a "key" solo en el nivel superior (evita confusión
// con claves anidadas o texto dentro de valores).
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

    // Caso 1: Cadena entre comillas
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

    // Caso 2: Array [...] u Objeto {...}
    if (json[pos] == '[' || json[pos] == '{') {
        char open_ch = json[pos];
        char close_ch = (open_ch == '[') ? ']' : '}';
        int depth = 0;
        bool in_str = false;
        for (size_t i = pos; i < json.size(); ++i) {
            if (json[i] == '\\' && in_str) { ++i; continue; }
            if (json[i] == '"') {
                in_str = !in_str;
            } else if (!in_str) {
                if (json[i] == open_ch) ++depth;
                else if (json[i] == close_ch) {
                    --depth;
                    if (depth == 0) {
                        return std::string(json.substr(pos, i - pos + 1));
                    }
                }
            }
        }
        return std::nullopt;
    }

    // Caso 3: Número, booleano o null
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
// Panel Web: shell mínimo de login (público) + panel/JS de API (autenticados)
// ============================================================================
constexpr std::string_view LOGIN_HTML = R"HTML(<!DOCTYPE html>
<html lang="es">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1.0">
<title>klib — Acceso</title>
<link rel="stylesheet" href="/ui/style.css">
</head>
<body>
<div class="container login-container">
  <div class="panel login-box">
    <h1>Acceso a klib</h1>
    <p class="muted">Introduce el token Bearer para abrir el panel.</p>
    <form id="login-form" class="form-row">
      <input type="password" id="token" placeholder="Bearer token" autocomplete="off" required>
      <input type="text" id="vault" value="default" placeholder="Bóveda" size="12">
      <button type="submit">Conectar</button>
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
$('vault').value = sessionStorage.getItem('klib_vault') || 'default';
$('login-form').addEventListener('submit', async ev => {
  ev.preventDefault();
  const tok = $('token').value.trim();
  $('status-msg').textContent = 'Verificando...';
  try {
    const res = await fetch('/ui/login', {
      method: 'POST',
      headers: { 'Authorization': 'Bearer ' + tok }
    });
    if (!res.ok) throw new Error('Token inválido');
    sessionStorage.setItem('klib_vault', $('vault').value.trim() || 'default');
    $('token').value = '';
    location.reload();
  } catch (e) {
    $('status-msg').textContent = e.message;
  }
});
)JS";

constexpr std::string_view DASHBOARD_HTML = R"HTML(<!DOCTYPE html>
<html lang="es">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1.0">
<title>klib — Panel de Observabilidad Celular</title>
<link rel="stylesheet" href="/ui/style.css">
</head>
<body>
<div class="container">
  <header>
    <div>
      <h1>klib <span class="badge">Membrana Plasmática</span></h1>
    </div>
    <div class="auth-bar">
      <input type="text" id="vault" value="default" placeholder="Bóveda" size="12">
      <button id="btn-connect" type="button">Conectar</button>
      <button id="btn-save" class="sec" type="button">Volcar .k</button>
      <button id="btn-logout" class="sec" type="button">Salir</button>
    </div>
  </header>

  <div id="status-msg">Sesión activa. Pulsa Conectar para cargar telemetría y bóvedas.</div>

  <div class="grid">
    <div class="card"><h3>Página Kernel ARM64</h3><div class="val" id="m-page">—</div><div class="sub">Alineación memguard</div></div>
    <div class="card"><h3>Bloques mlock / NoDump</h3><div class="val" id="m-mlock">—</div><div class="sub" id="m-deg">Degradaciones: —</div></div>
    <div class="card"><h3>CPU &amp; Frecuencia RPi 5</h3><div class="val" id="m-cpu">—</div><div class="sub" id="m-load">Load 1m: —</div></div>
    <div class="card"><h3>RAM &amp; Disco Raíz</h3><div class="val" id="m-ram">—</div><div class="sub" id="m-disk">Disco: —</div></div>
  </div>

  <div class="panel">
    <div class="panel-head">
      <h2>Explorador Multi-Tabla y Celdas Tipadas</h2>
      <div class="form-row form-inline">
        <select id="table-select"></select>
        <input type="text" id="new-table" placeholder="Nueva tabla..." size="14">
        <button id="btn-create-table" class="sec" type="button">+ Tabla</button>
        <button id="btn-capture-moment" class="sec" type="button">Capturar Moment</button>
      </div>
    </div>

    <div class="form-row">
      <input type="text" id="kv-key" placeholder="Clave (ej. vector_pos)" size="18">
      <select id="kv-type">
        <option value="string">string</option>
        <option value="i64">i64 (int)</option>
        <option value="f64">f64 (float)</option>
        <option value="bool">bool</option>
        <option value="r3">r3 ([x,y,z])</option>
        <option value="moment">moment (snapshot)</option>
        <option value="bytes">bytes (0xhex)</option>
      </select>
      <input type="text" id="kv-val" placeholder='Valor (ej. [1.5, -2.0, 9.8] o "now")' size="30">
      <button id="btn-put" type="button">Guardar Celda</button>
    </div>

    <table>
      <thead>
        <tr><th>Clave</th><th>Tipo</th><th>Valor Serializado</th><th>Timestamp (ns)</th><th>Acción</th></tr>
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
$('vault').value = sessionStorage.getItem('klib_vault') || 'default';

async function api(path, opts = {}) {
  const vault = $('vault').value.trim() || 'default';
  sessionStorage.setItem('klib_vault', vault);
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
    $('m-page').textContent = `${stats.tamano_pagina_bytes} B`;
    $('m-mlock').textContent = `${stats.bloques_anclados_mlock} / ${stats.bloques_excluidos_dump}`;
    $('m-deg').textContent = `Degradaciones: ${stats.degradaciones_mlock} | Registros: ${stats.total_records}`;
    const m = hw.moment;
    $('m-cpu').textContent = `${m.cpu_temp_c.toFixed(1)} °C`;
    $('m-load').textContent = `${m.cpu_freq_mhz} MHz | Load: ${m.load_1m.toFixed(2)}`;
    $('m-ram').textContent = `${m.mem_used_mb}/${m.mem_total_mb} MB`;
    $('m-disk').textContent = `Disco: ${m.disk_used_gb.toFixed(1)}/${m.disk_total_gb.toFixed(1)} GB (${m.disk_percent.toFixed(0)}%)`;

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
    $('status-msg').textContent = `Conectado a bóveda "${$('vault').value}" — Uptime: ${m.uptime}`;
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
      btn.textContent = 'Borrar';
      btn.addEventListener('click', () => delKey(it.key));
      tdAct.appendChild(btn);
      tr.appendChild(tdAct);
      tbody.appendChild(tr);
    });
  } catch (e) {
    $('status-msg').textContent = `Error cargando claves: ${e.message}`;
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
  $('status-msg').textContent = `Volcado atómico completado en bóveda "${res.vault}".`;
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
            << "Server: klib-http\r\n"
            << "X-Content-Type-Options: nosniff\r\n"
            << "X-Frame-Options: DENY\r\n"
            << "Cache-Control: no-store\r\n"
            << "Referrer-Policy: no-referrer\r\n"
            << "Permissions-Policy: geolocation=(), microphone=(), camera=()\r\n"
            << "Content-Security-Policy: " << CABECERA_CSP << "\r\n";
        if (!set_cookie.empty()) oss << "Set-Cookie: " << set_cookie << "\r\n";
        oss << "Connection: close\r\n\r\n" << body;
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
        const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0) {
            std::cerr << "[klib-http] Error creando socket TCP\n";
            return 1;
        }
        g_server_fd.store(fd);

        int opt = 1;
        ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(port_);
        if (::inet_pton(AF_INET, host_.c_str(), &addr.sin_addr) <= 0) {
            std::cerr << "[klib-http] Dirección IP inválida: " << host_ << "\n";
            ::close(fd);
            return 1;
        }

        if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
            std::cerr << "[klib-http] Error en bind(" << host_ << ":" << port_ << ")\n";
            ::close(fd);
            return 1;
        }

        if (::listen(fd, 128) < 0) {
            std::cerr << "[klib-http] Error en listen()\n";
            ::close(fd);
            return 1;
        }

        std::cout << "[klib-http] Membrana Plasmática REST/JSON + UI activa en http://"
                  << host_ << ":" << port_ << " -> IPC(" << socket_path_ << ")\n";

        while (g_running.load(std::memory_order_acquire)) {
            sockaddr_in client_addr{};
            socklen_t client_len = sizeof(client_addr);
            const int client_fd = ::accept(fd, reinterpret_cast<sockaddr*>(&client_addr), &client_len);
            if (client_fd < 0) {
                if (!g_running.load(std::memory_order_acquire)) break;
                continue;
            }
            if (g_clientes_activos.load(std::memory_order_relaxed) >= MAX_CLIENTES) {
                send_response(client_fd, {503, "Service Unavailable", "application/json",
                                          R"({"ok":false,"error":"too_many_connections"})"});
                ::close(client_fd);
                continue;
            }
            g_clientes_activos.fetch_add(1, std::memory_order_relaxed);
            std::thread(&HttpBridgeServer::handle_client, this, client_fd).detach();
        }
        return 0;
    }

private:
    struct Sesion {
        std::string token;
        std::chrono::steady_clock::time_point expira;
    };
    static constexpr std::chrono::seconds SESION_TTL{3600};
    static constexpr std::string_view COOKIE_SESION = "klib_session";

    std::string host_;
    uint16_t port_;
    std::string socket_path_;
    std::string token_;
    mutable std::mutex mtx_sesiones_;
    std::unordered_map<std::string, Sesion> sesiones_;

    struct ClienteGuard {
        ~ClienteGuard() { g_clientes_activos.fetch_sub(1, std::memory_order_relaxed); }
    };

    [[nodiscard]] static std::string generarIdSesion() {
        std::array<uint8_t, 32> bytes{};
        const int fd = ::open("/dev/urandom", O_RDONLY | O_CLOEXEC);
        if (fd < 0) return {};
        std::size_t leidos = 0;
        while (leidos < bytes.size()) {
            const ssize_t n = ::read(fd, bytes.data() + leidos, bytes.size() - leidos);
            if (n <= 0) break;
            leidos += static_cast<std::size_t>(n);
        }
        ::close(fd);
        if (leidos != bytes.size()) return {};
        static constexpr char HEX[] = "0123456789abcdef";
        std::string id;
        id.reserve(bytes.size() * 2);
        for (uint8_t b : bytes) {
            id.push_back(HEX[b >> 4]);
            id.push_back(HEX[b & 0x0F]);
        }
        return id;
    }

    [[nodiscard]] std::string crearSesion() {
        const auto ahora = std::chrono::steady_clock::now();
        std::lock_guard lock(mtx_sesiones_);
        for (auto it = sesiones_.begin(); it != sesiones_.end();) {
            it = (it->second.expira <= ahora) ? sesiones_.erase(it) : std::next(it);
        }
        const std::string id = generarIdSesion();
        if (!id.empty()) sesiones_[id] = {token_, ahora + SESION_TTL};
        return id;
    }

    [[nodiscard]] bool validarSesion(std::string_view id) const {
        if (id.empty()) return false;
        std::lock_guard lock(mtx_sesiones_);
        const auto it = sesiones_.find(std::string(id));
        if (it == sesiones_.end() || it->second.expira <= std::chrono::steady_clock::now()) return false;
        return comparacionConstante(it->second.token, token_);
    }

    void invalidarSesion(std::string_view id) {
        if (id.empty()) return;
        std::lock_guard lock(mtx_sesiones_);
        sesiones_.erase(std::string(id));
    }

    [[nodiscard]] static std::string cookieValor(const HttpRequest& req, std::string_view nombre) {
        const auto it = req.headers.find("cookie");
        if (it == req.headers.end()) return {};
        std::string_view cookies = it->second;
        while (!cookies.empty()) {
            const auto semi = cookies.find(';');
            const std::string par = trim(cookies.substr(0, semi));
            cookies = (semi == std::string_view::npos) ? std::string_view{} : cookies.substr(semi + 1);
            const auto eq = par.find('=');
            if (eq != std::string_view::npos && trim(std::string_view(par).substr(0, eq)) == nombre) {
                return trim(std::string_view(par).substr(eq + 1));
            }
        }
        return {};
    }

    [[nodiscard]] bool tieneBearerValido(const HttpRequest& req) const {
        const auto it = req.headers.find("authorization");
        if (it == req.headers.end()) return false;
        std::string_view auth = it->second;
        constexpr std::string_view prefix = "Bearer ";
        if (auth.size() <= prefix.size()) return false;
        if (to_lower(auth.substr(0, prefix.size())) != "bearer ") return false;
        return comparacionConstante(auth.substr(prefix.size()), token_);
    }

    void handle_client(int client_fd) {
        ClienteGuard guard;
        const auto deadline = std::chrono::steady_clock::now() + REQUEST_DEADLINE;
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
        bool error_cl = false;
        bool timeout = false;

        while (true) {
            if (std::chrono::steady_clock::now() >= deadline) {
                timeout = true;
                break;
            }
            const ssize_t n = ::recv(client_fd, buf, sizeof(buf), 0);
            if (n <= 0) break;
            raw.append(buf, static_cast<std::size_t>(n));
            if (header_end == std::string::npos) {
                header_end = raw.find("\r\n\r\n");
                if (header_end != std::string::npos) {
                    if (header_end > MAX_HEADER_BYTES) {
                        send_response(client_fd, {431, "Request Header Fields Too Large", "application/json",
                                                  R"({"ok":false,"error":"headers_too_large"})"});
                        ::close(client_fd);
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
                ::close(client_fd);
                return;
            }
            if (header_end != std::string::npos && raw.size() >= header_end + 4 + content_length) {
                break;
            }
        }

        if (timeout) {
            send_response(client_fd, {408, "Request Timeout", "application/json", R"({"ok":false,"error":"request_timeout"})"});
            ::close(client_fd);
            return;
        }
        if (error_cl) {
            send_response(client_fd, {400, "Bad Request", "application/json", R"({"ok":false,"error":"invalid_content_length"})"});
            ::close(client_fd);
            return;
        }
        if (header_end == std::string::npos) {
            send_response(client_fd, {400, "Bad Request", "application/json", R"({"ok":false,"error":"malformed_http"})"});
            ::close(client_fd);
            return;
        }

        HttpRequest req;
        if (!parse_request(raw, header_end, content_length, req)) {
            send_response(client_fd, {400, "Bad Request", "application/json", R"({"ok":false,"error":"invalid_request_line"})"});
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

    [[nodiscard]] bool is_authorized(const HttpRequest& req) const {
        if (tieneBearerValido(req)) return true;
        return validarSesion(cookieValor(req, COOKIE_SESION));
    }

    [[nodiscard]] static std::string cookieSesion(std::string_view id, int max_age) {
        std::string c(COOKIE_SESION);
        c += '=';
        c += id;
        c += "; HttpOnly; SameSite=Strict; Path=/; Max-Age=";
        c += std::to_string(max_age);
        return c;
    }

    HttpResponse route_request(const HttpRequest& req) {
        // Assets estáticos del shell de login (sin información de endpoints ni configuración)
        if (req.method == "GET" && req.path == "/ui/style.css") {
            return {200, "OK", "text/css; charset=utf-8", std::string(DASHBOARD_CSS)};
        }
        if (req.method == "GET" && req.path == "/ui/login.js") {
            return {200, "OK", "application/javascript; charset=utf-8", std::string(LOGIN_JS)};
        }

        // Login: valida Bearer y emite cookie de sesión HttpOnly (la API y el panel la usan)
        if (req.method == "POST" && req.path == "/ui/login") {
            if (!tieneBearerValido(req)) {
                return {401, "Unauthorized", "application/json", R"({"ok":false,"error":"unauthorized"})"};
            }
            const std::string id = crearSesion();
            if (id.empty()) {
                return {503, "Service Unavailable", "application/json", R"({"ok":false,"error":"session_unavailable"})"};
            }
            HttpResponse res{200, "OK", "application/json", R"({"ok":true})"};
            res.set_cookie = cookieSesion(id, static_cast<int>(SESION_TTL.count()));
            return res;
        }
        if (req.method == "POST" && req.path == "/ui/logout") {
            invalidarSesion(cookieValor(req, COOKIE_SESION));
            HttpResponse res{200, "OK", "application/json", R"({"ok":true})"};
            res.set_cookie = cookieSesion("", 0);
            return res;
        }

        // Panel web: shell mínimo sin autenticar; HTML/JS completos solo con sesión válida
        if (req.method == "GET" && (req.path == "/" || req.path == "/ui")) {
            if (!is_authorized(req)) {
                return {200, "OK", "text/html; charset=utf-8", std::string(LOGIN_HTML)};
            }
            return {200, "OK", "text/html; charset=utf-8", std::string(DASHBOARD_HTML)};
        }
        if (req.method == "GET" && req.path == "/ui/app.js") {
            if (!is_authorized(req)) {
                return {401, "Unauthorized", "application/json", R"({"ok":false,"error":"unauthorized"})"};
            }
            return {200, "OK", "application/javascript; charset=utf-8", std::string(DASHBOARD_JS)};
        }

        if (!is_authorized(req)) {
            return {401, "Unauthorized", "application/json", R"({"ok":false,"error":"unauthorized"})"};
        }

        std::string vault = "default";
        if (auto it = req.query.find("vault"); it != req.query.end() && !it->second.empty()) {
            vault = it->second;
        } else if (auto hit = req.headers.find("x-klib-vault"); hit != req.headers.end() && !hit->second.empty()) {
            vault = hit->second;
        }

        if (!klib::ipc::nombreBovedaValido(vault)) {
            return {400, "Bad Request", "application/json", R"({"ok":false,"error":"invalid_vault_name"})"};
        }

        klib::ipc::VorClient client(vault, socket_path_);
        auto parts = split_path(req.path);

        // GET /v1/health
        if (req.method == "GET" && parts.size() == 2 && parts[0] == "v1" && parts[1] == "health") {
            bool alive = client.ping();
            return {alive ? 200 : 503, alive ? "OK" : "Service Unavailable", "application/json",
                    std::string("{\"ok\":") + (alive ? "true" : "false") +
                    ",\"service\":\"klib-http\",\"version\":\"2.5.0\",\"vault\":\"" + json_escape(vault) + "\"}"};
        }

        // GET /v1/stats
        if (req.method == "GET" && parts.size() == 2 && parts[0] == "v1" && parts[1] == "stats") {
            klib::ipc::TelemetriaRemota tel{};
            if (!client.telemetria(tel)) {
                return {502, "Bad Gateway", "application/json", R"({"ok":false,"error":"ipc_telemetry_failed"})"};
            }
            std::ostringstream oss;
            oss << "{\"ok\":true,\"vault\":\"" << json_escape(vault) << "\","
                << "\"tamano_pagina_bytes\":" << tel.tamano_pagina_bytes << ","
                << "\"bloques_anclados_mlock\":" << tel.bloques_anclados_mlock << ","
                << "\"bloques_excluidos_dump\":" << tel.bloques_excluidos_dump << ","
                << "\"degradaciones_mlock\":" << tel.degradaciones_mlock << ","
                << "\"bovedas_activas\":" << tel.bovedas_activas << ","
                << "\"total_records\":" << client.totalRecords() << "}";
            return {200, "OK", "application/json", oss.str()};
        }

        // GET /v1/hardware -> Instantánea Moment en tiempo real de la Raspberry Pi 5
        if (req.method == "GET" && parts.size() == 2 && parts[0] == "v1" && parts[1] == "hardware") {
            klib::Moment snap = klib::Moment::capture("live_telemetry");
            klib::VorCelda celda{snap};
            return {200, "OK", "application/json",
                    "{\"ok\":true,\"moment\":" + celda_to_json_value(celda) + "}"};
        }

        // POST /v1/save
        if (req.method == "POST" && parts.size() == 2 && parts[0] == "v1" && parts[1] == "save") {
            if (!client.saveNow()) {
                return {502, "Bad Gateway", "application/json", R"({"ok":false,"error":"save_failed"})"};
            }
            return {200, "OK", "application/json", "{\"ok\":true,\"saved\":true,\"vault\":\"" + json_escape(vault) + "\"}"};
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
            return {200, "OK", "application/json", oss.str()};
        }

        // POST /v1/tables/{table} | DELETE /v1/tables/{table}
        if (parts.size() == 3 && parts[0] == "v1" && parts[1] == "tables") {
            const std::string& table = parts[2];
            if (!klib::ipc::nombreTablaValido(table)) {
                return {400, "Bad Request", "application/json", R"({"ok":false,"error":"invalid_table_name"})"};
            }
            if (req.method == "POST") {
                bool ok = client.createTable(table);
                return {ok ? 201 : 400, ok ? "Created" : "Bad Request", "application/json",
                        std::string("{\"ok\":") + (ok ? "true" : "false") +
                        ",\"table\":\"" + json_escape(table) + "\"}"};
            }
            if (req.method == "DELETE") {
                bool ok = client.dropTable(table);
                return {ok ? 200 : 404, ok ? "OK" : "Not Found", "application/json",
                        std::string("{\"ok\":") + (ok ? "true" : "false") +
                        ",\"dropped\":\"" + json_escape(table) + "\"}"};
            }
        }

        // POST /v1/kv/{table}/purge
        if (req.method == "POST" && parts.size() == 4 && parts[0] == "v1" && parts[1] == "kv" && parts[3] == "purge") {
            const std::string& table = parts[2];
            if (!klib::ipc::nombreTablaValido(table)) {
                return {400, "Bad Request", "application/json", R"({"ok":false,"error":"invalid_table_name"})"};
            }
            auto before_ns = extract_json_int(req.body, "before_ns");
            if (!before_ns.has_value()) {
                return {400, "Bad Request", "application/json", R"({"ok":false,"error":"missing_before_ns"})"};
            }
            std::size_t purged = client.purgarAnterioresA(table, *before_ns);
            return {200, "OK", "application/json",
                    "{\"ok\":true,\"table\":\"" + json_escape(table) +
                    "\",\"purged\":" + std::to_string(purged) + "}"};
        }

        // GET /v1/kv/{table}
        if (req.method == "GET" && parts.size() == 3 && parts[0] == "v1" && parts[1] == "kv") {
            const std::string& table = parts[2];
            if (!klib::ipc::nombreTablaValido(table)) {
                return {400, "Bad Request", "application/json", R"({"ok":false,"error":"invalid_table_name"})"};
            }
            auto parsearLimite = [](std::string_view sv, std::size_t defecto) -> std::optional<std::size_t> {
                if (sv.empty()) return defecto;
                unsigned long long v = 0;
                const auto [fin, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), v);
                if (ec != std::errc{} || fin != sv.data() + sv.size()) return std::nullopt;
                return std::clamp(static_cast<std::size_t>(v), std::size_t{1}, MAX_LIST_LIMIT);
            };
            const std::size_t limit = req.query.contains("limit")
                                          ? parsearLimite(req.query.at("limit"), DEFAULT_LIST_LIMIT).value_or(0)
                                          : DEFAULT_LIST_LIMIT;
            if (limit == 0) {
                return {400, "Bad Request", "application/json", R"({"ok":false,"error":"invalid_limit"})"};
            }

            std::string start_k = req.query.contains("start") ? req.query.at("start") : "";
            std::string end_k = req.query.contains("end") ? req.query.at("end") : "\xFF";
            std::string prefix = req.query.contains("prefix") ? req.query.at("prefix") : "";
            if (!klib::ipc::textoClaveValido(start_k, true) ||
                !klib::ipc::textoClaveValido(end_k, true) ||
                !klib::ipc::textoClaveValido(prefix, true)) {
                return {400, "Bad Request", "application/json", R"({"ok":false,"error":"invalid_key_filter"})"};
            }

            std::vector<klib::VorDB::ResultadoConsulta> items;
            if (auto it_last = req.query.find("last"); it_last != req.query.end()) {
                const auto n = parsearLimite(it_last->second, DEFAULT_LIST_LIMIT);
                if (!n) {
                    return {400, "Bad Request", "application/json", R"({"ok":false,"error":"invalid_last"})"};
                }
                items = client.ultimosN(table, *n);
            } else if (req.query.contains("start") || req.query.contains("end")) {
                items = client.scanRange(table, start_k, end_k, limit);
            } else {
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
            return {200, "OK", "application/json", oss.str()};
        }

        // /v1/kv/{table}/{key}
        if (parts.size() == 4 && parts[0] == "v1" && parts[1] == "kv") {
            const std::string& table = parts[2];
            const std::string& key = parts[3];
            if (!klib::ipc::nombreTablaValido(table) || !klib::ipc::claveValida(key)) {
                return {400, "Bad Request", "application/json", R"({"ok":false,"error":"invalid_table_or_key"})"};
            }

            if (req.method == "GET") {
                klib::VorCelda salida{};
                if (!client.get(table, key, salida)) {
                    return {404, "Not Found", "application/json", R"({"ok":false,"error":"key_not_found"})"};
                }
                return {200, "OK", "application/json",
                        "{\"ok\":true,\"table\":\"" + json_escape(table) +
                        "\",\"key\":\"" + json_escape(key) +
                        "\",\"type\":\"" + celda_tipo_nombre(salida) +
                        "\",\"value\":" + celda_to_json_value(salida) + "}"};
            }

            if (req.method == "PUT" || req.method == "POST") {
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

                auto celda = json_to_celda(*val, type_hint);
                if (!celda.has_value()) {
                    return {400, "Bad Request", "application/json", R"({"ok":false,"error":"invalid_value_for_type"})"};
                }

                if (!client.put(table, key, *celda)) {
                    return {502, "Bad Gateway", "application/json", R"({"ok":false,"error":"put_failed"})"};
                }
                return {200, "OK", "application/json",
                        "{\"ok\":true,\"table\":\"" + json_escape(table) +
                        "\",\"key\":\"" + json_escape(key) +
                        "\",\"type\":\"" + celda_tipo_nombre(*celda) +
                        "\",\"value\":" + celda_to_json_value(*celda) + "}"};
            }

            if (req.method == "DELETE") {
                if (!client.erase(table, key)) {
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
            int valor = 0;
            const std::string_view sv(argv[++i]);
            const auto [fin, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), valor);
            if (ec != std::errc{} || fin != sv.data() + sv.size() || valor < 1 || valor > 65535) {
                std::cerr << "[klib-http] --port inválido: " << sv << "\n";
                return 1;
            }
            port = static_cast<uint16_t>(valor);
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
