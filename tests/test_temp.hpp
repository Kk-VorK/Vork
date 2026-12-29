#pragma once

// Unique temporary directory per process/test, removed when leaving scope.

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>
#include <system_error>

namespace vork::tests {

struct TempDir {
    std::filesystem::path path;

    explicit TempDir(const char* suffix)
        : path(std::filesystem::temp_directory_path() /
               ("vork_test_" +
                std::to_string(static_cast<std::uint64_t>(
                    std::chrono::steady_clock::now().time_since_epoch().count())) +
                "_" + std::to_string(reinterpret_cast<std::uintptr_t>(this)) + "_" + suffix)) {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
        std::filesystem::create_directories(path, ec);
    }

    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }

    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;

    std::filesystem::path operator()(const char* name) const { return path / name; }
};

} // namespace vork::tests
