#include "runner.hpp"
#include "test_temp.hpp"

#include "klib/core/memguard.hpp"
#include "klib/core/platform.hpp"
#include "klib/sys/hardware.hpp"
#include "klib/sys/moment.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

using namespace klib;
using klib::tests::TempDir;

KLIB_TEST("platform/memoria_pagina_y_blindaje") {
    const std::size_t ps = platform::page_size();
    CHECK(ps >= 4096);
    CHECK((ps & (ps - 1)) == 0);

    const auto tm0 = seguridad::obtenerTelemetriaMemoria();
    CHECK(tm0.tamano_pagina_bytes == ps);
    CHECK(tm0.soporte_posix_activo == platform::kHasMemoryLock);

    std::vector<std::uint8_t> bloque(ps * 2, 0xAB);
    const auto estado = seguridad::blindarRegionRAM(bloque.data(), bloque.size());
    CHECK(!estado.excluido_coredump || platform::kHasDumpExclusion);
    CHECK(estado.anclado_ram != estado.degradado);
    seguridad::desblindarRegionRAM(bloque.data(), bloque.size(), estado);
    CHECK(bloque.front() == 0xAB);
}

KLIB_TEST("platform/archivo_atomico_y_permisos") {
    TempDir tmp("platform_file");
    const std::filesystem::path ruta = tmp("datos.bin");

    const std::array<std::uint8_t, 5> original{1, 2, 3, 4, 5};
    std::error_code ec;
    REQUIRE(platform::atomic_write_file(ruta, original, 0600, &ec));
    CHECK(!ec);
    CHECK(std::filesystem::exists(ruta));
    CHECK(std::filesystem::file_size(ruta) == original.size());

    std::vector<std::uint8_t> leido;
    REQUIRE(platform::read_file(ruta, leido, &ec));
    CHECK(!ec);
    CHECK(leido == std::vector<std::uint8_t>(original.begin(), original.end()));

#if !defined(_WIN32)
    const auto permisos = std::filesystem::status(ruta).permissions();
    constexpr auto rw_propietario =
        std::filesystem::perms::owner_read | std::filesystem::perms::owner_write;
    CHECK((permisos & rw_propietario) == rw_propietario);
    CHECK((permisos & (std::filesystem::perms::group_all |
                       std::filesystem::perms::others_all)) ==
          std::filesystem::perms::none);
#endif

    const std::array<std::uint8_t, 3> nuevo{9, 8, 7};
    REQUIRE(platform::atomic_write_file(ruta, nuevo, 0600));
    REQUIRE(platform::read_file(ruta, leido));
    CHECK(leido == std::vector<std::uint8_t>(nuevo.begin(), nuevo.end()));

    bool temporal_residual = false;
    for (const auto& entrada : std::filesystem::directory_iterator(tmp.ruta)) {
        if (entrada.path().filename().string().find(".tmp.") != std::string::npos) {
            temporal_residual = true;
        }
    }
    CHECK(!temporal_residual);

    const std::array<std::uint8_t, 1> uno{1};
    std::error_code error_fallido;
    CHECK(!platform::atomic_write_file(tmp("no_existe") / "x.bin", uno, 0600, &error_fallido));
    CHECK(static_cast<bool>(error_fallido));
}

KLIB_TEST("platform/socket_unix_timeouts_y_peer") {
    TempDir tmp("platform_sock");
    const std::filesystem::path ruta = tmp("vortex.sock");
    std::error_code ec;

    auto servidor = platform::listen_unix(ruta, 0660, 16, &ec);
    REQUIRE(servidor.has_value());
    auto cliente = platform::connect_unix(ruta, &ec);
    REQUIRE(cliente.has_value());
    CHECK(platform::wait_readable(*servidor, std::chrono::milliseconds(1000)));

    auto aceptado = platform::accept_socket(*servidor, &ec);
    REQUIRE(aceptado.has_value());
    CHECK(platform::set_socket_timeouts(*cliente, std::chrono::milliseconds(2000),
                                        std::chrono::milliseconds(2000)));
    CHECK(platform::set_socket_timeouts(*aceptado, std::chrono::milliseconds(2000),
                                        std::chrono::milliseconds(2000)));

    const auto identidad = platform::peer_identity(*aceptado);
#if !defined(_WIN32)
    REQUIRE(identidad.has_value());
    CHECK(identidad->valid());
    CHECK(identidad->subject.starts_with("uid:"));
    CHECK(identidad->uid.has_value());
#else
    CHECK(!identidad.has_value() || identidad->valid());
#endif

    const std::array<std::uint8_t, 4> envio{1, 2, 3, 4};
    std::array<std::uint8_t, 4> recibo{};
    CHECK(platform::send_all(*cliente, envio));
    CHECK(platform::wait_readable(*aceptado, std::chrono::milliseconds(1000)));
    CHECK(platform::recv_all(*aceptado, recibo));
    CHECK(recibo == envio);

    platform::shutdown_socket(*cliente);
    platform::close_socket(*cliente);
    platform::close_socket(*aceptado);
    platform::close_socket(*servidor);
    std::error_code rm_ec;
    std::filesystem::remove(ruta, rm_ec);
}

KLIB_TEST("platform/utilidades_rutas_y_hardware") {
    std::array<std::uint8_t, 32> a{};
    std::array<std::uint8_t, 32> b{};
    CHECK(platform::secure_random_bytes(a));
    CHECK(platform::secure_random_bytes(b));
    CHECK(a != b);

    std::tm tm{};
    CHECK(platform::localtime_safe(0, tm));
    CHECK(tm.tm_year >= 69);

    const auto& rutas = platform::default_paths();
    CHECK(!rutas.socket.empty());
    CHECK(!rutas.data_dir.empty());
    CHECK(!rutas.token_file.empty());

    const auto memoria = HardwareMonitor::memory();
    CHECK(!memoria || (memoria->total_mb >= 0 && memoria->used_mb >= 0));
    const auto temp = HardwareMonitor::cpuTemperature();
    CHECK(!temp || *temp >= 0.0);
    const auto freq = HardwareMonitor::cpuFrequencyMhz();
    CHECK(!freq || *freq >= 0);
    const auto load = HardwareMonitor::loadAverage1m();
    CHECK(!load || *load >= 0.0);
    const auto disco = HardwareMonitor::rootDisk();
    CHECK(!disco || (disco->total_gb >= 0.0 && disco->usage_percent >= 0.0));
    const auto uptime = HardwareMonitor::uptimeFormatted();
    CHECK(!uptime || !uptime->empty());

    const auto epoch = Instant::fromEpochNs(0, "epoch");
    CHECK(epoch.year() >= 1969 && epoch.year() <= 1970);

    const auto momento = Moment::capture("platform_test");
    CHECK(VortexTraits<Moment>::validar(momento));
    CHECK(momento.timestamp().year() >= 2020);
    const auto serializado = VortexTraits<Moment>::toBytes(momento);
    const auto recuperado = VortexTraits<Moment>::fromBytes(serializado);
    CHECK(recuperado.cpuTemp().has_value() == momento.cpuTemp().has_value());
    CHECK(recuperado.memory().has_value() == momento.memory().has_value());
    CHECK(VortexTraits<Moment>::validar(recuperado));
}
