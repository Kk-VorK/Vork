#include "runner.hpp"
#include "test_temp.hpp"

#include "vork/db/vordb.hpp"
#include "vork/db/wal.hpp"
#include "vork/fs/vault.hpp"

#include <filesystem>
#include <string>

using namespace vork;
using vork::tests::TempDir;

VORK_TEST("vault/atomic_save_and_permissions") {
    TempDir tmp("vault_atomic");
    const std::string path = tmp("state").string(); // No extension -> state.k

    VorDB db;
    REQUIRE(db.createTable("main"));
    REQUIRE(db.put("main", "key", std::string("secret")));
    REQUIRE(db.put("main", "num", int64_t{777}));

    REQUIRE(fs::KFileVault::saveDB(db, path));
    const auto path_k = std::filesystem::path(path + ".k");
    CHECK(std::filesystem::exists(path_k));
    CHECK(!std::filesystem::exists(path + ".k.tmp")); // atomic rename completed

#if !defined(_WIN32)
    const auto permissions = std::filesystem::status(path_k).permissions();
    CHECK(permissions == (std::filesystem::perms::owner_read |
                          std::filesystem::perms::owner_write)); // 0600
#endif

    VorDB loaded;
    REQUIRE(fs::KFileVault::loadDB(loaded, path));
    CHECK(loaded.tables().size() == 1);
    VorCell cell;
    REQUIRE(loaded.get("main", "key", cell));
    CHECK(std::get<std::string>(cell) == "secret");
    REQUIRE(loaded.get("main", "num", cell));
    CHECK(std::get<int64_t>(cell) == 777);

    // Atomic overwrite and load with explicit extension
    REQUIRE(db.erase("main", "key"));
    REQUIRE(db.put("main", "new_entry", 1.5));
    REQUIRE(fs::KFileVault::saveDB(db, path));
    VorDB reloaded;
    REQUIRE(fs::KFileVault::loadDB(reloaded, path_k.string()));
    CHECK(!reloaded.contains("key", "main"));
    REQUIRE(reloaded.get("main", "new_entry", cell));
    CHECK(std::get<double>(cell) == 1.5);

    VorDB empty;
    CHECK(!fs::KFileVault::loadDB(empty, tmp("missing").string()));
}

VORK_TEST("vault/persistence_after_wal_recovery") {
    TempDir tmp("vault_wal");
    const auto path_k = tmp("vault.k").string();
    const auto path_w = tmp("vault.w");

    VorDB base;
    REQUIRE(base.put("t", "initial", std::string("A")));
    REQUIRE(fs::KFileVault::saveDB(base, path_k));

    {
        db::WriteAheadLog wal(path_w, true);
        REQUIRE(wal.recordPut("t", "initial", std::string("B")));
        REQUIRE(wal.recordPut("t", "new_entry", int64_t{55}));
    }

    VorDB recovered;
    REQUIRE(fs::KFileVault::loadDB(recovered, path_k));
    CHECK(db::WriteAheadLog::replay(path_w, recovered) == 2);
    VorCell cell;
    REQUIRE(recovered.get("t", "initial", cell));
    CHECK(std::get<std::string>(cell) == "B");
    REQUIRE(recovered.get("t", "new_entry", cell));
    CHECK(std::get<int64_t>(cell) == 55);

    // Compaction: flush .k, truncate .w and reload without replaying operations
    REQUIRE(fs::KFileVault::saveDB(recovered, path_k));
    db::WriteAheadLog wal(path_w, true);
    REQUIRE(wal.truncate());

    VorDB final_db;
    REQUIRE(fs::KFileVault::loadDB(final_db, path_k));
    CHECK(db::WriteAheadLog::replay(path_w, final_db) == 0);
    CHECK(final_db.size("t") == 2);
}
