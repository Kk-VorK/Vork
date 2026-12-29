#include <algorithm>
#include <atomic>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cstring>
#include <fstream>
#include <iostream>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

#include "vork/core/platform.hpp"
#include "vork/fs/config.hpp"
#include "vork/ipc/client.hpp"

namespace {

constexpr int MAX_ARGS = 1024;
constexpr std::size_t MAX_BULK = 1024 * 1024;
constexpr std::size_t MAX_LINE = 8 * 1024;
constexpr std::size_t MAX_CLIENTS = 128;
constexpr std::chrono::milliseconds CLIENT_TIMEOUT{15000};
constexpr uint32_t DEFAULT_SCAN_LIMIT = 100;
constexpr uint32_t MAX_SCAN_LIMIT = 1000;

std::atomic<bool> g_running{true};
std::atomic<vork::platform::SocketHandle> g_server_fd{vork::platform::kInvalidSocket};
std::atomic<std::size_t> g_active_clients{0};

void handleSignal() noexcept {
    g_running.store(false);
    const auto fd = g_server_fd.exchange(vork::platform::kInvalidSocket);
    if (fd != vork::platform::kInvalidSocket) {
        vork::platform::shutdown_socket(fd);
        vork::platform::close_socket(fd);
    }
}

bool constantTimeEquals(std::string_view a, std::string_view b) noexcept {
    if (a.empty() || b.empty()) return false;
    volatile uint8_t diff = (a.size() == b.size()) ? 0 : 1;
    for (std::size_t i = 0; i < a.size(); ++i) {
        diff |= static_cast<uint8_t>(static_cast<unsigned char>(a[i]) ^
                                     static_cast<unsigned char>(b[i % b.size()]));
    }
    return diff == 0;
}

[[nodiscard]] bool parseI64(std::string_view sv, int64_t& output) noexcept {
    if (sv.empty()) return false;
    const auto [end, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), output);
    return ec == std::errc{} && end == sv.data() + sv.size();
}

std::string_view trim(std::string_view sv) noexcept {
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) sv.remove_prefix(1);
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) sv.remove_suffix(1);
    return sv;
}

std::string loadToken(const std::string& token_file) {
    if (const char* env_tok = vork::platform::env_value("VORK_REDIS_TOKEN", "KLIB_REDIS_TOKEN")) {
        return std::string(trim(env_tok));
    }
    if (token_file.empty()) return {};
    std::string loaded;
    if (!vork::fs::ConfigFile::loadTextAuto(token_file, loaded, nullptr, nullptr)) return {};
    std::istringstream ifs(loaded);
    std::string line;
    std::string token;
    while (std::getline(ifs, line)) {
        line = std::string(trim(line));
        if (line.empty() || line[0] == '#') continue;
        if (line.rfind("VORK_REDIS_TOKEN=", 0) == 0 ||
            line.rfind("KLIB_REDIS_TOKEN=", 0) == 0) {
            token = std::string(trim(std::string_view(line).substr(17)));
        } else {
            token = line;
        }
        break;
    }
    vork::security::secureZeroRAM(loaded.data(), loaded.size());
    return token;
}

std::string toUpper(std::string_view sv) {
    std::string out(sv);
    for (char& c : out) {
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    return out;
}

int64_t nowSeconds() {
    using namespace std::chrono;
    return duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
}

// ----------------------------------------------------------------------------
// RESP response serializers (REdis Serialization Protocol)
// ----------------------------------------------------------------------------
std::string respSimple(std::string_view msg) {
    return "+" + std::string(msg) + "\r\n";
}

std::string respError(std::string_view msg) {
    return "-ERR " + std::string(msg) + "\r\n";
}

std::string respInt(int64_t val) {
    return ":" + std::to_string(val) + "\r\n";
}

std::string respBulk(std::string_view data) {
    return "$" + std::to_string(data.size()) + "\r\n" + std::string(data) + "\r\n";
}

std::string respNull() {
    return "$-1\r\n";
}

std::string respArray(const std::vector<std::string>& items) {
    std::string out = "*" + std::to_string(items.size()) + "\r\n";
    for (const auto& item : items) {
        out += respBulk(item);
    }
    return out;
}

// ----------------------------------------------------------------------------
// Incremental RESP frame reader from a TCP socket descriptor
// ----------------------------------------------------------------------------
class RespReader {
private:
    vork::platform::SocketHandle fd_;
    std::string buf_;

    bool fill() {
        if (buf_.size() >= MAX_BULK + MAX_LINE) return false;
        std::uint8_t tmp[4096];
        const std::size_t available = std::min(sizeof(tmp), MAX_BULK + MAX_LINE - buf_.size());
        const auto n = vork::platform::recv_some(fd_, std::span<std::uint8_t>(tmp, available));
        if (!n) return false;
        buf_.append(reinterpret_cast<const char*>(tmp), *n);
        return true;
    }

    bool readLine(std::string& line) {
        while (true) {
            std::size_t pos = buf_.find("\r\n");
            if (pos != std::string::npos) {
                if (pos > MAX_LINE) return false;
                line = buf_.substr(0, pos);
                buf_.erase(0, pos + 2);
                return true;
            }
            if (buf_.size() > MAX_LINE) return false;
            if (!fill()) return false;
        }
    }

    bool readExact(std::size_t n, std::string& output) {
        if (n > MAX_BULK) return false;
        while (buf_.size() < n) {
            if (!fill()) return false;
        }
        output = buf_.substr(0, n);
        buf_.erase(0, n);
        return true;
    }

public:
    explicit RespReader(vork::platform::SocketHandle fd) : fd_(fd) {}

    bool nextCommand(std::vector<std::string>& args) {
        args.clear();
        std::string line;
        if (!readLine(line)) return false;
        if (line.empty()) return true;

        // RESP Array format (*N)
        if (line[0] == '*') {
            int64_t count = 0;
            if (!parseI64(std::string_view(line).substr(1), count) || count <= 0 || count > MAX_ARGS) {
                return false;
            }
            args.reserve(static_cast<std::size_t>(count));

            for (int64_t i = 0; i < count; ++i) {
                std::string hdr;
                if (!readLine(hdr) || hdr.empty() || hdr[0] != '$') return false;
                int64_t len = 0;
                if (!parseI64(std::string_view(hdr).substr(1), len) || len < -1 ||
                    len > static_cast<int64_t>(MAX_BULK)) {
                    return false;
                }
                if (len < 0) {
                    args.emplace_back();
                } else {
                    std::string datum;
                    std::string crlf;
                    if (!readExact(static_cast<std::size_t>(len), datum)) return false;
                    if (!readExact(2, crlf) || crlf != "\r\n") return false;
                    args.push_back(std::move(datum));
                }
            }
            return true;
        }

        // Support for inline commands (e.g. netcat / telnet: "PING\r\n")
        std::istringstream iss(line);
        std::string token;
        while (iss >> token) {
            if (args.size() >= MAX_ARGS || token.size() > MAX_BULK) return false;
            args.push_back(std::move(token));
        }
        return true;
    }
};

constexpr std::string_view PREFIX_TTL = "__ttl__:";

bool isExpiredAndCleanup(vork::ipc::VorClient& client,
                         const std::string& table,
                         const std::string& key) {
    std::string ttl_key = std::string(PREFIX_TTL) + key;
    vork::VorCell ttl_cell;
    if (!client.get(table, ttl_key, ttl_cell)) return false;

    if (const auto* exp_ts = std::get_if<int64_t>(&ttl_cell)) {
        if (nowSeconds() >= *exp_ts) {
            client.erase(table, key);
            client.erase(table, ttl_key);
            return true;
        }
    }
    return false;
}

std::string cellToString(const vork::VorCell& cell) {
    return std::visit([](const auto& v) -> std::string {
        using T = std::decay_t<decltype(v)>;
        if constexpr (std::is_same_v<T, std::string>) {
            return v;
        } else if constexpr (std::is_same_v<T, int64_t> || std::is_same_v<T, double>) {
            return std::to_string(v);
        } else if constexpr (std::is_same_v<T, bool>) {
            return v ? "1" : "0";
        } else if constexpr (std::is_same_v<T, std::vector<uint8_t>>) {
            return std::string(reinterpret_cast<const char*>(v.data()), v.size());
        } else {
            std::ostringstream oss;
            oss << v;
            return oss.str();
        }
    }, cell);
}

void handleRedisClient(vork::platform::SocketHandle client_fd,
                       const std::string& vorkd_socket,
                       const std::string& vault,
                       std::string token) {
    struct ClientGuard {
        ~ClientGuard() { g_active_clients.fetch_sub(1, std::memory_order_relaxed); }
    } guard;

    (void)vork::platform::set_socket_timeouts(client_fd, CLIENT_TIMEOUT, CLIENT_TIMEOUT);

    vork::ipc::VorClient client(vault, vorkd_socket);
    std::string current_table = "db0";
    RespReader reader(client_fd);
    std::vector<std::string> args;
    bool authenticated = token.empty();

    auto send = [&](const std::string& resp) -> bool {
        return vork::platform::send_all(
            client_fd, std::span<const uint8_t>(
                           reinterpret_cast<const uint8_t*>(resp.data()), resp.size()));
    };

    while (g_running.load() && reader.nextCommand(args)) {
        if (args.empty()) continue;
        std::string cmd = toUpper(args[0]);
        std::string response;

        if (cmd == "QUIT") {
            send(respSimple("OK"));
            break;
        } else if (cmd == "AUTH") {
            if (token.empty()) {
                response = respError("AUTH not configured");
            } else if (args.size() >= 2 && constantTimeEquals(args[1], token)) {
                authenticated = true;
                response = respSimple("OK");
            } else {
                response = "-WRONGPASS invalid password\r\n";
            }
        } else if (!authenticated) {
            response = "-NOAUTH Authentication required.\r\n";
        } else if (cmd == "PING") {
            response = (args.size() > 1) ? respBulk(args[1]) : respSimple("PONG");
        } else if (cmd == "ECHO" && args.size() >= 2) {
            response = respBulk(args[1]);
        } else if (cmd == "SELECT" && args.size() >= 2) {
            int64_t db = 0;
            if (!parseI64(args[1], db) || db < 0 || db > 63) {
                response = respError("invalid DB index");
            } else {
                current_table = "db" + std::to_string(db);
                response = respSimple("OK");
            }
        } else if (cmd == "SET" && args.size() >= 3) {
            const std::string& key = args[1];
            const std::string& value = args[2];
            if (!vork::ipc::isValidKey(key) || key.size() + PREFIX_TTL.size() > vork::ipc::MAX_KEY_NAME_LEN) {
                response = respError("invalid key");
            } else {
                int64_t ttl_sec = 0;
                bool invalid_ttl = false;
                constexpr int64_t MAX_TTL = 365 * 24 * 3600;

                for (std::size_t i = 3; i + 1 < args.size(); i += 2) {
                    std::string opt = toUpper(args[i]);
                    int64_t entry = 0;
                    if (!parseI64(args[i + 1], entry) || entry <= 0 || entry > MAX_TTL * 1000) {
                        invalid_ttl = true;
                        break;
                    }
                    if (opt == "EX") {
                        ttl_sec = entry;
                    } else if (opt == "PX") {
                        ttl_sec = std::max<int64_t>(1, entry / 1000);
                    }
                }

                if (invalid_ttl || ttl_sec > MAX_TTL) {
                    response = respError("invalid TTL");
                } else if (client.put(current_table, key, value)) {
                    std::string ttl_key = std::string(PREFIX_TTL) + key;
                    if (ttl_sec > 0) {
                        client.put(current_table, ttl_key, nowSeconds() + ttl_sec);
                    } else {
                        client.erase(current_table, ttl_key);
                    }
                    response = respSimple("OK");
                } else {
                    response = respError("failed to write to vorkd");
                }
            }
        } else if (cmd == "GET" && args.size() >= 2) {
            const std::string& key = args[1];
            if (!vork::ipc::isValidKey(key)) {
                response = respError("invalid key");
            } else {
                vork::VorCell output;
                if (isExpiredAndCleanup(client, current_table, key) ||
                    !client.get(current_table, key, output)) {
                    response = respNull();
                } else {
                    response = respBulk(cellToString(output));
                }
            }
        } else if (cmd == "DEL" && args.size() >= 2) {
            bool invalid_key = false;
            for (std::size_t i = 1; i < args.size(); ++i) {
                if (!vork::ipc::isValidKey(args[i])) { invalid_key = true; break; }
            }
            if (invalid_key) {
                response = respError("invalid key");
            } else {
                int64_t deleted = 0;
                for (std::size_t i = 1; i < args.size(); ++i) {
                    if (client.erase(current_table, args[i])) {
                        deleted++;
                    }
                    client.erase(current_table, std::string(PREFIX_TTL) + args[i]);
                }
                response = respInt(deleted);
            }
        } else if (cmd == "EXISTS" && args.size() >= 2) {
            bool invalid_key = false;
            for (std::size_t i = 1; i < args.size(); ++i) {
                if (!vork::ipc::isValidKey(args[i])) { invalid_key = true; break; }
            }
            if (invalid_key) {
                response = respError("invalid key");
            } else {
                int64_t existing = 0;
                vork::VorCell output;
                for (std::size_t i = 1; i < args.size(); ++i) {
                    if (!isExpiredAndCleanup(client, current_table, args[i]) &&
                        client.get(current_table, args[i], output)) {
                        existing++;
                    }
                }
                response = respInt(existing);
            }
        } else if (cmd == "EXPIRE" && args.size() >= 3) {
            const std::string& key = args[1];
            int64_t seconds = 0;
            if (!vork::ipc::isValidKey(key) || !parseI64(args[2], seconds) ||
                seconds <= 0 || seconds > 365 * 24 * 3600) {
                response = respError("invalid key or TTL");
            } else {
                vork::VorCell output;
                if (client.get(current_table, key, output)) {
                    client.put(current_table, std::string(PREFIX_TTL) + key, nowSeconds() + seconds);
                    response = respInt(1);
                } else {
                    response = respInt(0);
                }
            }
        } else if (cmd == "KEYS") {
            std::string pattern = (args.size() >= 2) ? args[1] : "*";
            std::string prefix = pattern;
            if (!prefix.empty() && prefix.back() == '*') {
                prefix.pop_back();
            }
            if (!vork::ipc::isValidKeyText(prefix, true)) {
                response = respError("invalid pattern");
            } else {
                auto list = client.scanPrefix(current_table, prefix, MAX_SCAN_LIMIT);
                std::vector<std::string> keys;
                keys.reserve(list.size());
                for (const auto& item : list) {
                    if (item.key.starts_with(PREFIX_TTL)) continue;
                    if (!isExpiredAndCleanup(client, current_table, item.key)) {
                        keys.push_back(item.key);
                    }
                }
                response = respArray(keys);
            }
        } else if (cmd == "DBSIZE") {
            auto list = client.scanPrefix(current_table, "", MAX_SCAN_LIMIT);
            int64_t count = 0;
            for (const auto& item : list) {
                if (!item.key.starts_with(PREFIX_TTL)) count++;
            }
            response = respInt(count);
        } else if (cmd == "SAVE" || cmd == "BGSAVE") {
            response = client.saveNow() ? respSimple("OK") : respError("could not save");
        } else if (cmd == "INFO") {
            vork::ipc::RemoteTelemetry tm{};
            std::ostringstream info;
            info << "# Server\r\n"
                 << "redis_version:7.0.0-vork-bridge\r\n";
            if (client.telemetry(tm)) {
                info << "vorkd_active_vaults:" << tm.active_vaults << "\r\n"
                     << "vorkd_page_bytes:" << tm.page_size_bytes << "\r\n"
                     << "vorkd_mlock_blocks:" << tm.mlock_locked_blocks << "\r\n";
            }
            response = respBulk(info.str());
        } else if (cmd == "COMMAND" || cmd == "CLIENT") {
            response = respSimple("OK");
        } else {
            response = respError("command not supported in vork-redis: '" + cmd + "'");
        }

        if (!send(response)) break;
    }

    vork::platform::close_socket(client_fd);
}

} // namespace

int main(int argc, char* argv[]) {
    std::string host = "127.0.0.1";
    int port = 6379;
    std::string vorkd_socket = vork::platform::default_paths().socket.string();
    std::string vault = "redis";
    std::string token_file;

    for (int i = 1; i < argc; ++i) {
        std::string_view arg = argv[i];
        if (arg == "--port" && i + 1 < argc) {
            const std::string_view sv(argv[++i]);
            const auto [end, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), port);
            if (ec != std::errc{} || end != sv.data() + sv.size() || port < 1 || port > 65535) {
                std::cerr << "[vork-redis] invalid --port: " << sv << "\n";
                return 1;
            }
        } else if (arg == "--host" && i + 1 < argc) {
            host = argv[++i];
        } else if (arg == "--socket" && i + 1 < argc) {
            vorkd_socket = argv[++i];
        } else if (arg == "--vault" && i + 1 < argc) {
            vault = argv[++i];
        } else if (arg == "--token-file" && i + 1 < argc) {
            token_file = argv[++i];
        }
    }

    std::string token = loadToken(token_file);
    if (!token.empty() && token.size() < 32) {
        std::cerr << "[vork-redis] AUTH token too short (<32 chars)\n";
        return 1;
    }
    if (!token_file.empty() && token.empty()) {
        std::cerr << "[vork-redis] Could not read token from " << token_file << "\n";
        return 1;
    }

    vork::platform::install_shutdown_handler(handleSignal);
    vork::platform::suppress_sigpipe();

    std::error_code ec;
    auto server = vork::platform::listen_tcp(host, static_cast<uint16_t>(port), 64, &ec);
    if (!server) {
        if (ec == std::errc::invalid_argument) {
            std::cerr << "[vork-redis] Invalid IP: " << host << "\n";
        } else {
            std::cerr << "[vork-redis] Error opening TCP " << host << ":" << port
                      << ": " << ec.message() << "\n";
        }
        return 1;
    }
    const vork::platform::SocketHandle fd = *server;
    g_server_fd.store(fd);

    std::cout << "[vork-redis] RESP bridge active on " << host << ":" << port
              << " -> vorkd (" << vorkd_socket << ", vault='" << vault << "'"
              << (token.empty() ? ", no AUTH" : ", AUTH active") << ")\n";

    while (g_running.load()) {
        if (!vork::platform::wait_readable(fd, std::chrono::milliseconds(500))) continue;
        auto cfd = vork::platform::accept_socket(fd);
        if (!cfd) {
            if (!g_running.load()) break;
            continue;
        }
        if (g_active_clients.load(std::memory_order_relaxed) >= MAX_CLIENTS) {
            const std::string err = respError("too many connections");
            (void)vork::platform::send_all(
                *cfd, std::span<const uint8_t>(
                          reinterpret_cast<const uint8_t*>(err.data()), err.size()));
            vork::platform::close_socket(*cfd);
            continue;
        }
        g_active_clients.fetch_add(1, std::memory_order_relaxed);
        std::thread(handleRedisClient, *cfd, vorkd_socket, vault, token).detach();
    }

    const auto current_fd = g_server_fd.exchange(vork::platform::kInvalidSocket);
    if (current_fd != vork::platform::kInvalidSocket) {
        vork::platform::close_socket(current_fd);
    }
    std::cout << "[vork-redis] Bridge stopped cleanly.\n";
    return 0;
}
