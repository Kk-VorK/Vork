#include "vork/core/platform.hpp"
#include "vork/fs/config.hpp"
#include "vork/fs/inspector.hpp"
#include "vork/ipc/client.hpp"

#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace fs_std = std::filesystem;
using namespace vork;
using namespace vork::ipc;

namespace {

void printHelp() {
    std::cout << R"(vork-cli (BusyBox style: vork-cli <command>, k-<command>, or legacy k-cli <command>)

Usage:
  vork-cli ping|stats|tables|keys|put|get|del|scan|last|save [options]
  k-ping   [--sock PATH]
  k-stats  [--sock PATH]
  k-tables [--vault VAULT] [--sock PATH]
  k-keys   [--vault VAULT] [--table TABLE] [--sock PATH]
  k-put    <KEY> <VALUE> [--type str|int|float|bool] [--vault VAULT] [--table TABLE] [--sock PATH]
  k-get    <KEY> [--vault VAULT] [--table TABLE] [--sock PATH]
  k-del    <KEY> [--vault VAULT] [--table TABLE] [--sock PATH]
  k-scan   <PREFIX> [--limit N] [--vault VAULT] [--table TABLE] [--sock PATH]
  k-last   <N> [--vault VAULT] [--table TABLE] [--sock PATH]
  k-save   [--vault VAULT] [--sock PATH]
  k-overlay mount <view> <upper> <base> [--sock PATH]
  k-overlay status <view> [--sock PATH]
  k-overlay unmount <view> [--sock PATH]
  k-overlay merge <view> [target] [--sock PATH]
  k-cluster status [--sock PATH]
  k-cluster sync [--sock PATH]
  k-config compile <in.txt> [-o <out.x>] [--kind generic|acl|token]
  k-config show <file.x>
  k-inspect <file.k|file.w> [--table TABLE] [--key KEY] [--json]

Optional environment variables:
  VORK_SOCKET   Path to the socket (default: system path or /run/vorkd/vortex.sock)
  VORK_VAULT    Default vault (default: default)
  (legacy KLIB_SOCKET / KLIB_VAULT names are accepted as fallbacks)
)";
}

void printCell(const VorCell& cell) {
    std::visit([](const auto& v) {
        using T = std::decay_t<decltype(v)>;
        if constexpr (std::is_same_v<T, bool>) {
            std::cout << (v ? "true" : "false");
        } else if constexpr (std::is_same_v<T, int64_t> ||
                             std::is_same_v<T, double> ||
                             std::is_same_v<T, std::string>) {
            std::cout << v;
        } else if constexpr (std::is_same_v<T, R3>) {
            std::cout << "R3(" << v.x() << ", " << v.y() << ", " << v.z() << ")";
        } else if constexpr (std::is_same_v<T, Moment>) {
            std::cout << v;
        } else if constexpr (std::is_same_v<T, std::vector<uint8_t>>) {
            std::cout << "<bytes:" << v.size() << ">";
        }
    }, cell);
}

std::optional<fs::ConfigKind> parseConfigKind(std::string_view raw) {
    if (raw == "generic") return fs::ConfigKind::Generic;
    if (raw == "acl") return fs::ConfigKind::Acl;
    if (raw == "token") return fs::ConfigKind::Token;
    return std::nullopt;
}

std::optional<RouteCode> resolveIpcRoute(std::string_view command,
                                         const std::vector<std::string>& positional) {
    if (command == "ping") return routes::Ping;
    if (command == "stats") return routes::Telemetry;
    if (command == "tables") return routes::Tables;
    if (command == "keys") return routes::Keys;
    if (command == "put") return routes::Put;
    if (command == "get") return routes::Get;
    if (command == "del" || command == "erase") return routes::Erase;
    if (command == "scan") return routes::ScanPrefix;
    if (command == "last") return routes::LastN;
    if (command == "save") return routes::SaveNow;
    if (command == "overlay") {
        if (positional.empty()) return std::nullopt;
        const std::string& sub = positional[0];
        if (sub == "mount") return routes::MountOverlay;
        if (sub == "status") return routes::OverlayStatus;
        if (sub == "unmount") return routes::UnmountOverlay;
        if (sub == "merge") return routes::MergeOverlay;
    }
    if (command == "cluster") {
        if (!positional.empty() && positional[0] == "status") return routes::ClusterStatus;
        if (!positional.empty() && positional[0] == "sync") return routes::ClusterSync;
    }
    return std::nullopt;
}

bool parseValue(const std::string& raw, std::string_view type, VorCell& out) {
    try {
        if (type == "str") {
            out = raw;
            return true;
        } else if (type == "int") {
            out = static_cast<int64_t>(std::stoll(raw));
            return true;
        } else if (type == "float") {
            out = std::stod(raw);
            return true;
        } else if (type == "bool") {
            if (raw == "1" || raw == "true" || raw == "TRUE" || raw == "yes" || raw == "si") {
                out = true;
                return true;
            }
            if (raw == "0" || raw == "false" || raw == "FALSE" || raw == "no") {
                out = false;
                return true;
            }
            return false;
        }
    } catch (...) {
        return false;
    }
    return false;
}

} // namespace

int main(int argc, char* argv[]) {
    std::string socket_path = platform::default_paths().socket.string();

    std::string vault = "default";
    if (const char* env_vault = platform::env_value("VORK_VAULT", "KLIB_VAULT"); env_vault) {
        vault = env_vault;
    }

    std::string table(VorDB::DEFAULT_TABLE);
    bool table_explicit = false;
    std::string type = "str";
    std::size_t limit = 0;
    std::string output_path;
    bool output_set = false;
    std::string config_kind = "generic";
    bool json_output = false;
    std::string key_filter;
    bool key_set = false;

    // BusyBox-style detection: if argv[0] starts with "k-" and is not "k-cli"
    std::string prog_name = fs_std::path(argv[0]).filename().string();
#if defined(_WIN32)
    if (prog_name.size() > 4) {
        std::string ext = prog_name.substr(prog_name.size() - 4);
        for (auto& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (ext == ".exe") prog_name.resize(prog_name.size() - 4);
    }
#endif
    std::string command;
    int arg_idx = 1;

    if (prog_name.starts_with("k-") && prog_name != "k-cli") {
        command = prog_name.substr(2);
    } else if (argc >= 2) {
        command = argv[1];
        arg_idx = 2;
    } else {
        printHelp();
        return 1;
    }

    if (command == "--help" || command == "-h" || command == "help") {
        printHelp();
        return 0;
    }

    // Separate optional flags from positional arguments
    std::vector<std::string> positional;
    for (int i = arg_idx; i < argc; ++i) {
        std::string_view arg(argv[i]);
        if ((arg == "--sock" || arg == "-s") && i + 1 < argc) {
            socket_path = argv[++i];
        } else if ((arg == "--vault" || arg == "-v") && i + 1 < argc) {
            vault = argv[++i];
        } else if ((arg == "--table" || arg == "-t") && i + 1 < argc) {
            table = argv[++i];
            table_explicit = true;
        } else if (arg == "--type" && i + 1 < argc) {
            type = argv[++i];
        } else if ((arg == "--limit" || arg == "-l") && i + 1 < argc) {
            limit = static_cast<std::size_t>(std::stoull(argv[++i]));
        } else if ((arg == "--out" || arg == "-o") && i + 1 < argc) {
            output_path = argv[++i];
            output_set = true;
        } else if (arg == "--kind" && i + 1 < argc) {
            config_kind = argv[++i];
        } else if (arg == "--json") {
            json_output = true;
        } else if (arg == "--key" && i + 1 < argc) {
            key_filter = argv[++i];
            key_set = true;
        } else if (arg == "--help" || arg == "-h") {
            printHelp();
            return 0;
        } else {
            positional.emplace_back(arg);
        }
    }

    if (command == "config") {
        if (positional.empty()) {
            std::cerr << "Usage: k-config compile <in.txt> [-o <out.x>] | show <file.x>\n";
            return 1;
        }
        const std::string& sub = positional[0];
        if (sub == "compile") {
            if (positional.size() < 2) {
                std::cerr << "Usage: k-config compile <in.txt> [-o <out.x>] [--kind generic|acl|token]\n";
                return 1;
            }
            const auto kind = parseConfigKind(config_kind);
            if (!kind) {
                std::cerr << "Error: invalid config kind '" << config_kind
                          << "' (expected generic|acl|token)\n";
                return 1;
            }
            fs_std::path input(positional[1]);
            fs_std::path output(output_path);
            if (!output_set) {
                output = input;
                output.replace_extension(".x");
            }

            std::vector<uint8_t> raw;
            std::error_code read_ec;
            if (!platform::read_file(input, raw, &read_ec)) {
                std::cerr << "Error: could not read '" << input.string() << "': "
                          << read_ec.message() << "\n";
                return 1;
            }
            std::string text;
            if (!raw.empty()) {
                text.assign(reinterpret_cast<const char*>(raw.data()), raw.size());
            }

            fs::ConfigDocument doc;
            doc.kind = *kind;
            doc.text = std::move(text);
            std::string error;
            if (!fs::ConfigFile::writeFile(output, doc, &error)) {
                std::cerr << "Error: " << error << "\n";
                return 1;
            }
            std::cout << "OK (" << output.string() << ")\n";
            return 0;
        }
        if (sub == "show") {
            if (positional.size() < 2) {
                std::cerr << "Usage: k-config show <file.x>\n";
                return 1;
            }
            fs::ConfigDocument doc;
            std::string error;
            if (!fs::ConfigFile::readDocument(positional[1], doc, &error)) {
                std::cerr << "Error: " << error << "\n";
                return 1;
            }
            std::cout.write(doc.text.data(), static_cast<std::streamsize>(doc.text.size()));
            return 0;
        }
        std::cerr << "Unknown config subcommand: " << sub << "\n";
        return 1;
    }

    if (command == "inspect") {
        if (positional.empty()) {
            std::cerr << "Usage: k-inspect <file.k|file.w> [--table TABLE] [--key KEY] [--json]\n";
            return 1;
        }
        fs::InspectOptions options;
        if (table_explicit) options.table = table;
        if (key_set) options.key = key_filter;

        fs::InspectionResult result;
        std::string error;
        if (!fs::Inspector::inspectFile(positional[0], result, &error)) {
            std::cerr << "Error: " << (error.empty() ? result.error : error) << "\n";
            return 1;
        }
        if (json_output) {
            std::cout << fs::Inspector::renderJson(result, options);
        } else {
            std::cout << fs::Inspector::renderText(result, options);
        }
        return fs::Inspector::isHealthy(result) ? 0 : 1;
    }

    // Resolve the CLI command to its KIPC0002 RouteCode before constructing
    // the socket client or touching the Unix Domain Socket.
    const auto resolved_route = resolveIpcRoute(command, positional);
    if (!resolved_route) {
        if (command == "overlay") {
            if (positional.empty()) {
                std::cerr << "Usage: k-overlay mount <view> <upper> <base> | "
                             "status <view> | unmount <view> | merge <view> [target]\n";
            } else {
                std::cerr << "Unknown overlay subcommand: " << positional[0] << "\n";
            }
        } else if (command == "cluster") {
            std::cerr << "Usage: k-cluster status | sync\n";
        } else {
            std::cerr << "Unknown command: " << command << "\n";
            printHelp();
        }
        return 1;
    }

    VorClient client(vault, socket_path);

    switch (resolved_route->raw) {
        case routes::Ping.raw: {
            if (client.ping()) {
                std::cout << "PONG_KLIBD_V2 (" << socket_path << ")\n";
                return 0;
            }
            std::cerr << "Error: no response from vorkd at " << socket_path << "\n";
            return 1;
        }

        case routes::Telemetry.raw: {
            RemoteTelemetry tm;
            if (!client.telemetry(tm)) {
                std::cerr << "Error: could not read telemetry from " << socket_path << "\n";
                return 1;
            }
            std::cout << "=== vorkd Telemetry ===\n"
                      << "Socket:             " << socket_path << "\n"
                      << "Active vaults:      " << tm.active_vaults << "\n"
                      << "Kernel page:        " << tm.page_size_bytes << " bytes\n"
                      << "mlock blocks:       " << tm.mlock_locked_blocks << "\n"
                      << "No-dump blocks:     " << tm.dump_excluded_blocks << "\n"
                      << "RAM degradations:   " << tm.mlock_degradations << "\n";
            return 0;
        }

        case routes::Tables.raw: {
            auto list = client.tables();
            for (const auto& t : list) {
                std::cout << t << "\n";
            }
            return 0;
        }

        case routes::Keys.raw: {
            auto list = client.keys(table);
            for (const auto& k : list) {
                std::cout << k << "\n";
            }
            return 0;
        }

        case routes::Put.raw: {
            if (positional.size() < 2) {
                std::cerr << "Usage: k-put <KEY> <VALUE> [--type str|int|float|bool]\n";
                return 1;
            }
            VorCell cell;
            if (!parseValue(positional[1], type, cell)) {
                std::cerr << "Error: invalid value for type '" << type << "'\n";
                return 1;
            }
            if (client.put(table, positional[0], cell)) {
                std::cout << "OK\n";
                return 0;
            }
            std::cerr << "Error: failed to write key in vault '" << vault << "'";
            if (!client.lastError().empty() && client.lastError() != "put_failed") {
                std::cerr << " (" << client.lastError() << ")";
            }
            std::cerr << "\n";
            return 1;
        }

        case routes::Get.raw: {
            if (positional.empty()) {
                std::cerr << "Usage: k-get <KEY>\n";
                return 1;
            }
            VorCell output;
            if (client.get(table, positional[0], output)) {
                printCell(output);
                std::cout << "\n";
                return 0;
            }
            std::cerr << "(not found)\n";
            return 1;
        }

        case routes::Erase.raw: {
            if (positional.empty()) {
                std::cerr << "Usage: k-del <KEY>\n";
                return 1;
            }
            if (client.erase(table, positional[0])) {
                std::cout << "OK\n";
                return 0;
            }
            if (!client.lastError().empty() && client.lastError() != "erase_failed") {
                std::cerr << "Error: " << client.lastError() << "\n";
            } else {
                std::cerr << "(not found)\n";
            }
            return 1;
        }

        case routes::ScanPrefix.raw: {
            std::string prefix = positional.empty() ? "" : positional[0];
            auto rows = client.scanPrefix(table, prefix, limit);
            for (const auto& f : rows) {
                std::cout << f.key << "\t";
                printCell(f.value);
                std::cout << "\n";
            }
            return 0;
        }

        case routes::LastN.raw: {
            std::size_t n = positional.empty() ? 10 : static_cast<std::size_t>(std::stoull(positional[0]));
            auto rows = client.lastN(table, n);
            for (const auto& f : rows) {
                std::cout << f.key << "\t";
                printCell(f.value);
                std::cout << "\n";
            }
            return 0;
        }

        case routes::SaveNow.raw: {
            if (client.saveNow()) {
                std::cout << "OK (vault '" << vault << "' saved and .w compacted)\n";
                return 0;
            }
            std::cerr << "Error: could not save vault '" << vault << "'\n";
            return 1;
        }

        case routes::MountOverlay.raw: {
            if (positional.size() < 4) {
                std::cerr << "Usage: k-overlay mount <view> <upper> <base>\n";
                return 1;
            }
            if (client.mountOverlay(positional[1], positional[2], positional[3])) {
                std::cout << "OK (overlay '" << positional[1] << "' mounted: upper="
                          << positional[2] << ", base=" << positional[3] << ")\n";
                return 0;
            }
            std::cerr << "Error: could not mount overlay '" << positional[1] << "'\n";
            return 1;
        }

        case routes::OverlayStatus.raw: {
            if (positional.size() < 2) {
                std::cerr << "Usage: k-overlay status <view>\n";
                return 1;
            }
            OverlayInfo info;
            if (!client.overlayInfo(positional[1], info)) {
                std::cerr << "Error: could not query overlay '" << positional[1] << "'\n";
                return 1;
            }
            if (!info.mounted) {
                std::cout << "UNMOUNTED\n";
                return 0;
            }
            std::cout << "MOUNTED view=" << info.view << " upper=" << info.upper
                      << " base=" << info.base << "\n";
            return 0;
        }

        case routes::UnmountOverlay.raw: {
            if (positional.size() < 2) {
                std::cerr << "Usage: k-overlay unmount <view>\n";
                return 1;
            }
            if (client.unmountOverlay(positional[1])) {
                std::cout << "OK (overlay '" << positional[1] << "' unmounted)\n";
                return 0;
            }
            std::cerr << "Error: overlay '" << positional[1] << "' is not mounted\n";
            return 1;
        }

        case routes::ClusterStatus.raw: {
            vork::cluster::ClusterStatusInfo info;
            if (!client.clusterStatus(info)) {
                std::cerr << "Error: could not query cluster status from " << socket_path << "\n";
                return 1;
            }
            if (!info.enabled) {
                std::cout << "Cluster: disabled\n";
                return 0;
            }
            std::cout << "Cluster: enabled\n"
                      << "Node ID:           " << info.node_id << "\n"
                      << "Bind:              " << info.bind_address << "\n"
                      << "Advertise:         " << info.advertise_address << "\n"
                      << "Heartbeat:         " << info.heartbeat_ms << " ms\n"
                      << "Suspect timeout:   " << info.suspect_timeout_ms << " ms\n"
                      << "Dead timeout:      " << info.dead_timeout_ms << " ms\n"
                      << "Peers:             alive=" << info.alive_peers
                      << " suspect=" << info.suspect_peers
                      << " dead=" << info.dead_peers << "\n";
            for (const auto& peer : info.peers) {
                std::cout << "  " << peer.node_id << " " << peer.address << " "
                          << vork::cluster::peerStateName(peer.state)
                          << " incarnation=" << peer.incarnation
                          << " last_seen_ms_ago=" << peer.last_seen_ms_ago << "\n";
            }
            std::cout << "Write quorum:      " << info.write_mode
                      << " (ack timeout=" << info.ack_timeout_ms << " ms)\n"
                      << "Queued messages:   " << info.queued_messages << "\n"
                      << "Dropped messages:  " << info.dropped_messages << "\n"
                      << "Applied mutations: " << info.applied_mutations << "\n"
                      << "Ignored mutations: " << info.ignored_mutations << "\n"
                      << "Mutations sent:    " << info.mutations_sent << "\n"
                      << "Mutations recv:    " << info.mutations_received << "\n"
                      << "Conflicts resolved:" << info.conflicts_resolved << "\n"
                      << "Anti-entropy syncs:" << info.anti_entropy_syncs << "\n"
                      << "Replication lag:   " << info.replication_lag_ms << " ms\n"
                      << "Tracked keys:      " << info.tracked_keys << "\n";
            return 0;
        }

        case routes::ClusterSync.raw: {
            uint64_t targeted = 0;
            if (!client.clusterSync(&targeted)) {
                std::cerr << "Error: could not trigger cluster sync on " << socket_path << "\n";
                return 1;
            }
            std::cout << "OK (cluster sync triggered for " << targeted
                      << " alive peer(s))\n";
            return 0;
        }

        case routes::MergeOverlay.raw: {
            if (positional.size() < 2) {
                std::cerr << "Usage: k-overlay merge <view> [target]\n";
                return 1;
            }
            std::string target = positional.size() >= 3 ? positional[2] : std::string();
            uint64_t records = 0;
            if (client.mergeOverlay(positional[1], target, &records)) {
                std::cout << "OK (overlay '" << positional[1] << "' merged " << records
                          << " record(s))\n";
                return 0;
            }
            std::cerr << "Error: could not merge overlay '" << positional[1] << "'\n";
            return 1;
        }

        default:
            std::cerr << "Error: unsupported IPC route 0x" << std::hex
                      << resolved_route->raw << std::dec << "\n";
            return 1;
    }
}