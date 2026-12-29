#pragma once
#include "../core/platform.hpp"
#include "../db/vordb.hpp"

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <system_error>
#include <vector>

namespace vork::fs {

class KFileVault {
private:
    static std::string ensureKExtension(const std::string& path) {
        if (path.size() >= 2 && path.substr(path.size() - 2) == ".k") return path;
        return path + ".k";
    }

public:
    // ------------------------------------------------------------------------
    // Atomic disk save through the platform layer (temporary file in the
    // same directory + physical sync + atomic replace + fsync of the parent
    // directory on POSIX). Permissions 0600: owner only.
    // ------------------------------------------------------------------------
    static bool saveDB(const VorDB& db, const std::string& input_path) {
        const std::filesystem::path final_path(ensureKExtension(input_path));
        std::vector<uint8_t> payload = db.packDB();
        const std::span<const std::uint8_t> data(payload.data(), payload.size());
        return platform::atomic_write_file(final_path, data, 0600);
    }

    // ------------------------------------------------------------------------
    // Loads from a .k file through the platform layer.
    // ------------------------------------------------------------------------
    static bool loadDB(VorDB& db, const std::string& input_path) {
        const std::filesystem::path final_path(ensureKExtension(input_path));
        std::vector<uint8_t> buffer;
        if (!platform::read_file(final_path, buffer) || buffer.empty()) return false;
        return db.unpackDB(buffer);
    }
};

} // namespace vork::fs
