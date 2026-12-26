#include "runner.hpp"
#include "test_temp.hpp"

#include "klib/db/vordb.hpp"
#include "klib/db/wal.hpp"
#include "klib/fs/vault.hpp"

#include <filesystem>
#include <string>

using namespace klib;
using klib::tests::TempDir;

KLIB_TEST("vault/guardado_atomico_y_permisos") {
    TempDir tmp("vault_atomico");
    const std::string ruta = tmp("estado").string(); //Sin extensión -> estado.k

    VorDB db;
    REQUIRE(db.createTable("principal"));
    REQUIRE(db.put("principal", "clave", std::string("secreto")));
    REQUIRE(db.put("principal", "num", int64_t{777}));

    REQUIRE(fs::KFileVault::guardarDB(db, ruta));
    const auto ruta_k = std::filesystem::path(ruta + ".k");
    CHECK(std::filesystem::exists(ruta_k));
    CHECK(!std::filesystem::exists(ruta + ".k.tmp")); // rename atómico completado

    const auto permisos = std::filesystem::status(ruta_k).permissions();
    CHECK(permisos == (std::filesystem::perms::owner_read |
                       std::filesystem::perms::owner_write)); //0600

    VorDB cargada;
    REQUIRE(fs::KFileVault::cargarDB(cargada, ruta));
    CHECK(cargada.tables().size() == 1);
    VorCelda celda;
    REQUIRE(cargada.get("principal", "clave", celda));
    CHECK(std::get<std::string>(celda) == "secreto");
    REQUIRE(cargada.get("principal", "num", celda));
    CHECK(std::get<int64_t>(celda) == 777);

    // Sobrescritura atómica y carga con extensión explícita
    REQUIRE(db.erase("principal", "clave"));
    REQUIRE(db.put("principal", "nueva", 1.5));
    REQUIRE(fs::KFileVault::guardarDB(db, ruta));
    VorDB recargada;
    REQUIRE(fs::KFileVault::cargarDB(recargada, ruta_k.string()));
    CHECK(!recargada.contains("clave", "principal"));
    REQUIRE(recargada.get("principal", "nueva", celda));
    CHECK(std::get<double>(celda) == 1.5);

    VorDB vacia;
    CHECK(!fs::KFileVault::cargarDB(vacia, tmp("inexistente").string()));
}

KLIB_TEST("vault/persistencia_tras_recuperacion_wal") {
    TempDir tmp("vault_wal");
    const auto ruta_k = tmp("boveda.k").string();
    const auto ruta_w = tmp("boveda.w");

    VorDB base;
    REQUIRE(base.put("t", "inicial", std::string("A")));
    REQUIRE(fs::KFileVault::guardarDB(base, ruta_k));

    {
        db::WriteAheadLog wal(ruta_w, true);
        REQUIRE(wal.registrarPut("t", "inicial", std::string("B")));
        REQUIRE(wal.registrarPut("t", "nueva", int64_t{55}));
    }

    VorDB recuperada;
    REQUIRE(fs::KFileVault::cargarDB(recuperada, ruta_k));
    CHECK(db::WriteAheadLog::reproducir(ruta_w, recuperada) == 2);
    VorCelda celda;
    REQUIRE(recuperada.get("t", "inicial", celda));
    CHECK(std::get<std::string>(celda) == "B");
    REQUIRE(recuperada.get("t", "nueva", celda));
    CHECK(std::get<int64_t>(celda) == 55);

    // Compactación: volcar .k, truncar .w y recargar sin reaplicar operaciones
    REQUIRE(fs::KFileVault::guardarDB(recuperada, ruta_k));
    db::WriteAheadLog wal(ruta_w, true);
    REQUIRE(wal.truncar());

    VorDB final_db;
    REQUIRE(fs::KFileVault::cargarDB(final_db, ruta_k));
    CHECK(db::WriteAheadLog::reproducir(ruta_w, final_db) == 0);
    CHECK(final_db.size("t") == 2);
}
