#pragma once
#include <cmath>
#include <concepts>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <type_traits>
#include <vector>

namespace klib {

// ============================================================================
// 1. DEFAULT TRAITS (VorTraits<T>)
// ============================================================================
template <typename T>
struct VorTraits {
    // Customs rule (Value): valid by default (rejects NaN/Inf on floats)
    static bool validate(const T& datum) {
        if constexpr (std::is_floating_point_v<T>) {
            return !std::isnan(datum) && !std::isinf(datum);
        }
        return true;
    }

    // Automatic binary serialization for trivially copyable types (POD, R<N>, Tau...)
    static std::vector<uint8_t> toBytes(const T& datum) requires std::is_trivially_copyable_v<T> {
        std::vector<uint8_t> buf(sizeof(T));
        std::memcpy(buf.data(), &datum, sizeof(T));
        return buf;
    }

    static T fromBytes(const std::vector<uint8_t>& buf) requires std::is_trivially_copyable_v<T> {
        T datum{};
        if (buf.size() >= sizeof(T)) {
            std::memcpy(&datum, buf.data(), sizeof(T));
        }
        return datum;
    }
};

// ============================================================================
// 2. SPECIALIZATION FOR std::string
// ============================================================================
template <>
struct VorTraits<std::string> {
    static bool validate(const std::string& s) {
        return !s.empty();
    }

    static std::vector<uint8_t> toBytes(const std::string& s) {
        return std::vector<uint8_t>(s.begin(), s.end());
    }

    static std::string fromBytes(const std::vector<uint8_t>& buf) {
        return std::string(buf.begin(), buf.end());
    }
};

// ============================================================================
// 2B. DIRECT SPECIALIZATION FOR BINARY BLOBS (std::vector<uint8_t>)
// ============================================================================
template <>
struct VorTraits<std::vector<uint8_t>> {
    static bool validate(const std::vector<uint8_t>& blob) {
        return !blob.empty() && blob.size() <= 64 * 1024 * 1024; // Max 64 MB
    }

    static bool validateBytes(std::span<const uint8_t> blob) {
        return !blob.empty() && blob.size() <= 64 * 1024 * 1024; // Max 64 MB
    }

    static std::vector<uint8_t> toBytes(const std::vector<uint8_t>& blob) {
        return blob; // Direct 1:1 copy without per-byte overhead
    }

    static std::vector<uint8_t> fromBytes(const std::vector<uint8_t>& buf) {
        return buf;
    }
};

// ============================================================================
// 3. C++20 CONCEPT: Contract required by VorCore from any type T
// ============================================================================
template <typename T>
concept VorCompatible = std::default_initializable<T> && requires(const T& a, const std::vector<uint8_t>& bytes) {
    { VorTraits<T>::validate(a) } -> std::convertible_to<bool>;
    { VorTraits<T>::toBytes(a) } -> std::same_as<std::vector<uint8_t>>;
    { VorTraits<T>::fromBytes(bytes) } -> std::same_as<T>;
};

// ============================================================================
// 4. RECURSIVE SPECIALIZATION FOR DYNAMIC ARRAYS (std::vector<T>)
// ============================================================================
template <VorCompatible T>
struct VorTraits<std::vector<T>> {
    static bool validate(const std::vector<T>& vec) {
        if (vec.empty()) return false;
        for (const auto& elem : vec) {
            if (!VorTraits<T>::validate(elem)) return false;
        }
        return true;
    }

    static std::vector<uint8_t> toBytes(const std::vector<T>& vec) {
        std::vector<uint8_t> out;
        uint32_t count = static_cast<uint32_t>(vec.size());
        out.resize(sizeof(uint32_t));
        std::memcpy(out.data(), &count, sizeof(uint32_t));

        for (const auto& elem : vec) {
            auto item_bytes = VorTraits<T>::toBytes(elem);
            uint32_t item_len = static_cast<uint32_t>(item_bytes.size());
            std::size_t pos = out.size();
            out.resize(pos + sizeof(uint32_t) + item_len);
            std::memcpy(out.data() + pos, &item_len, sizeof(uint32_t));
            std::memcpy(out.data() + pos + sizeof(uint32_t), item_bytes.data(), item_len);
        }
        return out;
    }

    static std::vector<T> fromBytes(const std::vector<uint8_t>& buf) {
        std::vector<T> vec;
        if (buf.size() < sizeof(uint32_t)) return vec;

        uint32_t count = 0;
        std::memcpy(&count, buf.data(), sizeof(uint32_t));
        std::size_t pos = sizeof(uint32_t);

        for (uint32_t i = 0; i < count && pos + sizeof(uint32_t) <= buf.size(); ++i) {
            uint32_t item_len = 0;
            std::memcpy(&item_len, buf.data() + pos, sizeof(uint32_t));
            pos += sizeof(uint32_t);
            if (pos + item_len > buf.size()) break;

            std::vector<uint8_t> item_buf(buf.begin() + pos, buf.begin() + pos + item_len);
            vec.push_back(VorTraits<T>::fromBytes(item_buf));
            pos += item_len;
        }
        return vec;
    }
};

} // namespace klib
