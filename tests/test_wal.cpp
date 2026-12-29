#include "runner.hpp"
#include "test_temp.hpp"

#include "vork/db/vordb.hpp"
#include "vork/db/wal.hpp"
#include "vork/ipc/protocol.hpp"

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace vork;
using vork::tests::TempDir;

namespace {

// [uint32_t len][payload...][uint64_t fnv1a_64(payload)]
std::vector<uint8_t> buildFrame(const std::vector<uint8_t>& payload) {
    std::vector<uint8_t> frame;
    const uint32_t len = static_cast<uint32_t>(payload.size());
    const uint64_t hash = security::computeIntegrity(payload);
    frame.resize(sizeof(uint32_t) + payload.size() + sizeof(uint64_t));
    std::memcpy(frame.data(), &len, sizeof(uint32_t));
    if (!payload.empty()) {
        std::memcpy(frame.data() + sizeof(uint32_t), payload.data(), payload.size());
    }
    std::memcpy(frame.data() + sizeof(uint32_t) + payload.size(), &hash, sizeof(uint64_t));
    return frame;
}

void appendBytes(const std::filesystem::path& path, const std::vector<uint8_t>& bytes) {
    std::ofstream output(path, std::ios::binary | std::ios::app);
    output.write(reinterpret_cast<const char*>(bytes.data()),
                 static_cast<std::streamsize>(bytes.size()));
}

} // namespace

VORK_TEST("wal/record_and_replay") {
    TempDir tmp("wal_basic");
    const auto path = tmp("vault.w");

    db::WriteAheadLog wal(path, true);
    REQUIRE(wal.recordPut("t", "a", int64_t{7}));
    REQUIRE(wal.recordPut("t", "b", std::string("two")));
    REQUIRE(wal.recordErase("t", "a"));
    CHECK(wal.pendingEntries() == 3);

    VorDB db;
    CHECK(db::WriteAheadLog::replay(path, db) == 3);
    CHECK(db.size("t") == 1);
    CHECK(!db.contains("a", "t"));
    VorCell cell;
    REQUIRE(db.get("t", "b", cell));
    CHECK(std::get<std::string>(cell) == "two");

    wal.close();
    REQUIRE(wal.truncate());
    CHECK(wal.pendingEntries() == 0);
    CHECK(std::filesystem::file_size(path) == 8); // Only the VORWAL01 header

    VorDB empty_db;
    CHECK(db::WriteAheadLog::replay(path, empty_db) == 0);
    CHECK(empty_db.totalRecords() == 0);
}

VORK_TEST("wal/truncation_and_checksum_recovery") {
    TempDir tmp("wal_truncated");
    const auto path = tmp("vault.w");

    ipc::BufferWriter good_payload;
    good_payload.writeU8(static_cast<uint8_t>(db::WalOp::PUT));
    good_payload.writeString("t");
    good_payload.writeString("good");
    good_payload.writeCell(int64_t{10});
    const auto good = std::move(good_payload).extract();

    // Header + intact record + last record truncated mid-payload
    const std::vector<uint8_t> magic{'V', 'O', 'R', 'W', 'A', 'L', '0', '1'};
    appendBytes(path, magic);
    appendBytes(path, buildFrame(good));
    const uint32_t incomplete_len = 64;
    std::vector<uint8_t> truncated(sizeof(uint32_t), 0);
    std::memcpy(truncated.data(), &incomplete_len, sizeof(uint32_t));
    truncated.insert(truncated.end(), good.begin(), good.begin() + 6);
    appendBytes(path, truncated);

    VorDB db;
    CHECK(db::WriteAheadLog::replay(path, db) == 1);
    VorCell cell;
    REQUIRE(db.get("t", "good", cell));
    CHECK(std::get<int64_t>(cell) == 10);

    // If the last record is complete but its FNV-1a does not match, it is discarded
    ipc::BufferWriter bad_payload;
    bad_payload.writeU8(static_cast<uint8_t>(db::WalOp::PUT));
    bad_payload.writeString("t");
    bad_payload.writeString("corrupt");
    bad_payload.writeCell(int64_t{99});
    auto bad_frame = buildFrame(std::move(bad_payload).extract());
    bad_frame.back() ^= 0xFF;
    appendBytes(path, bad_frame);

    VorDB db2;
    CHECK(db::WriteAheadLog::replay(path, db2) == 1); // Stops before the corrupt frame
    CHECK(!db2.contains("corrupt", "t"));
    REQUIRE(db2.get("t", "good", cell));
    CHECK(std::get<int64_t>(cell) == 10);
}

VORK_TEST("wal/drop_table_and_clear") {
    TempDir tmp("wal_ops");
    const auto path = tmp("vault.w");
    {
        db::WriteAheadLog wal(path, true);
        REQUIRE(wal.recordPut("x", "k", int64_t{1}));
        REQUIRE(wal.recordDropTable("x"));
        REQUIRE(wal.recordPut("x", "k2", int64_t{2}));
        REQUIRE(wal.recordClear());
    }
    VorDB db;
    CHECK(db::WriteAheadLog::replay(path, db) == 4);
    CHECK(db.totalRecords() == 0);
    CHECK(db.tables().empty());
}

VORK_TEST("wal/overlay_tombstone_ops_and_clear_overlay") {
    TempDir tmp("wal_overlay");
    const auto path = tmp("overlay.w");
    {
        db::WriteAheadLog wal(path, true);
        REQUIRE(wal.recordPut("t", "a", int64_t{1}));
        REQUIRE(wal.recordPut("t", "b", int64_t{2}));
        REQUIRE(wal.recordTombstoneKey("t", "a"));
        REQUIRE(wal.recordTombstoneTable("gone"));
        REQUIRE(wal.recordCreateTable("fresh"));
        REQUIRE(wal.recordPut("fresh", "c", int64_t{3}));
        wal.close();
    }

    VorDB db;
    CHECK(db::WriteAheadLog::replay(path, db) == 6);
    CHECK(db.hasTable("t"));
    CHECK(db.contains("b", "t"));
    CHECK(!db.contains("a", "t"));
    CHECK(db.contains("c", "fresh"));
    CHECK(!db.hasTable("gone"));
    VorDB::TableMode mode{};
    CHECK(db.hasTableEntry("fresh", mode));
    CHECK(mode == VorDB::TableMode::Merged);

    const auto clear_path = tmp("overlay_clear.w");
    {
        db::WriteAheadLog wal(clear_path, true);
        const std::vector<std::string> base_tables{"t", "gone"};
        REQUIRE(wal.recordClearOverlay(base_tables));
        wal.close();
    }
    VorDB cleared;
    CHECK(db::WriteAheadLog::replay(clear_path, cleared) == 1);
    CHECK(!cleared.hasTable("t"));
    CHECK(!cleared.hasTable("gone"));
    CHECK(cleared.isTableDeleted("t"));
    CHECK(cleared.isTableDeleted("gone"));
    CHECK(cleared.totalRecords() == 0);
}
