#include "runner.hpp"
#include "test_temp.hpp"

#include "vork/db/vordb.hpp"
#include "vork/db/wal.hpp"
#include "vork/fs/inspector.hpp"
#include "vork/fs/vault.hpp"
#include "vork/ipc/protocol.hpp"

#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#ifndef _WIN32
#include "test_process.hpp"
#endif

#ifndef VORK_BIN_VORK_CLI
#define VORK_BIN_VORK_CLI "vork-cli"
#endif

using namespace vork;
using namespace vork::fs;
using vork::tests::TempDir;

namespace {

std::vector<uint8_t> readBytes(const std::filesystem::path& path) {
    std::vector<uint8_t> bytes;
    if (!platform::read_file(path, bytes)) return {};
    return bytes;
}

void writeBytes(const std::filesystem::path& path, const std::vector<uint8_t>& bytes) {
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
}

std::vector<uint8_t> buildV1WithOneRecord(std::string_view key, std::string_view value) {
    ipc::BufferWriter body;
    body.writeU32(1);
    body.writeString(key);
    body.writeU8(3); // string
    std::vector<uint8_t> raw_value(value.begin(), value.end());
    body.writeBytes(raw_value);
    auto plain = std::move(body).extract();

    const uint64_t seed = 0xC0FFEE123456789ULL;
    const uint64_t checksum = security::computeIntegrity(plain);
    std::vector<uint8_t> encrypted = plain;
    vault_format::applyCipher(encrypted, seed);

    std::vector<uint8_t> raw(vault_format::HEADER_SIZE + encrypted.size());
    std::memcpy(raw.data(), vault_format::MAGIC_V1.data(), 8);
    std::memcpy(raw.data() + 8, &seed, 8);
    std::memcpy(raw.data() + 16, &checksum, 8);
    std::memcpy(raw.data() + vault_format::HEADER_SIZE, encrypted.data(), encrypted.size());
    return raw;
}

} // namespace

VORK_TEST("inspector/vault_v2_summary_lookup_and_json") {
    TempDir tmp("inspect_v2");
    VorDB db;
    REQUIRE(db.createTable("main"));
    REQUIRE(db.createTable("other"));
    REQUIRE(db.put("main", "greeting", std::string("hello vork")));
    REQUIRE(db.put("main", "integer", int64_t{42}));
    REQUIRE(db.put("other", "flag", true));

    const std::string path = tmp("vault").string(); // -> vault.k
    REQUIRE(fs::KFileVault::saveDB(db, path));
    const auto vault_path = tmp("vault.k");

    const auto before_bytes = readBytes(vault_path);
    const auto before_time = std::filesystem::last_write_time(vault_path);
#if !defined(_WIN32)
    std::filesystem::permissions(vault_path, std::filesystem::perms::owner_read,
                                 std::filesystem::perm_options::replace);
#endif

    InspectionResult result;
    std::string error;
    REQUIRE(Inspector::inspectFile(vault_path, result, &error));
    CHECK(result.kind == InspectionKind::Vault);
    CHECK(result.ok());
    CHECK(Inspector::isHealthy(result));
    CHECK(result.vault.header_valid);
    CHECK(result.vault.checksum_valid);
    CHECK(result.vault.format == "VORDB002");
    CHECK(result.vault.size_bytes == before_bytes.size());
    CHECK(result.vault.total_records == 3);
    CHECK(result.vault.tables.size() == 2);

    const auto after_bytes = readBytes(vault_path);
    CHECK(after_bytes == before_bytes);
    CHECK(std::filesystem::last_write_time(vault_path) == before_time);

    for (const auto& table : result.vault.tables) {
        if (table.name == "main") {
            CHECK(table.parsed_records == 2);
            CHECK(table.counts_match);
            bool found_greeting = false;
            for (const auto& rec : table.records) {
                if (rec.key == "greeting") {
                    found_greeting = true;
                    CHECK(rec.type_id == 3);
                    CHECK(rec.value_valid);
                    CHECK(std::get<std::string>(rec.value) == "hello vork");
                }
            }
            CHECK(found_greeting);
        } else if (table.name == "other") {
            CHECK(table.parsed_records == 1);
        }
    }

    InspectOptions options;
    options.table = "main";
    options.key = "greeting";
    const std::string text = Inspector::renderText(result, options);
    CHECK(text.find("VORDB002") != std::string::npos);
    CHECK(text.find("greeting") != std::string::npos);
    CHECK(text.find("hello vork") != std::string::npos);
    CHECK(text.find("other") == std::string::npos);

    const std::string json = Inspector::renderJson(result, options);
    CHECK(json.find("\"kind\": \"vault\"") != std::string::npos);
    CHECK(json.find("\"ok\": true") != std::string::npos);
    CHECK(json.find("\"found\": true") != std::string::npos);
    CHECK(json.find("\"value\": \"hello vork\"") != std::string::npos);
    CHECK(json.find("\"name\": \"other\"") == std::string::npos);

    options.key = "missing";
    CHECK(Inspector::isHealthy(result));
    CHECK(Inspector::renderText(result, options).find("not found") != std::string::npos);
}

VORK_TEST("inspector/vault_v1_and_corruption") {
    const auto raw = buildV1WithOneRecord("k", "v1value");
    InspectedVault vault;
    REQUIRE(Inspector::inspectVault(raw, vault));
    CHECK(vault.ok);
    CHECK(vault.header_valid);
    CHECK(vault.checksum_valid);
    CHECK(vault.format == "VORDB001");
    REQUIRE(vault.tables.size() == 1);
    CHECK(vault.tables[0].name == "default");
    REQUIRE(vault.tables[0].records.size() == 1);
    CHECK(vault.tables[0].records[0].key == "k");
    CHECK(std::get<std::string>(vault.tables[0].records[0].value) == "v1value");

    auto bad = raw;
    bad.back() ^= 0xFF;
    CHECK(!Inspector::inspectVault(bad, vault));
    CHECK(vault.header_valid);
    CHECK(!vault.checksum_valid);
    CHECK(!vault.ok);

    bad = raw;
    bad[0] = 'X';
    CHECK(!Inspector::inspectVault(bad, vault));
    CHECK(!vault.header_valid);
    CHECK(!vault.ok);

    // Truncated schema but valid envelope checksum must fail structural parsing.
    std::vector<uint8_t> truncated_body{0x01, 0x00, 0x00, 0x00}; // count=1, no record
    const uint64_t seed = 7;
    const uint64_t checksum = security::computeIntegrity(truncated_body);
    vault_format::applyCipher(truncated_body, seed);
    std::vector<uint8_t> truncated_raw(vault_format::HEADER_SIZE + truncated_body.size());
    std::memcpy(truncated_raw.data(), vault_format::MAGIC_V2.data(), 8);
    std::memcpy(truncated_raw.data() + 8, &seed, 8);
    std::memcpy(truncated_raw.data() + 16, &checksum, 8);
    std::memcpy(truncated_raw.data() + vault_format::HEADER_SIZE,
                truncated_body.data(), truncated_body.size());
    CHECK(!Inspector::inspectVault(truncated_raw, vault));
    CHECK(vault.header_valid);
    CHECK(vault.checksum_valid);
    CHECK(!vault.ok);
}

VORK_TEST("inspector/wal_frames_truncation_and_empty") {
    TempDir tmp("inspect_wal");
    const auto path = tmp("vault.w");
    {
        db::WriteAheadLog wal(path, true);
        REQUIRE(wal.recordPut("t", "a", std::string("one")));
        REQUIRE(wal.recordErase("t", "a"));
        REQUIRE(wal.recordPut("t", "b", int64_t{42}));
        wal.close();
    }

    InspectionResult result;
    std::string error;
    REQUIRE(Inspector::inspectFile(path, result, &error));
    CHECK(result.kind == InspectionKind::Wal);
    CHECK(result.ok());
    CHECK(Inspector::isHealthy(result));
    CHECK(result.wal.header_valid);
    CHECK(result.wal.checksum_valid);
    CHECK(result.wal.format == "VORWAL01");
    CHECK(result.wal.valid_frames == 3);
    CHECK(result.wal.op_counts["PUT"] == 2);
    CHECK(result.wal.op_counts["ERASE"] == 1);
    CHECK(result.wal.trailing_status == "clean");
    CHECK(result.wal.tables.size() == 1);
    CHECK(result.wal.tables[0] == "t");

    InspectOptions options;
    options.table = "t";
    options.key = "b";
    CHECK(Inspector::renderJson(result, options).find("\"found\": true") != std::string::npos);
    CHECK(Inspector::renderText(result, options).find("42") != std::string::npos);

    // Header-only WAL (zero pending frames) is healthy.
    const auto empty_path = tmp("empty.w");
    {
        std::ofstream out(empty_path, std::ios::binary);
        out.write(db::MAGIC_WAL.data(), static_cast<std::streamsize>(db::MAGIC_WAL.size()));
    }
    InspectionResult empty_result;
    REQUIRE(Inspector::inspectFile(empty_path, empty_result));
    CHECK(empty_result.ok());
    CHECK(empty_result.wal.valid_frames == 0);
    CHECK(empty_result.wal.trailing_status == "clean");

    const auto bytes = readBytes(path);
    std::vector<uint8_t> truncated(bytes.begin(), bytes.end() - 5);
    InspectedWal wal;
    CHECK(!Inspector::inspectWal(truncated, wal));
    CHECK(wal.header_valid);
    CHECK(wal.truncated);
    CHECK(!wal.ok);
    CHECK(wal.trailing_bytes > 0);
    CHECK(wal.trailing_status == "truncated_frame");

    std::vector<uint8_t> corrupt = bytes;
    corrupt[12] ^= 0xFF; // inside first payload
    CHECK(!Inspector::inspectWal(corrupt, wal));
    CHECK(wal.header_valid);
    CHECK(wal.corrupt);
    CHECK(!wal.checksum_valid);
    CHECK(wal.trailing_status == "checksum_mismatch");
}

#if !defined(_WIN32)
VORK_TEST("inspector/cli_json_exit_codes_and_busybox") {
    TempDir tmp("inspect_cli");
    VorDB db;
    REQUIRE(db.createTable("main"));
    REQUIRE(db.createTable("other"));
    REQUIRE(db.put("main", "greeting", std::string("hello")));
    REQUIRE(db.put("other", "flag", true));
    const std::string base = tmp("vault").string();
    REQUIRE(fs::KFileVault::saveDB(db, base));
    const auto vault_path = tmp("vault.k");

    auto res = vork::tests::Process::run({VORK_BIN_VORK_CLI, "inspect", vault_path.string(), "--json"});
    CHECK(res.code == 0);
    CHECK(res.text.find("\"kind\": \"vault\"") != std::string::npos);
    CHECK(res.text.find("\"ok\": true") != std::string::npos);

    res = vork::tests::Process::run({VORK_BIN_VORK_CLI, "inspect", vault_path.string(),
                                     "--table", "main", "--key", "greeting", "--json"});
    CHECK(res.code == 0);
    CHECK(res.text.find("\"found\": true") != std::string::npos);
    CHECK(res.text.find("\"name\": \"other\"") == std::string::npos);

    // Header-only WAL: 0 pending frames still exits 0 for health checks.
    const auto empty_wal = tmp("empty.w");
    {
        std::ofstream out(empty_wal, std::ios::binary);
        out.write(db::MAGIC_WAL.data(), static_cast<std::streamsize>(db::MAGIC_WAL.size()));
    }
    res = vork::tests::Process::run({VORK_BIN_VORK_CLI, "inspect", empty_wal.string(), "--json"});
    CHECK(res.code == 0);
    CHECK(res.text.find("\"valid_frames\": 0") != std::string::npos);

    // Truncated WAL exits 1.
    const auto full_wal = tmp("full.w");
    {
        db::WriteAheadLog wal(full_wal, true);
        REQUIRE(wal.recordPut("t", "k", int64_t{1}));
        wal.close();
    }
    const auto wal_bytes = readBytes(full_wal);
    std::vector<uint8_t> truncated(wal_bytes.begin(), wal_bytes.end() - 3);
    const auto truncated_wal = tmp("truncated.w");
    writeBytes(truncated_wal, truncated);
    res = vork::tests::Process::run({VORK_BIN_VORK_CLI, "inspect", truncated_wal.string()});
    CHECK(res.code == 1);

    // Corrupt vault checksum exits 1.
    const auto bad_vault = tmp("bad.k");
    auto bad_bytes = readBytes(vault_path);
    bad_bytes.back() ^= 0xFF;
    writeBytes(bad_vault, bad_bytes);
    res = vork::tests::Process::run({VORK_BIN_VORK_CLI, "inspect", bad_vault.string()});
    CHECK(res.code == 1);

    const auto garbage = tmp("garbage.k");
    writeBytes(garbage, std::vector<uint8_t>{1, 2, 3, 4});
    res = vork::tests::Process::run({VORK_BIN_VORK_CLI, "inspect", garbage.string()});
    CHECK(res.code == 1);

    const auto symlink = tmp("k-inspect");
    std::filesystem::create_symlink(std::filesystem::path(VORK_BIN_VORK_CLI), symlink);
    res = vork::tests::Process::run({symlink.string(), vault_path.string(), "--json"});
    CHECK(res.code == 0);
    CHECK(res.text.find("\"kind\": \"vault\"") != std::string::npos);
}
#endif

VORK_TEST("inspector/vordb003_tombstones_and_overlay_wal_ops") {
    VorDB db;
    REQUIRE(db.put("t", "visible", std::string("ok")));
    REQUIRE(db.put("t", "deleted", int64_t{7}));
    REQUIRE(db.markKeyTombstone("t", "deleted"));
    REQUIRE(db.markTableDeleted("dropped"));
    CHECK(db.hasOverlayMetadata());

    const auto raw = db.packDB();
    REQUIRE(raw.size() > 8);
    CHECK(std::memcmp(raw.data(), vault_format::MAGIC_V3.data(), 8) == 0);

    InspectedVault vault;
    REQUIRE(Inspector::inspectVault(raw, vault));
    CHECK(vault.ok);
    CHECK(vault.format == "VORDB003");
    bool found_t = false, found_dropped = false;
    for (const auto& table : vault.tables) {
        if (table.name == "t") {
            found_t = true;
            CHECK(table.mode == 0);
            CHECK(table.parsed_records == 1);
            CHECK(table.tombstone_count == 1);
            REQUIRE(table.tombstones.size() == 1);
            CHECK(table.tombstones[0] == "deleted");
        } else if (table.name == "dropped") {
            found_dropped = true;
            CHECK(table.mode == static_cast<uint8_t>(VorDB::TableMode::Deleted));
        }
    }
    CHECK(found_t);
    CHECK(found_dropped);
    CHECK(Inspector::renderText({InspectionKind::Vault, {}, 0, vault, {}, {}})
              .find("tombstone") != std::string::npos);

    VorDB restored;
    REQUIRE(restored.unpackDB(raw));
    CHECK(restored.contains("visible", "t"));
    CHECK(!restored.contains("deleted", "t"));
    CHECK(!restored.hasTable("dropped"));
    CHECK(restored.isTableDeleted("dropped"));

    TempDir tmp("inspect_overlay_wal");
    const auto wal_path = tmp("overlay.w");
    {
        db::WriteAheadLog wal(wal_path, true);
        REQUIRE(wal.recordTombstoneKey("t", "deleted"));
        REQUIRE(wal.recordTombstoneTable("dropped"));
        REQUIRE(wal.recordCreateTable("dropped"));
        const std::vector<std::string> tables{"t"};
        REQUIRE(wal.recordClearOverlay(tables));
        wal.close();
    }
    InspectionResult result;
    REQUIRE(Inspector::inspectFile(wal_path, result));
    CHECK(result.ok());
    CHECK(result.wal.op_counts["TOMBSTONE_KEY"] == 1);
    CHECK(result.wal.op_counts["TOMBSTONE_TABLE"] == 1);
    CHECK(result.wal.op_counts["CREATE_TABLE"] == 1);
    CHECK(result.wal.op_counts["CLEAR_OVERLAY"] == 1);
    CHECK(result.wal.valid_frames == 4);
}
