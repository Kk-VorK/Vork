#pragma once
#include <cmath>
#include <concepts>
#include <cstdint>
#include <cstring>
#include <string>
#include <type_traits>
#include <vector>

namespace klib {

// ============================================================================
// 1. RASGOS POR DEFECTO (VortexTraits<T>)
// ============================================================================
template <typename T>
struct VortexTraits {
    // Regla de Aduana (Valor): válida por defecto (en flotantes rechaza NaN/Inf)
    static bool validar(const T& dato) {
        if constexpr (std::is_floating_point_v<T>) {
            return !std::isnan(dato) && !std::isinf(dato);
        }
        return true;
    }

    // Serialización binaria automática para tipos trivialmente copiables (POD, R<N>, Tau...)
    static std::vector<uint8_t> toBytes(const T& dato) requires std::is_trivially_copyable_v<T> {
        std::vector<uint8_t> buf(sizeof(T));
        std::memcpy(buf.data(), &dato, sizeof(T));
        return buf;
    }

    static T fromBytes(const std::vector<uint8_t>& buf) requires std::is_trivially_copyable_v<T> {
        T dato{};
        if (buf.size() >= sizeof(T)) {
            std::memcpy(&dato, buf.data(), sizeof(T));
        }
        return dato;
    }
};

// ============================================================================
// 2. ESPECIALIZACIÓN PARA std::string
// ============================================================================
template <>
struct VortexTraits<std::string> {
    static bool validar(const std::string& s) {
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
// 2B. ESPECIALIZACIÓN DIRECTA PARA BLOBS BINARIOS (std::vector<uint8_t>)
// ============================================================================
template <>
struct VortexTraits<std::vector<uint8_t>> {
    static bool validar(const std::vector<uint8_t>& blob) {
        return !blob.empty() && blob.size() <= 64 * 1024 * 1024; // Máx 64 MB
    }

    static std::vector<uint8_t> toBytes(const std::vector<uint8_t>& blob) {
        return blob; // Copia directa 1:1 sin sobrecarga por byte
    }

    static std::vector<uint8_t> fromBytes(const std::vector<uint8_t>& buf) {
        return buf;
    }
};

// ============================================================================
// 3. CONCEPTO C++20: Contrato que exige VorCore a cualquier tipo T
// ============================================================================
template <typename T>
concept VortexCompatible = std::default_initializable<T> && requires(const T& a, const std::vector<uint8_t>& bytes) {
    { VortexTraits<T>::validar(a) } -> std::convertible_to<bool>;
    { VortexTraits<T>::toBytes(a) } -> std::same_as<std::vector<uint8_t>>;
    { VortexTraits<T>::fromBytes(bytes) } -> std::same_as<T>;
};

// ============================================================================
// 4. ESPECIALIZACIÓN RECURSIVA PARA ARRAYS DINÁMICOS (std::vector<T>)
// ============================================================================
template <VortexCompatible T>
struct VortexTraits<std::vector<T>> {
    static bool validar(const std::vector<T>& vec) {
        if (vec.empty()) return false;
        for (const auto& elem : vec) {
            if (!VortexTraits<T>::validar(elem)) return false;
        }
        return true;
    }

    static std::vector<uint8_t> toBytes(const std::vector<T>& vec) {
        std::vector<uint8_t> out;
        uint32_t count = static_cast<uint32_t>(vec.size());
        out.resize(sizeof(uint32_t));
        std::memcpy(out.data(), &count, sizeof(uint32_t));

        for (const auto& elem : vec) {
            auto item_bytes = VortexTraits<T>::toBytes(elem);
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
            vec.push_back(VortexTraits<T>::fromBytes(item_buf));
            pos += item_len;
        }
        return vec;
    }
};

} // namespace klib
