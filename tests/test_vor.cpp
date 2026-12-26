#include "runner.hpp"

#include "klib/core/memguard.hpp"
#include "klib/core/vor.hpp"
#include "klib/math/space.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

using namespace klib;

KLIB_TEST("vor/sellado_roundtrip_y_telemetria") {
    const std::vector<uint8_t> original{1, 2, 3, 4, 5};
    VorticeDato<std::vector<uint8_t>> vortice;

    CHECK(vortice.nodoActual() == NodoBipiramide::Constructor);
    CHECK(!vortice.esValido());
    CHECK(vortice.bytesEnRAM() == 0);

    REQUIRE(vortice.setter(original));
    CHECK(vortice.esValido());
    CHECK(vortice.nodoActual() == NodoBipiramide::Aduana);
    CHECK(vortice.bytesEnRAM() == original.size());

    std::vector<uint8_t> salida;
    REQUIRE(vortice.getter(salida));
    CHECK(salida == original);
    CHECK(vortice.nodoActual() == NodoBipiramide::Getter);
    CHECK(vortice.exportarBinario() == original);

    const auto& tel = vortice.telemetriaTablero();
    CHECK(tel[4] >= 1); // Celda central (1,1): Núcleo
    CHECK(tel[static_cast<std::size_t>(PuertoEntrada::Digitor)] >= 1);
    CHECK(tel[static_cast<std::size_t>(PuertoSalida::Visor)] >= 1);
    CHECK(tel[static_cast<std::size_t>(PuertoSalida::PythonOut)] >= 1);
}

KLIB_TEST("vor/integridad_fnv1a") {
    const std::vector<uint8_t> vacio{};
    const std::vector<uint8_t> a{'a'};
    const std::vector<uint8_t> foobar{'f', 'o', 'o', 'b', 'a', 'r'};
    const std::vector<uint8_t> cinco{1, 2, 3, 4, 5};

    // Vectores conocidos de FNV-1a de 64 bits
    CHECK(seguridad::calcularIntegridad(vacio) == 0xcbf29ce484222325ULL);
    CHECK(seguridad::calcularIntegridad(a) == 0xaf63dc4c8601ec8cULL);
    CHECK(seguridad::calcularIntegridad(foobar) == 0x85944171f73967e8ULL);
    CHECK(seguridad::calcularIntegridad(cinco) == 0xf66dcbf4f6b7d88ULL);

    auto mutado = foobar;
    mutado[0] = 'X';
    CHECK(seguridad::calcularIntegridad(mutado) != seguridad::calcularIntegridad(foobar));

    // La integridad del payload se preserva al pasar por Aduana -> Getter
    VorticeDato<std::vector<uint8_t>> vortice(cinco);
    REQUIRE(vortice.esValido());
    std::vector<uint8_t> salida;
    REQUIRE(vortice.getter(salida));
    CHECK(seguridad::calcularIntegridad(salida) == seguridad::calcularIntegridad(cinco));
}

KLIB_TEST("vor/rechazo_anulacion_y_movimiento") {
    VorticeDato<std::vector<uint8_t>> vortice;
    CHECK(!vortice.setter({})); // Aduana rechaza payload vacío
    CHECK(!vortice.esValido());
    CHECK(vortice.nodoActual() == NodoBipiramide::Nuller);

    REQUIRE(vortice.setter(std::vector<uint8_t>{9, 8, 7}));
    CHECK(vortice.esValido());

    VorticeDato<std::vector<uint8_t>> destino(std::move(vortice));
    CHECK(destino.esValido());
    CHECK(!vortice.esValido());
    CHECK(vortice.bytesEnRAM() == 0);

    std::vector<uint8_t> salida;
    REQUIRE(destino.getter(salida));
    CHECK(salida == (std::vector<uint8_t>{9, 8, 7}));

    destino.anulacionNucleo();
    CHECK(!destino.esValido());
    CHECK(destino.bytesEnRAM() == 0);
    CHECK(destino.nodoActual() == NodoBipiramide::Nuller);

    destino.destructorSeguro();
    CHECK(destino.nodoActual() == NodoBipiramide::Destructor);
    for (uint64_t contador : destino.telemetriaTablero()) {
        CHECK(contador == 0);
    }
}

KLIB_TEST("vor/traits_tipados_y_puertos") {
    VorticeDato<std::string> texto;
    REQUIRE(texto.ingestarBinario({'k', 'l', 'i', 'b'}, PuertoEntrada::PythonIn));
    std::string fuera;
    REQUIRE(texto.getter(fuera, PuertoSalida::PythonOut));
    CHECK(fuera == "klib");
    CHECK(texto.telemetriaTablero()[static_cast<std::size_t>(PuertoEntrada::PythonIn)] == 1);
    CHECK(texto.telemetriaTablero()[static_cast<std::size_t>(PuertoSalida::PythonOut)] == 1);

    VorticeDato<R3> vector3d;
    REQUIRE(vector3d.setter(R3{1.5, -2.0, 9.81}));
    R3 recuperado;
    REQUIRE(vector3d.getter(recuperado));
    CHECK(recuperado.x().approxEqual(1.5));
    CHECK(recuperado.y().approxEqual(-2.0));
    CHECK(recuperado.z().approxEqual(9.81));

    const auto tel = seguridad::obtenerTelemetriaMemoria();
    CHECK(tel.tamano_pagina_bytes > 0);
    CHECK(tel.soporte_posix_activo);
}
