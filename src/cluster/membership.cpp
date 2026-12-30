#include "vork/cluster/membership.hpp"

#include "vork/core/platform.hpp"
#include "vork/ipc/protocol.hpp"
#include "vork/net/crypto_primitives.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <limits>
#include <mutex>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace vork::cluster {
namespace {

using Clock = std::chrono::steady_clock;

std::string trimView(std::string_view sv) {
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) {
        sv.remove_suffix(1);
    }
    return std::string(sv);
}

bool envBool(std::string_view raw, bool& out) noexcept {
    std::string value;
    value.reserve(raw.size());
    for (unsigned char c : raw) {
        value.push_back(static_cast<char>(std::tolower(c)));
    }
    if (value.empty() || value == "0" || value == "false" || value == "no" || value == "off") {
        out = false;
        return true;
    }
    if (value == "1" || value == "true" || value == "yes" || value == "on") {
        out = true;
        return true;
    }
    return false;
}

bool parseUint64(std::string_view sv, std::uint64_t& out) noexcept {
    if (sv.empty()) return false;
    std::uint64_t value = 0;
    const auto [end, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), value);
    if (ec != std::errc{} || end != sv.data() + sv.size()) return false;
    out = value;
    return true;
}

bool isWildcardHost(std::string_view host) noexcept {
    return host.empty() || host == "0.0.0.0" || host == "::" || host == "*";
}

std::string hexEncode(std::span<const std::uint8_t> data) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(data.size() * 2);
    for (std::uint8_t b : data) {
        out.push_back(kHex[b >> 4]);
        out.push_back(kHex[b & 0x0F]);
    }
    return out;
}

bool decodeHexKey(std::string_view text, net::ClusterKey& out) noexcept {
    if (text.size() != net::kClusterKeySize * 2) return false;
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    net::ClusterKey key{};
    for (std::size_t i = 0; i < key.size(); ++i) {
        const int hi = nibble(text[i * 2]);
        const int lo = nibble(text[i * 2 + 1]);
        if (hi < 0 || lo < 0) return false;
        key[i] = static_cast<std::uint8_t>((hi << 4) | lo);
    }
    out = key;
    return true;
}

bool validNodeId(std::string_view id) noexcept {
    if (id.empty() || id.size() > 128) return false;
    return std::ranges::all_of(id, [](unsigned char c) {
        return std::isalnum(c) || c == '_' || c == '-' || c == '.' || c == ':';
    });
}

bool parsePort(std::string_view text, bool allow_zero, std::uint16_t& out) noexcept {
    std::uint64_t value = 0;
    if (!parseUint64(text, value) || value > 65535) return false;
    if (value == 0 && !allow_zero) return false;
    out = static_cast<std::uint16_t>(value);
    return true;
}

// ---------------------------------------------------------------------------
// Wire protocol (membership messages use types 1..2; replication uses 0x40+)
// ---------------------------------------------------------------------------

constexpr std::uint8_t kMsgHello = 1;
constexpr std::uint8_t kMsgGossip = 2;
constexpr std::size_t kMaxPeersPerMessage = 1024;
constexpr std::size_t kMaxKnownPeers = 4096;

struct PeerHint {
    std::string node_id;
    std::string host;
    std::uint16_t port{0};
    PeerState state{PeerState::Alive};
    std::uint64_t incarnation{0};
};

struct HelloMessage {
    std::string node_id;
    std::string host;
    std::uint16_t port{0};
    std::uint64_t incarnation{0};
    std::vector<PeerHint> peers;
};

struct GossipMessage {
    std::string node_id;
    std::uint64_t incarnation{0};
    std::vector<PeerHint> peers;
};

bool writeHints(ipc::BufferWriter& w, const std::vector<PeerHint>& hints) {
    const std::size_t count = std::min(hints.size(), kMaxPeersPerMessage);
    w.writeU32(static_cast<std::uint32_t>(count));
    for (std::size_t i = 0; i < count; ++i) {
        const auto& h = hints[i];
        w.writeString(h.node_id);
        w.writeString(h.host);
        w.writeU32(h.port);
        w.writeU8(static_cast<std::uint8_t>(h.state));
        w.writeU64(h.incarnation);
    }
    return true;
}

bool readHints(ipc::BufferReader& r, std::vector<PeerHint>& out) {
    std::uint32_t count = 0;
    if (!r.readU32(count) || count > kMaxPeersPerMessage) return false;
    out.clear();
    out.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        PeerHint h;
        std::uint32_t port = 0;
        std::uint8_t state = 0;
        if (!r.readString(h.node_id) || !r.readString(h.host) ||
            !r.readU32(port) || !r.readU8(state) || !r.readU64(h.incarnation)) {
            return false;
        }
        if (!validNodeId(h.node_id) || h.host.empty() || h.host.size() > 255 ||
            port == 0 || port > 65535 || state > static_cast<std::uint8_t>(PeerState::Dead)) {
            return false;
        }
        h.port = static_cast<std::uint16_t>(port);
        h.state = static_cast<PeerState>(state);
        out.push_back(std::move(h));
    }
    return true;
}

std::vector<std::uint8_t> encodeHello(const std::string& node_id,
                                      const std::string& host,
                                      std::uint16_t port,
                                      std::uint64_t incarnation,
                                      const std::vector<PeerHint>& hints) {
    ipc::BufferWriter w;
    w.writeU8(kMsgHello);
    w.writeString(node_id);
    w.writeString(host);
    w.writeU32(port);
    w.writeU64(incarnation);
    writeHints(w, hints);
    return std::move(w).extract();
}

std::vector<std::uint8_t> encodeGossip(const std::string& node_id,
                                       std::uint64_t incarnation,
                                       const std::vector<PeerHint>& hints) {
    ipc::BufferWriter w;
    w.writeU8(kMsgGossip);
    w.writeString(node_id);
    w.writeU64(incarnation);
    writeHints(w, hints);
    return std::move(w).extract();
}

bool decodeHello(std::span<const std::uint8_t> payload, HelloMessage& out) {
    ipc::BufferReader r(payload);
    std::uint8_t type = 0;
    std::uint32_t port = 0;
    if (!r.readU8(type) || type != kMsgHello) return false;
    if (!r.readString(out.node_id) || !r.readString(out.host) ||
        !r.readU32(port) || !r.readU64(out.incarnation)) {
        return false;
    }
    if (!validNodeId(out.node_id) || out.host.empty() || out.host.size() > 255 ||
        port == 0 || port > 65535) {
        return false;
    }
    out.port = static_cast<std::uint16_t>(port);
    return readHints(r, out.peers);
}

bool decodeGossip(std::span<const std::uint8_t> payload, GossipMessage& out) {
    ipc::BufferReader r(payload);
    std::uint8_t type = 0;
    if (!r.readU8(type) || type != kMsgGossip) return false;
    if (!r.readString(out.node_id) || !r.readU64(out.incarnation)) return false;
    if (!validNodeId(out.node_id)) return false;
    return readHints(r, out.peers);
}

struct PeerConnection {
    std::string peer_id;
    bool outbound{false};
    std::unique_ptr<net::SecureChannel> channel;
    std::mutex queue_mtx;
    std::condition_variable queue_cv;
    std::deque<std::vector<std::uint8_t>> queue;
    bool stopping{false};
    std::atomic<bool> closed{false};

    void requestStop() {
        if (!closed.exchange(true)) {
            {
                std::lock_guard lock(queue_mtx);
                stopping = true;
            }
            queue_cv.notify_all();
            if (channel) channel->close();
        }
    }
};

struct PeerRecord {
    std::string node_id;
    PeerAddress address;
    PeerState state{PeerState::Alive};
    std::uint64_t incarnation{0};
    Clock::time_point last_seen{Clock::now()};
};

} // namespace

bool parseAddress(std::string_view text, PeerAddress& out, bool allow_zero_port) noexcept {
    const std::string trimmed = trimView(text);
    if (trimmed.empty()) return false;
    std::string_view sv = trimmed;
    std::string_view host;
    std::string_view port_text;
    if (sv.front() == '[') {
        const auto close = sv.find(']');
        if (close == std::string_view::npos || close + 1 >= sv.size() || sv[close + 1] != ':') {
            return false;
        }
        host = sv.substr(1, close - 1);
        port_text = sv.substr(close + 2);
    } else {
        const auto colon = sv.rfind(':');
        if (colon == std::string_view::npos) return false;
        host = sv.substr(0, colon);
        port_text = sv.substr(colon + 1);
    }
    if (host.empty() || host.size() > 255) return false;
    for (unsigned char c : host) {
        if (std::isspace(c) || c == '/' || c == '\\' || c == '\0') return false;
    }
    std::uint16_t port = 0;
    if (!parsePort(port_text, allow_zero_port, port)) return false;
    out.host = std::string(host);
    out.port = port;
    return true;
}

bool ClusterConfig::fromEnvironment(ClusterConfig& out, std::string* error) {
    auto fail = [&](std::string message) {
        if (error) *error = std::move(message);
        return false;
    };

    ClusterConfig cfg{};
    if (const char* raw = platform::env_value("VORK_CLUSTER_ENABLED", nullptr)) {
        if (!envBool(trimView(raw), cfg.enabled)) {
            return fail("invalid VORK_CLUSTER_ENABLED value (expected true/false)");
        }
    }
    if (!cfg.enabled) {
        out = cfg;
        if (error) error->clear();
        return true;
    }

    if (const char* raw = platform::env_value("VORK_NODE_ID", nullptr)) {
        cfg.node_id = trimView(raw);
    }
    if (cfg.node_id.empty()) {
        std::array<std::uint8_t, 12> bytes{};
        if (!platform::secure_random_bytes(bytes)) {
            return fail("could not generate node_id");
        }
        cfg.node_id = hexEncode(bytes);
    }
    if (!validNodeId(cfg.node_id)) {
        return fail("invalid VORK_NODE_ID (allowed: alphanumeric, '_', '-', '.', ':', max 128 chars)");
    }

    std::string bind_text = "0.0.0.0:7946";
    if (const char* raw = platform::env_value("VORK_CLUSTER_BIND", nullptr)) {
        bind_text = trimView(raw);
    }
    PeerAddress bind_addr;
    if (!parseAddress(bind_text, bind_addr, true)) {
        return fail("invalid VORK_CLUSTER_BIND (expected host:port)");
    }
    cfg.bind_host = bind_addr.host;
    cfg.bind_port = bind_addr.port;

    if (const char* raw = platform::env_value("VORK_CLUSTER_ADVERTISE", nullptr)) {
        const std::string advertise_text = trimView(raw);
        if (!advertise_text.empty()) {
            PeerAddress adv;
            if (!parseAddress(advertise_text, adv, true)) {
                return fail("invalid VORK_CLUSTER_ADVERTISE (expected host:port)");
            }
            cfg.advertise_host = adv.host;
            cfg.advertise_port = adv.port;
        }
    }

    if (const char* raw = platform::env_value("VORK_CLUSTER_SEEDS", nullptr)) {
        const std::string seeds_text = trimView(raw);
        std::size_t start = 0;
        while (start <= seeds_text.size()) {
            const auto comma = seeds_text.find(',', start);
            const std::size_t end = (comma == std::string::npos) ? seeds_text.size() : comma;
            const std::string token = trimView(std::string_view(seeds_text).substr(start, end - start));
            if (!token.empty()) {
                PeerAddress seed;
                if (!parseAddress(token, seed, false)) {
                    return fail("invalid VORK_CLUSTER_SEEDS entry: " + token);
                }
                bool duplicate = false;
                for (const auto& existing : cfg.seeds) {
                    if (existing == seed) { duplicate = true; break; }
                }
                if (!duplicate) cfg.seeds.push_back(std::move(seed));
            }
            if (comma == std::string::npos) break;
            start = comma + 1;
        }
    }

    const char* key_raw = platform::env_value("VORK_CLUSTER_KEY", nullptr);
    if (!key_raw) {
        return fail("VORK_CLUSTER_KEY is required when clustering is enabled");
    }
    const std::string key_text = trimView(key_raw);
    if (key_text.empty()) {
        return fail("VORK_CLUSTER_KEY must not be empty");
    }
    if (!decodeHexKey(key_text, cfg.cluster_key)) {
        if (key_text.size() < 32) {
            return fail("invalid VORK_CLUSTER_KEY (use 64 hex chars or at least 32 characters)");
        }
        const auto digest = net::sha256(std::span<const std::uint8_t>(
            reinterpret_cast<const std::uint8_t*>(key_text.data()), key_text.size()));
        std::copy(digest.begin(), digest.end(), cfg.cluster_key.begin());
    }
    cfg.key_configured = true;

    if (const char* raw = platform::env_value("VORK_CLUSTER_HEARTBEAT_MS", nullptr)) {
        std::uint64_t value = 0;
        if (!parseUint64(trimView(raw), value) || value < 10 || value > 60000) {
            return fail("invalid VORK_CLUSTER_HEARTBEAT_MS");
        }
        cfg.heartbeat_interval = std::chrono::milliseconds(value);
    }
    {
        const char* raw = platform::env_value("VORK_CLUSTER_SUSPECT_MS", "VORK_CLUSTER_SUSPECT_TIMEOUT_MS");
        if (raw) {
            std::uint64_t value = 0;
            if (!parseUint64(trimView(raw), value) || value < 10 || value > 600000) {
                return fail("invalid VORK_CLUSTER_SUSPECT_MS");
            }
            cfg.suspect_timeout = std::chrono::milliseconds(value);
        }
    }
    {
        const char* raw = platform::env_value("VORK_CLUSTER_DEAD_MS", "VORK_CLUSTER_DEAD_TIMEOUT_MS");
        if (raw) {
            std::uint64_t value = 0;
            if (!parseUint64(trimView(raw), value) || value < 10 || value > 3'600'000) {
                return fail("invalid VORK_CLUSTER_DEAD_MS");
            }
            cfg.dead_timeout = std::chrono::milliseconds(value);
        }
    }
    if (cfg.dead_timeout <= cfg.suspect_timeout) {
        return fail("VORK_CLUSTER_DEAD_MS must be greater than VORK_CLUSTER_SUSPECT_MS");
    }
    if (const char* raw = platform::env_value("VORK_CLUSTER_QUEUE_MAX", nullptr)) {
        std::uint64_t value = 0;
        if (!parseUint64(trimView(raw), value) || value < 1 || value > 1'000'000) {
            return fail("invalid VORK_CLUSTER_QUEUE_MAX");
        }
        cfg.max_peer_queue = static_cast<std::size_t>(value);
    }
    if (const char* raw = platform::env_value("VORK_CLUSTER_SYNC_INTERVAL_MS", nullptr)) {
        std::uint64_t value = 0;
        if (!parseUint64(trimView(raw), value) || value < 10 || value > 3'600'000) {
            return fail("invalid VORK_CLUSTER_SYNC_INTERVAL_MS");
        }
        cfg.sync_interval = std::chrono::milliseconds(value);
    }
    if (const char* raw = platform::env_value("VORK_CLUSTER_WRITE_QUORUM", nullptr)) {
        std::string mode = trimView(raw);
        for (char& c : mode) {
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        if (mode == "async" || mode == "async_ack" || mode == "local") {
            cfg.write_mode = WriteMode::Async;
        } else if (mode == "majority" || mode == "quorum") {
            cfg.write_mode = WriteMode::Majority;
        } else {
            return fail("invalid VORK_CLUSTER_WRITE_QUORUM (expected async, majority or quorum)");
        }
    }
    if (const char* raw = platform::env_value("VORK_CLUSTER_ACK_TIMEOUT_MS", nullptr)) {
        std::uint64_t value = 0;
        if (!parseUint64(trimView(raw), value) || value < 10 || value > 600'000) {
            return fail("invalid VORK_CLUSTER_ACK_TIMEOUT_MS");
        }
        cfg.ack_timeout = std::chrono::milliseconds(value);
    }
    if (const char* raw = platform::env_value("VORK_CLUSTER_TOMBSTONE_TTL_MS", nullptr)) {
        std::uint64_t value = 0;
        if (!parseUint64(trimView(raw), value) || value < 10 ||
            value > 30ULL * 24ULL * 60ULL * 60ULL * 1000ULL) {
            return fail("invalid VORK_CLUSTER_TOMBSTONE_TTL_MS");
        }
        cfg.tombstone_ttl = std::chrono::milliseconds(value);
    }

    out = cfg;
    if (error) error->clear();
    return true;
}

HlcClock::HlcClock(std::string node_id) : node_id_(std::move(node_id)) {}

HlcTimestamp HlcClock::now() {
    std::lock_guard lock(mtx_);
    const auto system_now = std::chrono::system_clock::now().time_since_epoch();
    const std::uint64_t physical = static_cast<std::uint64_t>(
        std::max<std::int64_t>(0, std::chrono::duration_cast<std::chrono::nanoseconds>(system_now).count()));
    if (physical > last_physical_ns_) {
        last_physical_ns_ = physical;
        last_logical_ = 0;
    } else {
        if (last_logical_ == std::numeric_limits<std::uint32_t>::max()) {
            ++last_physical_ns_;
            last_logical_ = 0;
        } else {
            ++last_logical_;
        }
    }
    return HlcTimestamp{last_physical_ns_, last_logical_, node_id_};
}

HlcTimestamp HlcClock::observe(const HlcTimestamp& remote) {
    std::lock_guard lock(mtx_);
    if (remote.physical_ns > last_physical_ns_) {
        last_physical_ns_ = remote.physical_ns;
        last_logical_ = remote.logical;
    } else if (remote.physical_ns == last_physical_ns_ && remote.logical > last_logical_) {
        last_logical_ = remote.logical;
    }
    return HlcTimestamp{last_physical_ns_, last_logical_, node_id_};
}

struct ClusterNode::Impl {
    explicit Impl(ClusterConfig c) : cfg(std::move(c)) {}

    ClusterConfig cfg;
    net::NodeTransportConfig transport_cfg{};
    std::optional<net::NodeListener> listener;
    std::string bind_string;
    std::string advertise_host;
    std::uint16_t advertise_port{0};
    std::uint16_t listen_port{0};
    std::uint64_t incarnation{0};

    std::atomic<bool> running{false};
    std::thread listen_thread;
    std::thread timer_thread;
    std::mutex timer_mtx;
    std::condition_variable timer_cv;

    mutable std::mutex mtx;
    std::unordered_map<std::string, PeerRecord> peers;
    std::unordered_map<std::string, std::shared_ptr<PeerConnection>> conns;
    std::unordered_set<std::shared_ptr<PeerConnection>> pending;
    std::unordered_set<std::string> connecting;
    std::unordered_map<std::string, Clock::time_point> last_attempt;
    FrameHandler frame_handler;
    PeerAliveHandler alive_handler;

    std::mutex thread_mtx;
    std::condition_variable thread_cv;
    std::size_t active_threads{0};

    std::atomic<std::uint64_t> dropped_messages{0};

    void spawnThread(std::function<void()> fn) {
        {
            std::lock_guard lock(thread_mtx);
            ++active_threads;
        }
        try {
            std::thread([this, fn = std::move(fn)]() mutable {
                try {
                    fn();
                } catch (...) {
                }
                {
                    std::lock_guard lock(thread_mtx);
                    --active_threads;
                }
                thread_cv.notify_all();
            }).detach();
        } catch (...) {
            std::lock_guard lock(thread_mtx);
            --active_threads;
            thread_cv.notify_all();
        }
    }

    [[nodiscard]] std::string selfAddressKey() const {
        return advertise_host + ":" + std::to_string(advertise_port);
    }

    bool isSelfAddress(const PeerAddress& addr) const {
        if (addr.port != listen_port && addr.port != advertise_port) return false;
        if (addr.host == advertise_host) return true;
        if (addr.host == "127.0.0.1" || addr.host == "localhost") {
            return advertise_host == "127.0.0.1" || advertise_host == "localhost";
        }
        if (addr.host == bind_string) return true;
        return false;
    }

    std::vector<PeerHint> hintsLocked() const {
        std::vector<PeerHint> hints;
        hints.reserve(std::min<std::size_t>(peers.size(), kMaxPeersPerMessage));
        for (const auto& [id, peer] : peers) {
            if (id == cfg.node_id) continue;
            if (peer.address.port == 0) continue;
            PeerHint h;
            h.node_id = id;
            h.host = peer.address.host;
            h.port = peer.address.port;
            h.state = peer.state;
            h.incarnation = peer.incarnation;
            hints.push_back(std::move(h));
            if (hints.size() >= kMaxPeersPerMessage) break;
        }
        return hints;
    }

    void mergeHintsLocked(const std::vector<PeerHint>& hints, Clock::time_point now) {
        for (const auto& h : hints) {
            if (h.node_id.empty() || h.node_id == cfg.node_id || h.port == 0) continue;
            auto it = peers.find(h.node_id);
            if (it == peers.end()) {
                if (peers.size() >= kMaxKnownPeers) continue;
                PeerRecord rec;
                rec.node_id = h.node_id;
                rec.address = PeerAddress{h.host, h.port};
                rec.state = h.state;
                rec.incarnation = h.incarnation;
                rec.last_seen = now;
                peers.emplace(h.node_id, std::move(rec));
                continue;
            }
            auto& rec = it->second;
            if (rec.address.port == 0) rec.address = PeerAddress{h.host, h.port};
            if (!conns.contains(h.node_id) && h.port != 0) {
                rec.address = PeerAddress{h.host, h.port};
            }
            rec.incarnation = std::max(rec.incarnation, h.incarnation);
        }
    }

    bool enqueue(const std::shared_ptr<PeerConnection>& conn,
                 std::span<const std::uint8_t> payload) {
        if (!conn || conn->closed.load(std::memory_order_acquire)) return false;
        if (payload.empty()) return false;
        std::lock_guard lock(conn->queue_mtx);
        if (conn->stopping || conn->closed.load(std::memory_order_acquire)) return false;
        if (conn->queue.size() >= cfg.max_peer_queue) {
            conn->queue.pop_front();
            dropped_messages.fetch_add(1, std::memory_order_relaxed);
        }
        conn->queue.emplace_back(payload.begin(), payload.end());
        conn->queue_cv.notify_one();
        return true;
    }

    void shutdownConnection(const std::shared_ptr<PeerConnection>& conn) {
        if (!conn) return;
        conn->requestStop();
        std::lock_guard lock(mtx);
        pending.erase(conn);
        if (!conn->peer_id.empty()) {
            auto it = conns.find(conn->peer_id);
            if (it != conns.end() && it->second == conn) conns.erase(it);
        }
    }

    std::vector<std::uint8_t> makeHelloPayload() {
        std::vector<PeerHint> hints;
        {
            std::lock_guard lock(mtx);
            hints = hintsLocked();
        }
        return encodeHello(cfg.node_id, advertise_host, advertise_port,
                           incarnation, hints);
    }

    bool exchangeHello(const std::shared_ptr<PeerConnection>& conn, bool outbound,
                       std::string_view expected_peer_id = {}) {
        auto hello = makeHelloPayload();
        std::vector<std::uint8_t> incoming;
        if (outbound) {
            if (!conn->channel->sendFrame(hello)) return false;
            if (!conn->channel->recvFrame(incoming)) return false;
        } else {
            if (!conn->channel->recvFrame(incoming)) return false;
            if (!conn->channel->sendFrame(hello)) return false;
        }
        HelloMessage remote;
        if (!decodeHello(incoming, remote)) return false;
        if (remote.node_id == cfg.node_id) return false;
        if (!expected_peer_id.empty() && remote.node_id != expected_peer_id) return false;
        return registerConnection(conn, remote);
    }

    void startWorkers(const std::shared_ptr<PeerConnection>& conn) {
        spawnThread([this, conn] { readerLoop(conn); });
        spawnThread([this, conn] { writerLoop(conn); });
    }

    bool registerConnection(const std::shared_ptr<PeerConnection>& conn,
                            const HelloMessage& hello) {
        std::shared_ptr<PeerConnection> old_to_close;
        PeerAliveHandler alive_cb;
        const auto now = Clock::now();
        {
            std::lock_guard lock(mtx);
            if (!running.load(std::memory_order_acquire)) return false;
            mergeHintsLocked(hello.peers, now);

            auto& rec = peers[hello.node_id];
            rec.node_id = hello.node_id;
            rec.address = PeerAddress{hello.host, hello.port};
            rec.state = PeerState::Alive;
            rec.incarnation = std::max(rec.incarnation, hello.incarnation);
            rec.last_seen = now;

            const bool prefer_outbound = cfg.node_id < hello.node_id;
            const bool new_preferred = (conn->outbound == prefer_outbound);

            auto existing_it = conns.find(hello.node_id);
            if (existing_it != conns.end() && !existing_it->second->closed.load()) {
                auto existing = existing_it->second;
                const bool old_preferred = (existing->outbound == prefer_outbound);
                if (old_preferred && !new_preferred) {
                    return false;
                }
                if (!old_preferred && new_preferred) {
                    old_to_close = existing;
                    conns[hello.node_id] = conn;
                } else {
                    return false;
                }
            } else {
                if (existing_it != conns.end()) old_to_close = existing_it->second;
                conns[hello.node_id] = conn;
            }
            conn->peer_id = hello.node_id;
            pending.erase(conn);
            alive_cb = alive_handler;
        }

        if (old_to_close) old_to_close->requestStop();
        startWorkers(conn);
        if (alive_cb) alive_cb(conn->peer_id);
        return true;
    }

    void handleInboundFrame(const std::shared_ptr<PeerConnection>& conn,
                            const std::vector<std::uint8_t>& payload) {
        FrameHandler handler;
        PeerAliveHandler alive_cb;
        const auto now = Clock::now();
        {
            std::lock_guard lock(mtx);
            auto conn_it = conns.find(conn->peer_id);
            if (conn_it == conns.end() || conn_it->second != conn) return;
            auto peer_it = peers.find(conn->peer_id);
            if (peer_it != peers.end()) {
                if (peer_it->second.state != PeerState::Alive) {
                    alive_cb = alive_handler;
                }
                peer_it->second.last_seen = now;
                peer_it->second.state = PeerState::Alive;
            }
            handler = frame_handler;
        }
        if (alive_cb) alive_cb(conn->peer_id);
        if (payload.empty()) return;
        if (payload[0] == kMsgGossip) {
            GossipMessage gossip;
            if (!decodeGossip(payload, gossip)) return;
            if (gossip.node_id != conn->peer_id) return;
            std::lock_guard lock(mtx);
            mergeHintsLocked(gossip.peers, Clock::now());
            auto it = peers.find(conn->peer_id);
            if (it != peers.end()) {
                it->second.incarnation = std::max(it->second.incarnation, gossip.incarnation);
                it->second.last_seen = Clock::now();
                it->second.state = PeerState::Alive;
            }
            return;
        }
        if (payload[0] == kMsgHello) {
            HelloMessage hello;
            if (!decodeHello(payload, hello)) return;
            if (hello.node_id != conn->peer_id) return;
            std::lock_guard lock(mtx);
            mergeHintsLocked(hello.peers, Clock::now());
            return;
        }
        if (handler) handler(conn->peer_id, payload);
    }

    void readerLoop(const std::shared_ptr<PeerConnection>& conn) {
        while (running.load(std::memory_order_acquire) &&
               !conn->closed.load(std::memory_order_acquire)) {
            std::vector<std::uint8_t> payload;
            std::error_code ec;
            if (!conn->channel->recvFrame(payload, &ec)) break;
            handleInboundFrame(conn, payload);
        }
        shutdownConnection(conn);
    }

    void writerLoop(const std::shared_ptr<PeerConnection>& conn) {
        while (true) {
            std::vector<std::uint8_t> payload;
            {
                std::unique_lock lock(conn->queue_mtx);
                conn->queue_cv.wait(lock, [&] {
                    return conn->stopping || !conn->queue.empty();
                });
                if (conn->stopping) break;
                payload = std::move(conn->queue.front());
                conn->queue.pop_front();
            }
            std::error_code ec;
            if (!conn->channel->sendFrame(payload, &ec)) break;
        }
        shutdownConnection(conn);
    }

    void handleAccepted(platform::SocketHandle fd) {
        (void)platform::set_socket_timeouts(fd, transport_cfg.handshake_timeout,
                                            transport_cfg.handshake_timeout);
        auto conn = std::make_shared<PeerConnection>();
        conn->outbound = false;
        conn->channel = std::make_unique<net::SecureChannel>(
            std::make_unique<net::SocketStream>(fd), transport_cfg.max_frame_size);
        {
            std::lock_guard lock(mtx);
            if (!running.load(std::memory_order_acquire)) {
                conn->requestStop();
                return;
            }
            pending.insert(conn);
        }
        std::error_code ec;
        if (!conn->channel->handshakeServer(cfg.cluster_key, &ec)) {
            shutdownConnection(conn);
            return;
        }
        if (!platform::set_socket_timeouts(fd, transport_cfg.io_timeout,
                                           transport_cfg.io_timeout)) {
            shutdownConnection(conn);
            return;
        }
        if (!exchangeHello(conn, false)) {
            shutdownConnection(conn);
        }
    }

    void doConnect(PeerAddress addr, std::string addr_key) {
        struct Guard {
            Impl* self;
            std::string key;
            ~Guard() {
                std::lock_guard lock(self->mtx);
                self->connecting.erase(key);
            }
        } guard{this, addr_key};

        std::error_code ec;
        auto channel = net::NodeConnector::connect(
            addr.host, addr.port, cfg.cluster_key, transport_cfg, &ec);
        if (!channel) return;

        auto conn = std::make_shared<PeerConnection>();
        conn->outbound = true;
        conn->channel = std::move(channel);
        {
            std::lock_guard lock(mtx);
            if (!running.load(std::memory_order_acquire)) {
                conn->requestStop();
                return;
            }
            pending.insert(conn);
        }
        if (!exchangeHello(conn, true)) {
            shutdownConnection(conn);
        }
    }

    void checkLiveness(Clock::time_point now) {
        std::lock_guard lock(mtx);
        for (auto& [id, peer] : peers) {
            if (id == cfg.node_id) continue;
            const auto elapsed = now - peer.last_seen;
            if (elapsed >= cfg.dead_timeout) {
                peer.state = PeerState::Dead;
            } else if (elapsed >= cfg.suspect_timeout) {
                if (peer.state == PeerState::Alive) peer.state = PeerState::Suspect;
            }
        }
    }

    void sendGossip() {
        std::vector<std::shared_ptr<PeerConnection>> targets;
        std::vector<std::uint8_t> payload;
        {
            std::lock_guard lock(mtx);
            targets.reserve(conns.size());
            for (const auto& [_, conn] : conns) targets.push_back(conn);
            payload = encodeGossip(cfg.node_id, incarnation, hintsLocked());
        }
        for (const auto& conn : targets) {
            (void)enqueue(conn, payload);
        }
    }

    void attemptConnections(Clock::time_point now) {
        const auto retry_interval = cfg.heartbeat_interval;
        std::vector<std::pair<std::string, PeerAddress>> attempts;
        {
            std::lock_guard lock(mtx);
            if (!running.load(std::memory_order_acquire)) return;

            std::set<std::string> seen_keys;
            auto try_add = [&](const PeerAddress& addr) {
                if (addr.port == 0 || isSelfAddress(addr)) return;
                const std::string key = addr.toString();
                if (!seen_keys.insert(key).second) return;
                if (connecting.contains(key)) return;
                auto last_it = last_attempt.find(key);
                if (last_it != last_attempt.end() &&
                    now - last_it->second < retry_interval) {
                    return;
                }
                attempts.emplace_back(key, addr);
            };

            for (const auto& [id, peer] : peers) {
                if (id == cfg.node_id) continue;
                if (conns.contains(id)) continue;
                try_add(peer.address);
            }
            for (const auto& seed : cfg.seeds) {
                bool already_connected = false;
                for (const auto& [id, peer] : peers) {
                    if (peer.address == seed && conns.contains(id)) {
                        already_connected = true;
                        break;
                    }
                }
                if (!already_connected) try_add(seed);
            }
            for (auto& [key, addr] : attempts) {
                if (!connecting.insert(key).second) continue;
                last_attempt[key] = now;
            }
        }
        for (auto& [key, addr] : attempts) {
            // Skip entries that failed insertion (should not occur given checks).
            bool should_connect = false;
            {
                std::lock_guard lock(mtx);
                should_connect = connecting.contains(key);
            }
            if (!should_connect) continue;
            spawnThread([this, addr, key] { doConnect(addr, key); });
        }
    }

    void timerLoop() {
        auto next_heartbeat = Clock::now();
        while (running.load(std::memory_order_acquire)) {
            const auto now = Clock::now();
            checkLiveness(now);
            if (now >= next_heartbeat) {
                sendGossip();
                attemptConnections(now);
                next_heartbeat = now + cfg.heartbeat_interval;
            }
            const auto wake = std::min(next_heartbeat, now + std::chrono::milliseconds(50));
            std::unique_lock lock(timer_mtx);
            timer_cv.wait_until(lock, wake, [&] {
                return !running.load(std::memory_order_acquire);
            });
        }
    }

    void listenLoop() {
        while (running.load(std::memory_order_acquire)) {
            if (!listener || !listener->waitReadable(std::chrono::milliseconds(50))) {
                continue;
            }
            if (!running.load(std::memory_order_acquire)) break;
            std::error_code ec;
            const auto fd = listener->acceptRaw(&ec);
            if (fd == platform::kInvalidSocket) continue;
            spawnThread([this, fd] { handleAccepted(fd); });
        }
    }

    bool start(std::string* error) {
        if (running.load(std::memory_order_acquire)) return true;
        if (!cfg.enabled) {
            if (error) *error = "cluster is not enabled";
            return false;
        }
        if (!cfg.key_configured) {
            if (error) *error = "cluster key is not configured";
            return false;
        }
        if (!validNodeId(cfg.node_id)) {
            if (error) *error = "invalid node_id";
            return false;
        }

        transport_cfg.handshake_timeout = std::chrono::milliseconds(3000);
        transport_cfg.io_timeout = std::max<std::chrono::milliseconds>(
            std::chrono::milliseconds(5000), cfg.dead_timeout * 2);
        transport_cfg.max_frame_size = net::kDefaultMaxFrameSize;

        std::error_code ec;
        auto bound = net::NodeListener::bind(cfg.bind_host, cfg.bind_port,
                                             transport_cfg, &ec);
        if (!bound) {
            if (error) {
                *error = "failed to bind cluster listener " + cfg.bind_host + ":" +
                         std::to_string(cfg.bind_port) + ": " + ec.message();
            }
            return false;
        }
        listener.emplace(std::move(*bound));
        listen_port = listener->localPort();
        if (listen_port == 0) {
            listener->close();
            listener.reset();
            if (error) *error = "cluster listener bound an invalid port";
            return false;
        }

        advertise_host = cfg.advertise_host;
        if (advertise_host.empty()) {
            advertise_host = isWildcardHost(cfg.bind_host) ? "127.0.0.1" : cfg.bind_host;
        }
        advertise_port = (cfg.advertise_port != 0) ? cfg.advertise_port : listen_port;
        bind_string = cfg.bind_host + ":" + std::to_string(listen_port);
        incarnation = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch()).count());

        {
            std::lock_guard lock(mtx);
            peers.clear();
            conns.clear();
            pending.clear();
            connecting.clear();
            last_attempt.clear();
        }
        running.store(true, std::memory_order_release);
        try {
            listen_thread = std::thread([this] { listenLoop(); });
            timer_thread = std::thread([this] { timerLoop(); });
        } catch (...) {
            running.store(false, std::memory_order_release);
            timer_cv.notify_all();
            if (listen_thread.joinable()) listen_thread.join();
            if (timer_thread.joinable()) timer_thread.join();
            listener->close();
            listener.reset();
            if (error) *error = "failed to start cluster threads";
            return false;
        }
        return true;
    }

    void stop() {
        if (!running.exchange(false, std::memory_order_acq_rel)) return;
        timer_cv.notify_all();
        if (listen_thread.joinable()) listen_thread.join();
        if (timer_thread.joinable()) timer_thread.join();

        std::vector<std::shared_ptr<PeerConnection>> all;
        {
            std::lock_guard lock(mtx);
            for (const auto& conn : pending) all.push_back(conn);
            for (const auto& [_, conn] : conns) all.push_back(conn);
        }
        for (const auto& conn : all) conn->requestStop();

        {
            std::unique_lock lock(thread_mtx);
            thread_cv.wait(lock, [&] { return active_threads == 0; });
        }
        {
            std::lock_guard lock(mtx);
            pending.clear();
            conns.clear();
        }
        if (listener) {
            listener->close();
            listener.reset();
        }
    }
};

ClusterNode::ClusterNode(ClusterConfig config)
    : impl_(std::make_unique<Impl>(std::move(config))) {}

ClusterNode::~ClusterNode() {
    if (impl_) impl_->stop();
}

bool ClusterNode::start(std::string* error) {
    return impl_->start(error);
}

void ClusterNode::stop() {
    if (impl_) impl_->stop();
}

bool ClusterNode::running() const noexcept {
    return impl_ && impl_->running.load(std::memory_order_acquire);
}

void ClusterNode::setFrameHandler(FrameHandler handler) {
    std::lock_guard lock(impl_->mtx);
    impl_->frame_handler = std::move(handler);
}

void ClusterNode::setPeerAliveHandler(PeerAliveHandler handler) {
    std::lock_guard lock(impl_->mtx);
    impl_->alive_handler = std::move(handler);
}

bool ClusterNode::sendToPeer(std::string_view peer_id,
                             std::span<const std::uint8_t> payload) {
    std::shared_ptr<PeerConnection> conn;
    {
        std::lock_guard lock(impl_->mtx);
        auto it = impl_->conns.find(std::string(peer_id));
        if (it == impl_->conns.end()) return false;
        conn = it->second;
    }
    return impl_->enqueue(conn, payload);
}

std::size_t ClusterNode::memberCount() const {
    std::lock_guard lock(impl_->mtx);
    return impl_->peers.size() + 1;
}

std::vector<std::string> ClusterNode::alivePeerIds() const {
    std::lock_guard lock(impl_->mtx);
    std::vector<std::string> ids;
    for (const auto& [id, peer] : impl_->peers) {
        if (peer.state == PeerState::Alive && impl_->conns.contains(id)) {
            ids.push_back(id);
        }
    }
    return ids;
}

ClusterStatusInfo ClusterNode::status() const {
    ClusterStatusInfo info;
    info.enabled = true;
    info.node_id = impl_->cfg.node_id;
    info.bind_address = impl_->bind_string;
    info.advertise_address = impl_->advertise_host + ":" +
                             std::to_string(impl_->advertise_port);
    info.heartbeat_ms = static_cast<std::uint64_t>(impl_->cfg.heartbeat_interval.count());
    info.suspect_timeout_ms = static_cast<std::uint64_t>(impl_->cfg.suspect_timeout.count());
    info.dead_timeout_ms = static_cast<std::uint64_t>(impl_->cfg.dead_timeout.count());
    info.write_mode = writeModeName(impl_->cfg.write_mode);
    info.ack_timeout_ms = static_cast<std::uint64_t>(impl_->cfg.ack_timeout.count());

    const auto now = Clock::now();
    std::vector<std::shared_ptr<PeerConnection>> conns;
    {
        std::lock_guard lock(impl_->mtx);
        info.peers.reserve(impl_->peers.size());
        for (const auto& [id, peer] : impl_->peers) {
            if (id == impl_->cfg.node_id) continue;
            ClusterPeerInfo p;
            p.node_id = id;
            p.address = peer.address.toString();
            p.state = peer.state;
            p.incarnation = peer.incarnation;
            p.last_seen_ms_ago = std::max<std::int64_t>(
                0, std::chrono::duration_cast<std::chrono::milliseconds>(
                       now - peer.last_seen).count());
            if (p.state == PeerState::Alive) ++info.alive_peers;
            else if (p.state == PeerState::Suspect) ++info.suspect_peers;
            else ++info.dead_peers;
            info.peers.push_back(std::move(p));
        }
        conns.reserve(impl_->conns.size());
        for (const auto& [_, conn] : impl_->conns) conns.push_back(conn);
    }
    std::sort(info.peers.begin(), info.peers.end(),
              [](const ClusterPeerInfo& a, const ClusterPeerInfo& b) {
                  return a.node_id < b.node_id;
              });
    std::uint64_t queued = 0;
    for (const auto& conn : conns) {
        std::lock_guard lock(conn->queue_mtx);
        queued += conn->queue.size();
    }
    info.queued_messages = queued;
    info.dropped_messages = impl_->dropped_messages.load(std::memory_order_relaxed);
    return info;
}

const ClusterConfig& ClusterNode::config() const noexcept {
    return impl_->cfg;
}

} // namespace vork::cluster
