#pragma once
#include "../core/platform.hpp"
#include "../db/vordb.hpp"
#include "../storage/master_key.hpp"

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
    static bool saveDB(const VorDB& db,
                       const std::string& input_path,
                       const storage::MasterKey* master_key) {
        const std::filesystem::path final_path(ensureKExtension(input_path));
        std::vector<uint8_t> payload = db.packDB();
        if (master_key != nullptr && master_key->isSet()) {
            std::vector<uint8_t> sealed;
            if (!storage::sealVaultPayload(payload, *master_key, sealed)) return false;
            payload = std::move(sealed);
        }
        const std::span<const std::uint8_t> data(payload.data(), payload.size());
        return platform::atomic_write_file(final_path, data, 0600);
    }

    static bool saveDB(const VorDB& db, const std::string& input_path) {
        return saveDB(db, input_path, nullptr);
    }

    // ------------------------------------------------------------------------
    // Loads from a .k file through the platform layer. Legacy VORDB001-003
    // vaults load without a key; VORDB004 requires the matching master key.
    // ------------------------------------------------------------------------
    static bool loadDB(VorDB& db,
                       const std::string& input_path,
                       const storage::MasterKey* master_key) {
        const std::filesystem::path final_path(ensureKExtension(input_path));
        std::vector<uint8_t> buffer;
        if (!platform::read_file(final_path, buffer) || buffer.empty()) return false;
        std::vector<uint8_t> inner;
        if (storage::isKeyedVault(buffer)) {
            if (master_key == nullptr || !master_key->isSet()) return false;
            if (!storage::openVaultPayload(buffer, *master_key, inner)) return false;
            return db.unpackDB(inner);
        }
        return db.unpackDB(buffer);
    }

    static bool loadDB(VorDB& db, const std::string& input_path) {
        return loadDB(db, input_path, nullptr);
    }
};

} // namespace vork::fs
