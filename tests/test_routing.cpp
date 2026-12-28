#include "runner.hpp"

#include "klib/ipc/protocol.hpp"

#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

using namespace klib;
using namespace klib::ipc;

namespace {

constexpr std::array<OpCode, 27> kAllOpcodes = {
    OpCode::PING, OpCode::PUT, OpCode::GET, OpCode::ERASE, OpCode::CONTAINS,
    OpCode::KEYS, OpCode::SIZE, OpCode::SCAN_PREFIX, OpCode::SCAN_RANGE,
    OpCode::LAST_N, OpCode::PURGE_TTL, OpCode::CREATE_TABLE, OpCode::DROP_TABLE,
    OpCode::HAS_TABLE, OpCode::TABLES, OpCode::CLEAR_VAULT, OpCode::SAVE_NOW,
    OpCode::TELEMETRY, OpCode::MOUNT_OVERLAY, OpCode::UNMOUNT_OVERLAY,
    OpCode::MERGE_OVERLAY, OpCode::OVERLAY_STATUS, OpCode::OK, OpCode::NOT_FOUND,
    OpCode::ERR_INVALID, OpCode::ERR_ACCESS, OpCode::ERR_INTERNAL};

static_assert(HEADER_SIZE == 16);
static_assert(sizeof(LEGACY_OPCODE_ROUTES) == 512);
static_assert(LEGACY_OPCODE_ROUTES.size() == 256);
static_assert(encodeRoute(RouteDomain::System, RouteVerb::Read, RouteMode::Auto) == 0x000);
static_assert(encodeRoute(RouteDomain::KV, RouteVerb::Write, RouteMode::Auto) == 0x048);
static_assert(encodeRoute(RouteDomain::Admin, RouteVerb::Control, RouteMode::String) == 0x1FC);
static_assert(LEGACY_OPCODE_ROUTES[static_cast<uint8_t>(OpCode::PUT)] == 0x048);
static_assert(LEGACY_OPCODE_ROUTES[static_cast<uint8_t>(OpCode::MOUNT_OVERLAY)] == 0x148);
static_assert(LEGACY_OPCODE_ROUTES[static_cast<uint8_t>(OpCode::ERR_ACCESS)] == 0x1FB);
static_assert(LEGACY_OPCODE_ROUTES[0x00] == INVALID_ROUTE);
static_assert(LEGACY_OPCODE_ROUTES[0x7F] == INVALID_ROUTE);
static_assert(routes::Get.raw == 0x040);
static_assert(routes::MergeOverlay.raw == 0x168);

} // namespace

KLIB_TEST("routing/bit_layout_and_roundtrip") {
    for (uint16_t d = 0; d < 8; ++d) {
        for (uint16_t v = 0; v < 8; ++v) {
            for (uint16_t m = 0; m < 8; ++m) {
                const auto domain = static_cast<RouteDomain>(d);
                const auto verb = static_cast<RouteVerb>(v);
                const auto mode = static_cast<RouteMode>(m);
                const uint16_t code = encodeRoute(domain, verb, mode);
                CHECK(code == static_cast<uint16_t>((d << 6) | (v << 3) | m));
                CHECK((code & ROUTE_FLAGS_MASK) == 0);
                const RouteFields fields = decodeRoute(code);
                CHECK(fields.domain == domain);
                CHECK(fields.verb == verb);
                CHECK(fields.mode == mode);
                const RouteCode route{code};
                CHECK(route.domain() == domain);
                CHECK(route.verb() == verb);
                CHECK(route.mode() == mode);
                CHECK(route.flags() == 0);
                CHECK(route.isValid());
                CHECK(route.isWrite() == isMutatingVerb(verb));
            }
        }
    }

    for (uint16_t v = 0; v < 8; ++v) {
        const auto verb = static_cast<RouteVerb>(v);
        const bool expected = (verb == RouteVerb::Write || verb == RouteVerb::Delete ||
                               verb == RouteVerb::Merge);
        CHECK(isMutatingVerb(verb) == expected);
    }

    std::array<int, 512> seen{};
    seen.fill(0);
    for (OpCode op : kAllOpcodes) {
        const RouteCode route = RouteCode::fromOpCode(op);
        CHECK(route.isValid());
        CHECK(route.raw < 512);
        if (route.raw < 512) {
            CHECK(seen[route.raw] == 0);
            seen[route.raw]++;
        }
        const auto roundtrip = route.toOpCode();
        REQUIRE(roundtrip.has_value());
        CHECK(*roundtrip == op);
    }

    const RouteCode flagged{static_cast<uint16_t>(0x0200 | routes::Get.raw)};
    CHECK(flagged.flags() == 1);
    CHECK(flagged.domain() == RouteDomain::KV);

    const RouteCode unused{encodeRoute(RouteDomain::Batch, RouteVerb::Read, RouteMode::Bytes)};
    CHECK(unused.isValid());
    CHECK(!unused.toOpCode().has_value());
    CHECK(!RouteCode::invalid().isValid());
    CHECK(!RouteCode::invalid().toOpCode().has_value());
}

KLIB_TEST("routing/kipc0002_wire_frames") {
    const RouteCode get_route = routes::Get;
    const uint32_t payload_len = 1234;
    const uint32_t seq = 77;
    const KIPCHeader header = KIPCHeader::forRoute(get_route, payload_len, seq);
    const auto raw = header.serialize();

    CHECK(raw.size() == HEADER_SIZE);
    CHECK(raw[0] == 'K' && raw[1] == 'I' && raw[2] == 'P' && raw[3] == 'C');
    CHECK(raw[4] == PROTOCOL_VERSION);
    CHECK(raw[4] == 0x02);
    uint16_t packed_route = 0;
    std::memcpy(&packed_route, raw.data() + 5, sizeof(uint16_t));
    CHECK(packed_route == get_route.raw);
    CHECK(raw[7] == 0);
    uint32_t packed_len = 0;
    std::memcpy(&packed_len, raw.data() + 8, sizeof(uint32_t));
    CHECK(packed_len == payload_len);
    uint32_t packed_seq = 0;
    std::memcpy(&packed_seq, raw.data() + 12, sizeof(uint32_t));
    CHECK(packed_seq == seq);

    KIPCHeader parsed;
    REQUIRE(KIPCHeader::deserialize(raw, parsed));
    CHECK(parsed.version == PROTOCOL_VERSION);
    CHECK(parsed.route == get_route);
    CHECK(parsed.payload_len == payload_len);
    CHECK(parsed.sequence_id == seq);
    CHECK(parsed.legacy_flags == 0);

    // Reserved byte 7 must be zero.
    auto reserved_byte = raw;
    reserved_byte[7] = 1;
    CHECK(!KIPCHeader::deserialize(reserved_byte, parsed));

    // Reserved upper 7 route bits must be zero.
    KIPCHeader flagged_header = KIPCHeader::forRoute(
        RouteCode{static_cast<uint16_t>(0x0200 | get_route.raw)}, 0, 1);
    const auto flagged_raw = flagged_header.serialize();
    CHECK(!KIPCHeader::deserialize(flagged_raw, parsed));

    // Payload limit.
    KIPCHeader too_large = KIPCHeader::forRoute(get_route, MAX_PAYLOAD_SIZE + 1, 1);
    CHECK(!KIPCHeader::deserialize(too_large.serialize(), parsed));

    // Bad magic/version.
    auto bad_version = raw;
    bad_version[4] = 0x7F;
    CHECK(!KIPCHeader::deserialize(bad_version, parsed));
    auto bad_magic = raw;
    bad_magic[0] = 'X';
    CHECK(!KIPCHeader::deserialize(bad_magic, parsed));

    // Legacy KIPC0001 frame.
    const KIPCHeader legacy = KIPCHeader::forLegacy(OpCode::MOUNT_OVERLAY, 3, 9);
    const auto legacy_raw = legacy.serialize();
    CHECK(legacy_raw[4] == PROTOCOL_VERSION_LEGACY);
    CHECK(legacy_raw[4] == 0x01);
    CHECK(legacy_raw[5] == static_cast<uint8_t>(OpCode::MOUNT_OVERLAY));
    REQUIRE(KIPCHeader::deserialize(legacy_raw, parsed));
    CHECK(parsed.version == PROTOCOL_VERSION_LEGACY);
    CHECK(parsed.route == routes::MountOverlay);
    CHECK(parsed.payload_len == 3);
    CHECK(parsed.sequence_id == 9);

    // Unknown legacy opcode maps to INVALID_ROUTE.
    auto unknown_legacy = legacy_raw;
    unknown_legacy[5] = 0x7E;
    REQUIRE(KIPCHeader::deserialize(unknown_legacy, parsed));
    CHECK(parsed.route == RouteCode::invalid());
    CHECK(!parsed.route.isValid());

    // Response status routes and version mirroring.
    const std::array<OpCode, 5> statuses = {
        OpCode::OK, OpCode::NOT_FOUND, OpCode::ERR_INVALID,
        OpCode::ERR_ACCESS, OpCode::ERR_INTERNAL};
    for (OpCode status : statuses) {
        const KIPCHeader v2 = KIPCHeader::forStatus(PROTOCOL_VERSION, status, 12, 0);
        const auto v2_raw = v2.serialize();
        CHECK(v2_raw[4] == 0x02);
        REQUIRE(KIPCHeader::deserialize(v2_raw, parsed));
        const auto decoded = parsed.route.toOpCode();
        REQUIRE(decoded.has_value());
        CHECK(*decoded == status);

        const KIPCHeader v1 = KIPCHeader::forStatus(PROTOCOL_VERSION_LEGACY, status, 12, 0);
        const auto v1_raw = v1.serialize();
        CHECK(v1_raw[4] == 0x01);
        CHECK(v1_raw[5] == static_cast<uint8_t>(status));
    }
}

#ifndef _WIN32

#include "test_process.hpp"
#include "test_temp.hpp"

#include "klib/ipc/client.hpp"

#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>

#ifndef KLIB_BIN_KLIBD
#define KLIB_BIN_KLIBD "klibd"
#endif

using klib::tests::Process;
using klib::tests::TempDir;

namespace {

struct RoutingEnv {
    TempDir tmp;
    std::filesystem::path socket;
    std::filesystem::path data;
    klib::tests::Process daemon;

    explicit RoutingEnv(const char* suffix)
        : tmp(suffix), socket(tmp("vortex.sock")), data(tmp("data")) {}

    klib::tests::Process startDaemon(const std::vector<std::string>& extra = {}) {
        std::vector<std::string> args{KLIB_BIN_KLIBD,
                                      "--socket", socket.string(),
                                      "--data-dir", data.string(),
                                      "--save-interval", "60"};
        args.insert(args.end(), extra.begin(), extra.end());
        auto p = klib::tests::Process::launch(args, {}, tmp("klibd.log").string());
        if (!klib::tests::waitForSocket(socket, 4000)) p.stop();
        return p;
    }
};

int connectUnix(const std::filesystem::path& path) {
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    timeval tv{3, 0};
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    const std::string s = path.string();
    if (s.size() >= sizeof(addr.sun_path)) {
        ::close(fd);
        return -1;
    }
    std::strncpy(addr.sun_path, s.c_str(), sizeof(addr.sun_path) - 1);
    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::close(fd);
        return -1;
    }
    return fd;
}

bool sendAllFd(int fd, const uint8_t* data, std::size_t len) {
    std::size_t sent = 0;
    while (sent < len) {
        const ssize_t n = ::send(fd, data + sent, len - sent, MSG_NOSIGNAL);
        if (n <= 0) return false;
        sent += static_cast<std::size_t>(n);
    }
    return true;
}

bool recvAllFd(int fd, uint8_t* data, std::size_t len) {
    std::size_t got = 0;
    while (got < len) {
        const ssize_t n = ::recv(fd, data + got, len - got, 0);
        if (n <= 0) return false;
        got += static_cast<std::size_t>(n);
    }
    return true;
}

struct RawReply {
    bool ok{false};
    KIPCHeader header;
    std::vector<uint8_t> payload;
};

RawReply rawTransact(int fd, const std::array<uint8_t, HEADER_SIZE>& frame_header,
                     const std::vector<uint8_t>& payload) {
    RawReply reply;
    if (!sendAllFd(fd, frame_header.data(), frame_header.size())) return reply;
    if (!payload.empty() && !sendAllFd(fd, payload.data(), payload.size())) return reply;
    std::array<uint8_t, HEADER_SIZE> in{};
    if (!recvAllFd(fd, in.data(), in.size())) return reply;
    if (!KIPCHeader::deserialize(in, reply.header)) return reply;
    reply.payload.resize(reply.header.payload_len);
    if (reply.header.payload_len > 0 &&
        !recvAllFd(fd, reply.payload.data(), reply.payload.size())) {
        return RawReply{};
    }
    reply.ok = true;
    return reply;
}

RawReply rawTransact(int fd, const KIPCHeader& header, const std::vector<uint8_t>& payload = {}) {
    return rawTransact(fd, header.serialize(), payload);
}

std::vector<uint8_t> putPayload(std::string_view vault, std::string_view table,
                                std::string_view key, std::string_view value) {
    BufferWriter w;
    w.writeString(vault);
    w.writeString(table);
    w.writeString(key);
    w.writeCell(std::string(value));
    return std::move(w).extract();
}

} // namespace

KLIB_TEST("routing/kipc0002_daemon_and_legacy_compat") {
    RoutingEnv env("routing_wire");
    env.daemon = env.startDaemon();
    REQUIRE(env.daemon.pid > 0);

    const int fd = connectUnix(env.socket);
    REQUIRE(fd >= 0);

    // KIPC0002 PING
    auto reply = rawTransact(fd, KIPCHeader::forRoute(routes::Ping, 0, 11));
    REQUIRE(reply.ok);
    CHECK(reply.header.version == 0x02);
    CHECK(reply.header.route == routes::Ok);
    CHECK(reply.header.sequence_id == 11);
    {
        BufferReader r(reply.payload);
        std::string greeting;
        CHECK(r.readString(greeting) && greeting == "PONG_KLIBD_V2");
    }

    // KIPC0001 PING is translated through the legacy table and answered as v1.
    reply = rawTransact(fd, KIPCHeader::forLegacy(OpCode::PING, 0, 12));
    REQUIRE(reply.ok);
    CHECK(reply.header.version == 0x01);
    CHECK(reply.header.route == routes::Ok);
    CHECK(reply.header.sequence_id == 12);

    // KIPC0001 PUT then KIPC0002 GET share the same routed state.
    auto legacy_put_payload = putPayload("route_v", "t", "k", "legacy");
    const auto legacy_put_header = KIPCHeader::forLegacy(
        OpCode::PUT, static_cast<uint32_t>(legacy_put_payload.size()), 42);
    reply = rawTransact(fd, legacy_put_header, legacy_put_payload);
    REQUIRE(reply.ok);
    CHECK(reply.header.version == 0x01);
    CHECK(reply.header.route == routes::Ok);

    BufferWriter get_writer;
    get_writer.writeString("route_v");
    get_writer.writeString("t");
    get_writer.writeString("k");
    auto get_payload = std::move(get_writer).extract();
    reply = rawTransact(fd, KIPCHeader::forRoute(routes::Get, static_cast<uint32_t>(get_payload.size()), 43),
                        get_payload);
    REQUIRE(reply.ok);
    CHECK(reply.header.version == 0x02);
    CHECK(reply.header.route == routes::Ok);
    {
        BufferReader r(reply.payload);
        VorCell cell;
        REQUIRE(r.readCell(cell));
        CHECK(std::get<std::string>(cell) == "legacy");
    }

    // Unsupported route returns ERR_INVALID on the same connection and keeps framing.
    const RouteCode unsupported = encodeRoute(RouteDomain::Batch, RouteVerb::Read, RouteMode::Auto);
    reply = rawTransact(fd, KIPCHeader::forRoute(unsupported, 0, 70));
    REQUIRE(reply.ok);
    CHECK(reply.header.version == 0x02);
    CHECK(reply.header.route == routes::ErrInvalid);
    CHECK(reply.header.sequence_id == 70);

    reply = rawTransact(fd, KIPCHeader::forRoute(routes::Ping, 0, 71));
    REQUIRE(reply.ok);
    CHECK(reply.header.route == routes::Ok);
    CHECK(reply.header.sequence_id == 71);

    // Unknown legacy opcode is rejected with a v1 ERR_INVALID response.
    std::array<uint8_t, HEADER_SIZE> unknown{};
    std::memcpy(unknown.data(), MAGIC_KIPC.data(), 4);
    unknown[4] = PROTOCOL_VERSION_LEGACY;
    unknown[5] = 0x7E;
    uint32_t seq = 55;
    std::memcpy(unknown.data() + 12, &seq, sizeof(uint32_t));
    reply = rawTransact(fd, unknown, {});
    REQUIRE(reply.ok);
    CHECK(reply.header.version == 0x01);
    CHECK(reply.header.route == routes::ErrInvalid);
    CHECK(reply.header.sequence_id == 55);

    ::close(fd);
    env.daemon.stop();
}

KLIB_TEST("routing/dispatch_table_coverage") {
    RoutingEnv env("routing_dispatch");
    env.daemon = env.startDaemon();
    REQUIRE(env.daemon.pid > 0);

    VorClient client("dispatch", env.socket.string());
    REQUIRE(client.ping());
    RemoteTelemetry tm{};
    REQUIRE(client.telemetry(tm));

    // Table domain: Write / Read / List / Delete
    REQUIRE(client.createTable("t"));
    CHECK(client.hasTable("t"));
    auto tables = client.tables();
    CHECK(tables.size() == 1 && tables[0] == "t");

    // KV domain: Write / Read(Auto+Bool) / List / Stats / Scan(3 modes) / Delete
    REQUIRE(client.put("t", "a", std::string("one")));
    REQUIRE(client.put("t", "b", int64_t{2}));
    REQUIRE(client.put("t", "c", 3.5));
    VorCell cell;
    REQUIRE(client.get("t", "a", cell));
    CHECK(std::get<std::string>(cell) == "one");
    CHECK(client.contains("a", "t"));
    CHECK(!client.contains("missing", "t"));
    CHECK(client.keys("t").size() == 3);
    CHECK(client.size("t") == 3);
    CHECK(client.totalRecords() == 3);
    CHECK(client.scanPrefix("t", "a", 0).size() == 1);
    CHECK(client.scanRange("t", "a", "z", 0).size() == 3);
    CHECK(client.lastN("t", 2).size() == 2);
    CHECK(client.erase("t", "c"));

    // TTL domain: Delete / Int64
    CHECK(client.purgeBefore("t", 1) == 0);

    // Admin domain: Write / Delete
    REQUIRE(client.saveNow());
    REQUIRE(client.clear());
    CHECK(client.size("t") == 0);

    // Overlay domain: Write / Stats / Merge / Delete
    {
        VorClient base("dispatch_base", env.socket.string());
        REQUIRE(base.put("t", "base_key", std::string("base_val")));
        REQUIRE(base.saveNow());
    }
    // Base must not be an active vault in klibd when an overlay mounts over it.
    env.daemon.stop();
    env.daemon = env.startDaemon();
    REQUIRE(env.daemon.pid > 0);

    VorClient overlay("dispatch_view", env.socket.string());
    REQUIRE(overlay.mountOverlay("dispatch_view", "dispatch_view", "dispatch_base"));
    OverlayInfo info;
    REQUIRE(overlay.overlayInfo("dispatch_view", info));
    CHECK(info.mounted);
    REQUIRE(overlay.put("t", "view_key", std::string("view_val")));
    uint64_t merged = 0;
    REQUIRE(overlay.mergeOverlay("dispatch_view", "", &merged));
    CHECK(merged == 2);

    VorClient second_view("dispatch_view2", env.socket.string());
    REQUIRE(second_view.mountOverlay("dispatch_view2", "dispatch_view2", "dispatch_base"));
    CHECK(second_view.unmountOverlay("dispatch_view2"));

    env.daemon.stop();
}

KLIB_TEST("routing/bitmask_acl_write_enforcement") {
    RoutingEnv env("routing_acl");
    env.daemon = env.startDaemon();
    REQUIRE(env.daemon.pid > 0);

    {
        VorClient ro_client("acl_ro", env.socket.string());
        REQUIRE(ro_client.put("t", "k", std::string("seed")));
        REQUIRE(ro_client.saveNow());
        VorClient rw_client("acl_rw", env.socket.string());
        REQUIRE(rw_client.put("t", "k", std::string("seed")));
        REQUIRE(rw_client.saveNow());
    }
    env.daemon.stop();

    const std::string uid = std::to_string(::getuid());
    const auto acl_path = env.tmp("acl.txt");
    {
        std::ofstream acl(acl_path);
        REQUIRE(acl.is_open());
        acl << uid << " = acl_ro:ro, acl_rw:rw\n";
    }
    env.daemon = env.startDaemon({"--acl-file", acl_path.string()});
    REQUIRE(env.daemon.pid > 0);

    VorClient ro("acl_ro", env.socket.string());
    VorCell cell;
    REQUIRE(ro.get("t", "k", cell));
    CHECK(ro.contains("k", "t"));
    CHECK(ro.hasTable("t"));
    CHECK(ro.tables().size() == 1);
    CHECK(ro.keys("t").size() == 1);
    CHECK(ro.size("t") == 1);
    CHECK(ro.scanPrefix("t", "", 0).size() == 1);
    CHECK(ro.scanRange("t", "", "z", 0).size() == 1);
    CHECK(ro.lastN("t", 1).size() == 1);

    // Every mutating verb (Write, Delete, Merge) requires the write bit.
    CHECK(!ro.put("t", "new", std::string("denied")));
    CHECK(!ro.erase("t", "k"));
    CHECK(!ro.createTable("other"));
    CHECK(!ro.dropTable("t"));
    CHECK(!ro.clear());
    CHECK(!ro.saveNow());
    CHECK(ro.purgeBefore("t", 0) == 0); // ERR_ACCESS has no count payload.
    CHECK(!ro.mountOverlay("acl_ro", "acl_up", "acl_base"));
    CHECK(!ro.unmountOverlay("acl_ro"));
    CHECK(!ro.mergeOverlay("acl_ro", ""));

    VorClient rw("acl_rw", env.socket.string());
    CHECK(rw.put("t", "new", std::string("allowed")));
    CHECK(rw.erase("t", "new"));
    CHECK(rw.saveNow());

    env.daemon.stop();
}

#endif // !_WIN32
