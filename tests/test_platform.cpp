#include "runner.hpp"
#include "test_process.hpp"
#include "test_temp.hpp"

#include "vork/core/memguard.hpp"
#include "vork/core/platform.hpp"
#include "vork/sys/hardware.hpp"
#include "vork/sys/moment.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

using namespace vork;
using vork::tests::TempDir;

VORK_TEST("platform/memory_page_and_locking") {
    const std::size_t ps = platform::page_size();
    CHECK(ps >= 4096);
    CHECK((ps & (ps - 1)) == 0);

    const auto tm0 = security::getMemoryTelemetry();
    CHECK(tm0.page_size_bytes == ps);
    CHECK(tm0.posix_support_active == platform::kHasMemoryLock);

    std::vector<std::uint8_t> block(ps * 2, 0xAB);
    const auto status = security::lockMemoryRegion(block.data(), block.size());
    CHECK(!status.coredump_excluded || platform::kHasDumpExclusion);
    CHECK(status.ram_locked != status.degraded);
    security::unlockMemoryRegion(block.data(), block.size(), status);
    CHECK(block.front() == 0xAB);
}

VORK_TEST("platform/atomic_file_and_permissions") {
    TempDir tmp("platform_file");
    const std::filesystem::path path = tmp("data.bin");

    const std::array<std::uint8_t, 5> original{1, 2, 3, 4, 5};
    std::error_code ec;
    REQUIRE(platform::atomic_write_file(path, original, 0600, &ec));
    CHECK(!ec);
    CHECK(std::filesystem::exists(path));
    CHECK(std::filesystem::file_size(path) == original.size());

    std::vector<std::uint8_t> read_back;
    REQUIRE(platform::read_file(path, read_back, &ec));
    CHECK(!ec);
    CHECK(read_back == std::vector<std::uint8_t>(original.begin(), original.end()));

#if !defined(_WIN32)
    const auto permissions = std::filesystem::status(path).permissions();
    constexpr auto owner_rw =
        std::filesystem::perms::owner_read | std::filesystem::perms::owner_write;
    CHECK((permissions & owner_rw) == owner_rw);
    CHECK((permissions & (std::filesystem::perms::group_all |
                          std::filesystem::perms::others_all)) ==
          std::filesystem::perms::none);
#endif

    const std::array<std::uint8_t, 3> newer{9, 8, 7};
    REQUIRE(platform::atomic_write_file(path, newer, 0600));
    REQUIRE(platform::read_file(path, read_back));
    CHECK(read_back == std::vector<std::uint8_t>(newer.begin(), newer.end()));

    bool leftover_temp = false;
    for (const auto& entry : std::filesystem::directory_iterator(tmp.path)) {
        if (entry.path().filename().string().find(".tmp.") != std::string::npos) {
            leftover_temp = true;
        }
    }
    CHECK(!leftover_temp);

    const std::array<std::uint8_t, 1> one{1};
    std::error_code failed_error;
    CHECK(!platform::atomic_write_file(tmp("does_not_exist") / "x.bin", one, 0600, &failed_error));
    CHECK(static_cast<bool>(failed_error));
}

VORK_TEST("platform/unix_socket_timeouts_and_peer") {
    TempDir tmp("platform_sock");
    const std::filesystem::path path = vork::tests::ipcEndpoint(tmp);
    std::error_code ec;

    auto server = platform::listen_unix(path, 0660, 16, &ec);
    REQUIRE(server.has_value());
    auto client = platform::connect_unix(path, &ec);
    REQUIRE(client.has_value());
    CHECK(platform::wait_readable(*server, std::chrono::milliseconds(1000)));

    auto accepted = platform::accept_socket(*server, &ec);
    REQUIRE(accepted.has_value());
    CHECK(platform::set_socket_timeouts(*client, std::chrono::milliseconds(2000),
                                        std::chrono::milliseconds(2000)));
    CHECK(platform::set_socket_timeouts(*accepted, std::chrono::milliseconds(2000),
                                        std::chrono::milliseconds(2000)));

    const auto identity = platform::peer_identity(*accepted);
    REQUIRE(identity.has_value());
    CHECK(identity->valid());
#if !defined(_WIN32)
    CHECK(identity->subject.starts_with("uid:"));
    CHECK(identity->uid.has_value());
#else
    CHECK(identity->subject.starts_with("sid:") ||
          identity->subject.starts_with("pid:"));
    CHECK(identity->pid.has_value());
#endif

    const std::array<std::uint8_t, 4> sent{1, 2, 3, 4};
    std::array<std::uint8_t, 4> received{};
    CHECK(platform::send_all(*client, sent));
    CHECK(platform::wait_readable(*accepted, std::chrono::milliseconds(1000)));
    CHECK(platform::recv_all(*accepted, received));
    CHECK(received == sent);

    // Incremental read path used by HTTP/RESP must return available bytes.
    const std::array<std::uint8_t, 3> extra{5, 6, 7};
    std::array<std::uint8_t, 8> partial{};
    CHECK(platform::send_all(*client, extra));
    CHECK(platform::wait_readable(*accepted, std::chrono::milliseconds(1000)));
    auto n = platform::recv_some(*accepted, partial);
    REQUIRE(n.has_value());
    CHECK(*n == extra.size());
    CHECK(std::equal(extra.begin(), extra.end(), partial.begin()));

    platform::shutdown_socket(*client);
    platform::close_socket(*client);
    platform::close_socket(*accepted);
    platform::close_socket(*server);
    std::error_code rm_ec;
    std::filesystem::remove(path, rm_ec);
}

VORK_TEST("platform/path_utilities_and_hardware") {
    std::array<std::uint8_t, 32> a{};
    std::array<std::uint8_t, 32> b{};
    CHECK(platform::secure_random_bytes(a));
    CHECK(platform::secure_random_bytes(b));
    CHECK(a != b);

    std::tm tm{};
    CHECK(platform::localtime_safe(0, tm));
    CHECK(tm.tm_year >= 69);

    const auto& paths = platform::default_paths();
    CHECK(!paths.socket.empty());
    CHECK(!paths.data_dir.empty());
    CHECK(!paths.token_file.empty());

    const auto memory = HardwareMonitor::memory();
    CHECK(!memory || (memory->total_mb >= 0 && memory->used_mb >= 0));
    const auto temp = HardwareMonitor::cpuTemperature();
    CHECK(!temp || *temp >= 0.0);
    const auto freq = HardwareMonitor::cpuFrequencyMhz();
    CHECK(!freq || *freq >= 0);
    const auto load = HardwareMonitor::loadAverage1m();
    CHECK(!load || *load >= 0.0);
    const auto disk = HardwareMonitor::rootDisk();
    CHECK(!disk || (disk->total_gb >= 0.0 && disk->usage_percent >= 0.0));
    const auto uptime = HardwareMonitor::uptimeFormatted();
    CHECK(!uptime || !uptime->empty());

    const auto epoch = Instant::fromEpochNs(0, "epoch");
    CHECK(epoch.year() >= 1969 && epoch.year() <= 1970);

    const auto moment = Moment::capture("platform_test");
    CHECK(VorTraits<Moment>::validate(moment));
    CHECK(moment.timestamp().year() >= 2020);
    const auto serialized = VorTraits<Moment>::toBytes(moment);
    const auto recovered = VorTraits<Moment>::fromBytes(serialized);
    CHECK(recovered.cpuTemp().has_value() == moment.cpuTemp().has_value());
    CHECK(recovered.memory().has_value() == moment.memory().has_value());
    CHECK(VorTraits<Moment>::validate(recovered));
}
