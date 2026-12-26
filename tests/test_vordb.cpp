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

KLIB_TEST("vordb/crud_multitabla_y_tipos") {
    VorDB db;
    CHECK(db.createTable("alpha"));
    CHECK(db.createTable("beta"));
    CHECK(!db.createTable("alpha")); // ya existe
    CHECK(db.hasTable("alpha"));
    CHECK(db.tables().size() == 2);

    REQUIRE(db.put("alpha", "entero", int64_t{-42}));
    REQUIRE(db.put("alpha", "real", 3.25));
    REQUIRE(db.put("alpha", "booleano", true));
    REQUIRE(db.put("alpha", "texto", std::string("hola")));
    REQUIRE(db.put("alpha", "vector", R3{1.0, 2.0, 3.0}));
    REQUIRE(db.put("beta", "blob", std::vector<uint8_t>{0xDE, 0xAD, 0xBE, 0xEF}));

    // NaN rechazado por la Aduana (VortexTraits<double>::validar)
    CHECK(!db.put("alpha", "nan", std::numeric_limits<double>::quiet_NaN()));

    CHECK(db.size("alpha") == 5);
    CHECK(db.size("beta") == 1);
    CHECK(db.totalRecords() == 6);
    CHECK(db.contains("entero", "alpha"));
    CHECK(!db.contains("entero", "beta"));

    VorCelda celda;
    REQUIRE(db.get("alpha", "entero", celda));
    CHECK(std::get<int64_t>(celda) == -42);
    REQUIRE(db.get("alpha", "real", celda));
    CHECK(std::get<double>(celda) == 3.25);
    REQUIRE(db.get("alpha", "booleano", celda));
    CHECK(std::get<bool>(celda));
    REQUIRE(db.get("alpha", "texto", celda));
    CHECK(std::get<std::string>(celda) == "hola");
    REQUIRE(db.get("alpha", "vector", celda));
    CHECK(std::get<R3>(celda).z().approxEqual(3.0));
    REQUIRE(db.get("beta", "blob", celda));
    CHECK(std::get<std::vector<uint8_t>>(celda) == (std::vector<uint8_t>{0xDE, 0xAD, 0xBE, 0xEF}));

    // Sobrescritura y borrado
    REQUIRE(db.put("alpha", "entero", int64_t{99}));
    REQUIRE(db.get("alpha", "entero", celda));
    CHECK(std::get<int64_t>(celda) == 99);
    CHECK(db.size("alpha") == 5);
    CHECK(db.erase("alpha", "entero"));
    CHECK(!db.contains("entero", "alpha"));
    CHECK(!db.erase("alpha", "entero"));
    CHECK(db.dropTable("beta"));
    CHECK(!db.hasTable("beta"));
    CHECK(db.totalRecords() == 4);

    db.clear();
    CHECK(db.totalRecords() == 0);
    CHECK(db.tables().empty());
}

KLIB_TEST("vordb/orden_big_endian_rangos_y_cronologia") {
    VorDB db;
    REQUIRE(db.createTable("series"));
    for (uint64_t id : {1ULL, 2ULL, 256ULL, 3ULL}) {
        REQUIRE(db.put("series", ClaveVortice::compuesta("s:", id), static_cast<int64_t>(id)));
    }

    // Claves compuestas Big-Endian: el orden lexicográfico preserva el numérico
    const auto claves = db.keys("series");
    REQUIRE(claves.size() == 4);
    for (std::size_t i = 1; i < claves.size(); ++i) {
        CHECK(claves[i - 1] < claves[i]);
    }
    const auto prefijo = db.scanPrefix("series", "s:");
    CHECK(prefijo.size() == 4);
    CHECK(std::get<int64_t>(prefijo[2].valor) == 3);
    CHECK(db.scanPrefix("series", "s:", 2).size() == 2);

    const auto rango = db.scanRange("series", ClaveVortice::compuesta("s:", 2),
                                    ClaveVortice::compuesta("s:", 256));
    CHECK(rango.size() == 2);
    CHECK(std::get<int64_t>(rango[0].valor) == 2);
    CHECK(std::get<int64_t>(rango[1].valor) == 3);

    const auto ultimos = db.ultimosN("series", 2);
    CHECK(ultimos.size() == 2);
    CHECK(std::get<int64_t>(ultimos[0].valor) == 3);
    CHECK(std::get<int64_t>(ultimos[1].valor) == 256);

    // Purga cronológica: límite 1s en el futuro elimina todos los registros actuales
    const std::size_t purgados = db.purgarAnterioresA(
        "series", core::RelojCore::ahoraNs() + 1'000'000'000LL);
    CHECK(purgados == 4);
    CHECK(db.totalRecords() == 0);
    CHECK(db.ultimosN("series", 5).empty());
}

KLIB_TEST("vordb/empaquetado_vordb002_y_checksum") {
    VorDB db;
    REQUIRE(db.put("t1", "clave", std::string("valor_seguro")));
    REQUIRE(db.put("t2", "numero", int64_t{12345}));

    const auto raw = db.empaquetarDB();
    REQUIRE(raw.size() > 24);
    CHECK(std::memcmp(raw.data(), "VORDB002", 8) == 0);

    VorDB cargada;
    REQUIRE(cargada.desempaquetarDB(raw));
    CHECK(cargada.tables().size() == 2);
    VorCelda celda;
    REQUIRE(cargada.get("t1", "clave", celda));
    CHECK(std::get<std::string>(celda) == "valor_seguro");
    REQUIRE(cargada.get("t2", "numero", celda));
    CHECK(std::get<int64_t>(celda) == 12345);

    // Corrupción de un byte del cuerpo: checksum FNV-1a debe rechazar la carga
    auto corrupto = raw;
    corrupto[30] ^= 0x01;
    CHECK(!cargada.desempaquetarDB(corrupto));
    CHECK(cargada.totalRecords() == 2); // estado previo intacto

    CHECK(!cargada.desempaquetarDB({}));
    std::vector<uint8_t> magic_invalido(64, 0);
    std::memcpy(magic_invalido.data(), "NOPE0000", 8);
    CHECK(!cargada.desempaquetarDB(magic_invalido));
}

KLIB_TEST("vordb/concurrencia_lector_escritor") {
    VorDB db;
    REQUIRE(db.createTable("conc"));

    std::atomic<bool> escritores_activos{true};
    std::vector<std::thread> hilos;
    for (int w = 0; w < 4; ++w) {
        hilos.emplace_back([&, w]() {
            for (int i = 0; i < 20; ++i) {
                const std::string clave = "w" + std::to_string(w) + "_k" + std::to_string(i);
                CHECK(db.put("conc", clave, static_cast<int64_t>(w * 1000 + i)));
            }
        });
    }
    for (int r = 0; r < 2; ++r) {
        hilos.emplace_back([&]() {
            while (escritores_activos.load(std::memory_order_acquire)) {
                (void)db.size("conc");
                (void)db.contains("w0_k0", "conc");
                (void)db.scanPrefix("conc", "w", 5);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        });
    }
    for (std::size_t i = 0; i < 4; ++i) hilos[i].join();
    escritores_activos.store(false, std::memory_order_release);
    for (std::size_t i = 4; i < hilos.size(); ++i) hilos[i].join();

    CHECK(db.size("conc") == 80);
    VorCelda celda;
    REQUIRE(db.get("conc", "w3_k19", celda));
    CHECK(std::get<int64_t>(celda) == 3019);
}

KLIB_TEST("vordb/indice_secundario") {
    VorDB db;
    db::VorIndex indice;
    REQUIRE(db.createTable("idx"));
    REQUIRE(db.put("idx", "u1", std::string("activo")));
    REQUIRE(db.put("idx", "u2", std::string("inactivo")));
    REQUIRE(db.put("idx", "u3", std::string("activo")));

    CHECK(indice.reconstruirDesdePrefijo(db, "idx", "estado", "u") == 3);
    const auto activos = indice.buscar("idx", "estado", std::string("activo"));
    CHECK(activos.size() == 2);
    CHECK(indice.buscar("idx", "estado", std::string("inactivo")).size() == 1);

    indice.desindexar("idx", "estado", std::string("activo"), "u1");
    CHECK(indice.buscar("idx", "estado", std::string("activo")).size() == 1);
    indice.eliminarClave("idx", "u3");
    CHECK(indice.buscar("idx", "estado", std::string("activo")).empty());
    indice.limpiarTabla("idx");
    CHECK(indice.buscar("idx", "estado", std::string("inactivo")).empty());
}
