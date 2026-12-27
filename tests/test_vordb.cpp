#include "runner.hpp"

#include "klib/core/time.hpp"
#include "klib/db/index.hpp"
#include "klib/db/vordb.hpp"
#include "klib/math/space.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <thread>
#include <vector>

using namespace klib;

KLIB_TEST("vordb/multi_table_crud_and_types") {
    VorDB db;
    CHECK(db.createTable("alpha"));
    CHECK(db.createTable("beta"));
    CHECK(!db.createTable("alpha")); // already exists
    CHECK(db.hasTable("alpha"));
    CHECK(db.tables().size() == 2);

    REQUIRE(db.put("alpha", "integer", int64_t{-42}));
    REQUIRE(db.put("alpha", "real", 3.25));
    REQUIRE(db.put("alpha", "boolean", true));
    REQUIRE(db.put("alpha", "text", std::string("hello")));
    REQUIRE(db.put("alpha", "vector", R3{1.0, 2.0, 3.0}));
    REQUIRE(db.put("beta", "blob", std::vector<uint8_t>{0xDE, 0xAD, 0xBE, 0xEF}));

    // NaN rejected by Customs (VorTraits<double>::validate)
    CHECK(!db.put("alpha", "nan", std::numeric_limits<double>::quiet_NaN()));

    CHECK(db.size("alpha") == 5);
    CHECK(db.size("beta") == 1);
    CHECK(db.totalRecords() == 6);
    CHECK(db.contains("integer", "alpha"));
    CHECK(!db.contains("integer", "beta"));

    VorCell cell;
    REQUIRE(db.get("alpha", "integer", cell));
    CHECK(std::get<int64_t>(cell) == -42);
    REQUIRE(db.get("alpha", "real", cell));
    CHECK(std::get<double>(cell) == 3.25);
    REQUIRE(db.get("alpha", "boolean", cell));
    CHECK(std::get<bool>(cell));
    REQUIRE(db.get("alpha", "text", cell));
    CHECK(std::get<std::string>(cell) == "hello");
    REQUIRE(db.get("alpha", "vector", cell));
    CHECK(std::get<R3>(cell).z().approxEqual(3.0));
    REQUIRE(db.get("beta", "blob", cell));
    CHECK(std::get<std::vector<uint8_t>>(cell) == (std::vector<uint8_t>{0xDE, 0xAD, 0xBE, 0xEF}));

    // Overwrite and delete
    REQUIRE(db.put("alpha", "integer", int64_t{99}));
    REQUIRE(db.get("alpha", "integer", cell));
    CHECK(std::get<int64_t>(cell) == 99);
    CHECK(db.size("alpha") == 5);
    CHECK(db.erase("alpha", "integer"));
    CHECK(!db.contains("integer", "alpha"));
    CHECK(!db.erase("alpha", "integer"));
    CHECK(db.dropTable("beta"));
    CHECK(!db.hasTable("beta"));
    CHECK(db.totalRecords() == 4);

    db.clear();
    CHECK(db.totalRecords() == 0);
    CHECK(db.tables().empty());
}

KLIB_TEST("vordb/big_endian_order_ranges_and_chronology") {
    VorDB db;
    REQUIRE(db.createTable("series"));
    for (uint64_t id : {1ULL, 2ULL, 256ULL, 3ULL}) {
        REQUIRE(db.put("series", VorKey::composite("s:", id), static_cast<int64_t>(id)));
    }

    // Big-Endian composite keys: lexicographic order preserves numeric order
    const auto keys = db.keys("series");
    REQUIRE(keys.size() == 4);
    for (std::size_t i = 1; i < keys.size(); ++i) {
        CHECK(keys[i - 1] < keys[i]);
    }
    const auto prefix_rows = db.scanPrefix("series", "s:");
    CHECK(prefix_rows.size() == 4);
    CHECK(std::get<int64_t>(prefix_rows[2].value) == 3);
    CHECK(db.scanPrefix("series", "s:", 2).size() == 2);

    const auto range_rows = db.scanRange("series", VorKey::composite("s:", 2),
                                         VorKey::composite("s:", 256));
    CHECK(range_rows.size() == 2);
    CHECK(std::get<int64_t>(range_rows[0].value) == 2);
    CHECK(std::get<int64_t>(range_rows[1].value) == 3);

    const auto last_rows = db.lastN("series", 2);
    CHECK(last_rows.size() == 2);
    CHECK(std::get<int64_t>(last_rows[0].value) == 3);
    CHECK(std::get<int64_t>(last_rows[1].value) == 256);

    // Chronological purge: 1s future limit removes all current records
    const std::size_t purged = db.purgeBefore(
        "series", core::CoreClock::nowNs() + 1'000'000'000LL);
    CHECK(purged == 4);
    CHECK(db.totalRecords() == 0);
    CHECK(db.lastN("series", 5).empty());
}

KLIB_TEST("vordb/vordb002_packing_and_checksum") {
    VorDB db;
    REQUIRE(db.put("t1", "key", std::string("safe_value")));
    REQUIRE(db.put("t2", "number", int64_t{12345}));

    const auto raw = db.packDB();
    REQUIRE(raw.size() > 24);
    CHECK(std::memcmp(raw.data(), "VORDB002", 8) == 0);

    VorDB loaded;
    REQUIRE(loaded.unpackDB(raw));
    CHECK(loaded.tables().size() == 2);
    VorCell cell;
    REQUIRE(loaded.get("t1", "key", cell));
    CHECK(std::get<std::string>(cell) == "safe_value");
    REQUIRE(loaded.get("t2", "number", cell));
    CHECK(std::get<int64_t>(cell) == 12345);

    // Single-byte body corruption: FNV-1a checksum must reject the load
    auto corrupted = raw;
    corrupted[30] ^= 0x01;
    CHECK(!loaded.unpackDB(corrupted));
    CHECK(loaded.totalRecords() == 2); // previous state intact

    CHECK(!loaded.unpackDB({}));
    std::vector<uint8_t> invalid_magic(64, 0);
    std::memcpy(invalid_magic.data(), "NOPE0000", 8);
    CHECK(!loaded.unpackDB(invalid_magic));
}

KLIB_TEST("vordb/reader_writer_concurrency") {
    VorDB db;
    REQUIRE(db.createTable("conc"));

    std::atomic<bool> writers_active{true};
    std::vector<std::thread> threads;
    for (int w = 0; w < 4; ++w) {
        threads.emplace_back([&, w]() {
            for (int i = 0; i < 20; ++i) {
                const std::string key = "w" + std::to_string(w) + "_k" + std::to_string(i);
                CHECK(db.put("conc", key, static_cast<int64_t>(w * 1000 + i)));
            }
        });
    }
    for (int r = 0; r < 2; ++r) {
        threads.emplace_back([&]() {
            while (writers_active.load(std::memory_order_acquire)) {
                (void)db.size("conc");
                (void)db.contains("w0_k0", "conc");
                (void)db.scanPrefix("conc", "w", 5);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        });
    }
    for (std::size_t i = 0; i < 4; ++i) threads[i].join();
    writers_active.store(false, std::memory_order_release);
    for (std::size_t i = 4; i < threads.size(); ++i) threads[i].join();

    CHECK(db.size("conc") == 80);
    VorCell cell;
    REQUIRE(db.get("conc", "w3_k19", cell));
    CHECK(std::get<int64_t>(cell) == 3019);
}

KLIB_TEST("vordb/secondary_index") {
    VorDB db;
    db::VorIndex index;
    REQUIRE(db.createTable("idx"));
    REQUIRE(db.put("idx", "u1", std::string("active")));
    REQUIRE(db.put("idx", "u2", std::string("inactive")));
    REQUIRE(db.put("idx", "u3", std::string("active")));

    CHECK(index.rebuildFromPrefix(db, "idx", "state", "u") == 3);
    const auto active = index.lookup("idx", "state", std::string("active"));
    CHECK(active.size() == 2);
    CHECK(index.lookup("idx", "state", std::string("inactive")).size() == 1);

    index.unindexEntry("idx", "state", std::string("active"), "u1");
    CHECK(index.lookup("idx", "state", std::string("active")).size() == 1);
    index.removeKey("idx", "u3");
    CHECK(index.lookup("idx", "state", std::string("active")).empty());
    index.clearTable("idx");
    CHECK(index.lookup("idx", "state", std::string("inactive")).empty());
}
