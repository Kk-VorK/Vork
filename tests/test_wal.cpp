#include "runner.hpp"
#include "test_temp.hpp"

#include "klib/db/vordb.hpp"
#include "klib/db/wal.hpp"
#include "klib/ipc/protocol.hpp"

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace klib;
using klib::tests::TempDir;

namespace {

// [uint32_t len][payload...][uint64_t fnv1a_64(payload)]
std::vector<uint8_t> construirMarco(const std::vector<uint8_t>& payload) {
    std::vector<uint8_t> marco;
    const uint32_t len = static_cast<uint32_t>(payload.size());
    const uint64_t hash = seguridad::calcularIntegridad(payload);
    marco.resize(sizeof(uint32_t) + payload.size() + sizeof(uint64_t));
    std::memcpy(marco.data(), &len, sizeof(uint32_t));
    if (!payload.empty()) {
        std::memcpy(marco.data() + sizeof(uint32_t), payload.data(), payload.size());
    }
    std::memcpy(marco.data() + sizeof(uint32_t) + payload.size(), &hash, sizeof(uint64_t));
    return marco;
}

void anadirBytes(const std::filesystem::path& ruta, const std::vector<uint8_t>& bytes) {
    std::ofstream salida(ruta, std::ios::binary | std::ios::app);
    salida.write(reinterpret_cast<const char*>(bytes.data()),
                 static_cast<std::streamsize>(bytes.size()));
}

} // namespace

KLIB_TEST("wal/registro_y_reproduccion") {
    TempDir tmp("wal_basico");
    const auto ruta = tmp("vault.w");

    db::WriteAheadLog wal(ruta, true);
    REQUIRE(wal.registrarPut("t", "a", int64_t{7}));
    REQUIRE(wal.registrarPut("t", "b", std::string("dos")));
    REQUIRE(wal.registrarErase("t", "a"));
    CHECK(wal.entradasPendientes() == 3);

    VorDB db;
    CHECK(db::WriteAheadLog::reproducir(ruta, db) == 3);
    CHECK(db.size("t") == 1);
    CHECK(!db.contains("a", "t"));
    VorCelda celda;
    REQUIRE(db.get("t", "b", celda));
    CHECK(std::get<std::string>(celda) == "dos");

    wal.cerrar();
    REQUIRE(wal.truncar());
    CHECK(wal.entradasPendientes() == 0);
    CHECK(std::filesystem::file_size(ruta) == 8); // Solo la cabecera VORWAL01

    VorDB db_vacia;
    CHECK(db::WriteAheadLog::reproducir(ruta, db_vacia) == 0);
    CHECK(db_vacia.totalRecords() == 0);
}

KLIB_TEST("wal/recuperacion_ante_truncado_y_checksum") {
    TempDir tmp("wal_truncado");
    const auto ruta = tmp("vault.w");

    ipc::BufferWriter payload_bueno;
    payload_bueno.writeU8(static_cast<uint8_t>(db::WalOp::PUT));
    payload_bueno.writeString("t");
    payload_bueno.writeString("bueno");
    payload_bueno.writeCelda(int64_t{10});
    const auto bueno = std::move(payload_bueno).extraer();

    // Cabecera + registro íntegro + último registro truncado a mitad de payload
    const std::vector<uint8_t> magic{'V', 'O', 'R', 'W', 'A', 'L', '0', '1'};
    anadirBytes(ruta, magic);
    anadirBytes(ruta, construirMarco(bueno));
    const uint32_t len_incompleto = 64;
    std::vector<uint8_t> truncado(sizeof(uint32_t), 0);
    std::memcpy(truncado.data(), &len_incompleto, sizeof(uint32_t));
    truncado.insert(truncado.end(), bueno.begin(), bueno.begin() + 6);
    anadirBytes(ruta, truncado);

    VorDB db;
    CHECK(db::WriteAheadLog::reproducir(ruta, db) == 1);
    VorCelda celda;
    REQUIRE(db.get("t", "bueno", celda));
    CHECK(std::get<int64_t>(celda) == 10);

    // Si el último registro está completo pero su FNV-1a no coincide, se descarta
    ipc::BufferWriter payload_malo;
    payload_malo.writeU8(static_cast<uint8_t>(db::WalOp::PUT));
    payload_malo.writeString("t");
    payload_malo.writeString("corrupto");
    payload_malo.writeCelda(int64_t{99});
    auto marco_malo = construirMarco(std::move(payload_malo).extraer());
    marco_malo.back() ^= 0xFF;
    anadirBytes(ruta, marco_malo);

    VorDB db2;
    CHECK(db::WriteAheadLog::reproducir(ruta, db2) == 1); // Se detiene antes del marco corrupto
    CHECK(!db2.contains("corrupto", "t"));
    REQUIRE(db2.get("t", "bueno", celda));
    CHECK(std::get<int64_t>(celda) == 10);
}

KLIB_TEST("wal/drop_table_y_clear") {
    TempDir tmp("wal_ops");
    const auto ruta = tmp("vault.w");
    {
        db::WriteAheadLog wal(ruta, true);
        REQUIRE(wal.registrarPut("x", "k", int64_t{1}));
        REQUIRE(wal.registrarDropTable("x"));
        REQUIRE(wal.registrarPut("x", "k2", int64_t{2}));
        REQUIRE(wal.registrarClear());
    }
    VorDB db;
    CHECK(db::WriteAheadLog::reproducir(ruta, db) == 4);
    CHECK(db.totalRecords() == 0);
    CHECK(db.tables().empty());
}
