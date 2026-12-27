#pragma once

#include "../core/platform.hpp"
#include "../db/vordb.hpp"
#include "../math/space.hpp"
#include "../sys/moment.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace klib::ipc {

inline constexpr std::array<char, 4> MAGIC_KIPC = {'K', 'I', 'P', 'C'};
inline constexpr uint8_t PROTOCOL_VERSION = 0x01;
inline constexpr std::size_t HEADER_SIZE = 16;
inline constexpr std::size_t MAX_PAYLOAD_SIZE = 32 * 1024 * 1024; // 32 MiB límite seguro
inline constexpr std::size_t MAX_BOVEDA_NAME_LEN = 64;
inline constexpr std::size_t MAX_TABLA_NAME_LEN = 64;
inline constexpr std::size_t MAX_CLAVE_NAME_LEN = 256;

enum class OpCode : uint8_t {
    // Peticiones (Cliente -> Demonio)
    PING         = 0x01,
    PUT          = 0x10,
    GET          = 0x11,
    ERASE        = 0x12,
    CONTAINS     = 0x13,
    KEYS         = 0x14,
    SIZE         = 0x15,
    SCAN_PREFIX  = 0x16,
    SCAN_RANGE   = 0x17,
    ULTIMOS_N    = 0x18,
    PURGAR_TTL   = 0x19,

    CREATE_TABLE = 0x20,
    DROP_TABLE   = 0x21,
    HAS_TABLE    = 0x22,
    TABLES       = 0x23,
    CLEAR_VAULT  = 0x24,

    SAVE_NOW     = 0x30,
    TELEMETRIA   = 0x31,

    // Respuestas (Demonio -> Cliente)
    OK           = 0x80,
    NOT_FOUND    = 0x81,
    ERR_INVALID  = 0x82,
    ERR_ACCESS   = 0x83,
    ERR_INTERNAL = 0x84
};

struct CabeceraKIPC {
    OpCode opcode{OpCode::PING};
    uint16_t flags{0};
    uint32_t payload_len{0};
    uint32_t secuencia_id{0};

    [[nodiscard]] std::array<uint8_t, HEADER_SIZE> serializar() const noexcept {
        std::array<uint8_t, HEADER_SIZE> buf{};
        std::memcpy(buf.data(), MAGIC_KIPC.data(), 4);
        buf[4] = PROTOCOL_VERSION;
        buf[5] = static_cast<uint8_t>(opcode);
        std::memcpy(buf.data() + 6, &flags, sizeof(uint16_t));
        std::memcpy(buf.data() + 8, &payload_len, sizeof(uint32_t));
        std::memcpy(buf.data() + 12, &secuencia_id, sizeof(uint32_t));
        return buf;
    }

    [[nodiscard]] static bool deserializar(std::span<const uint8_t, HEADER_SIZE> buf,
                                           CabeceraKIPC& out) noexcept {
        if (std::memcmp(buf.data(), MAGIC_KIPC.data(), 4) != 0) return false;
        if (buf[4] != PROTOCOL_VERSION) return false;

        out.opcode = static_cast<OpCode>(buf[5]);
        std::memcpy(&out.flags, buf.data() + 6, sizeof(uint16_t));
        std::memcpy(&out.payload_len, buf.data() + 8, sizeof(uint32_t));
        std::memcpy(&out.secuencia_id, buf.data() + 12, sizeof(uint32_t));

        return out.payload_len <= MAX_PAYLOAD_SIZE;
    }
};

// Sanitización estricta del nombre de bóveda: bloquea path traversal (../, /, \0, espacios)
[[nodiscard]] inline bool nombreBovedaValido(std::string_view nombre) noexcept {
    if (nombre.empty() || nombre.size() > MAX_BOVEDA_NAME_LEN) return false;
    return std::ranges::all_of(nombre, [](unsigned char c) {
        return std::isalnum(c) || c == '_' || c == '-';
    });
}

// Validación de nombres de tabla y claves en el borde de red/IPC (sin NUL ni controles)
[[nodiscard]] inline bool nombreTablaValido(std::string_view nombre) noexcept {
    if (nombre.empty() || nombre.size() > MAX_TABLA_NAME_LEN) return false;
    return std::ranges::all_of(nombre, [](unsigned char c) {
        return std::isalnum(c) || c == '_' || c == '-';
    });
}

[[nodiscard]] inline bool textoClaveValido(std::string_view texto, bool permitir_vacio) noexcept {
    if (texto.size() > MAX_CLAVE_NAME_LEN) return false;
    if (texto.empty()) return permitir_vacio;
    return std::ranges::none_of(texto, [](unsigned char c) {
        return c < 0x20 || c == 0x7F;
    });
}

[[nodiscard]] inline bool claveValida(std::string_view clave) noexcept {
    return textoClaveValido(clave, false);
}

// Empaquetador secuencial para construir payloads binarios sin ambigüedades
class BufferWriter {
private:
    std::vector<uint8_t> buf_;

public:
    BufferWriter() = default;
    explicit BufferWriter(std::size_t reserva) { buf_.reserve(reserva); }

    void writeU8(uint8_t v) { buf_.push_back(v); }

    void writeU32(uint32_t v) {
        std::size_t pos = buf_.size();
        buf_.resize(pos + sizeof(uint32_t));
        std::memcpy(buf_.data() + pos, &v, sizeof(uint32_t));
    }

    void writeI64(int64_t v) {
        std::size_t pos = buf_.size();
        buf_.resize(pos + sizeof(int64_t));
        std::memcpy(buf_.data() + pos, &v, sizeof(int64_t));
    }

    void writeU64(uint64_t v) {
        std::size_t pos = buf_.size();
        buf_.resize(pos + sizeof(uint64_t));
        std::memcpy(buf_.data() + pos, &v, sizeof(uint64_t));
    }

    void writeString(std::string_view str) {
        writeU32(static_cast<uint32_t>(str.size()));
        if (!str.empty()) {
            std::size_t pos = buf_.size();
            buf_.resize(pos + str.size());
            std::memcpy(buf_.data() + pos, str.data(), str.size());
        }
    }

    void writeBytes(std::span<const uint8_t> data) {
        writeU32(static_cast<uint32_t>(data.size()));
        if (!data.empty()) {
            std::size_t pos = buf_.size();
            buf_.resize(pos + data.size());
            std::memcpy(buf_.data() + pos, data.data(), data.size());
        }
    }

    bool writeCelda(const VorCelda& celda) {
        uint8_t tipo_id = static_cast<uint8_t>(celda.index());
        writeU8(tipo_id);
        std::vector<uint8_t> raw = std::visit([](const auto& v) -> std::vector<uint8_t> {
            using T = std::decay_t<decltype(v)>;
            return VortexTraits<T>::toBytes(v);
        }, celda);
        writeBytes(raw);
        return true;
    }

    [[nodiscard]] std::vector<uint8_t> extraer() && noexcept {
        return std::move(buf_);
    }
};

// Lector secuencial con comprobación estricta de límites (bounds-checked)
class BufferReader {
private:
    std::span<const uint8_t> data_;
    std::size_t pos_{0};

public:
    explicit BufferReader(std::span<const uint8_t> data) noexcept : data_(data) {}

    [[nodiscard]] std::size_t restantes() const noexcept {
        return data_.size() - pos_;
    }

    bool readU8(uint8_t& out) noexcept {
        if (restantes() < 1) return false;
        out = data_[pos_++];
        return true;
    }

    bool readU32(uint32_t& out) noexcept {
        if (restantes() < sizeof(uint32_t)) return false;
        std::memcpy(&out, data_.data() + pos_, sizeof(uint32_t));
        pos_ += sizeof(uint32_t);
        return true;
    }

    bool readI64(int64_t& out) noexcept {
        if (restantes() < sizeof(int64_t)) return false;
        std::memcpy(&out, data_.data() + pos_, sizeof(int64_t));
        pos_ += sizeof(int64_t);
        return true;
    }

    bool readU64(uint64_t& out) noexcept {
        if (restantes() < sizeof(uint64_t)) return false;
        std::memcpy(&out, data_.data() + pos_, sizeof(uint64_t));
        pos_ += sizeof(uint64_t);
        return true;
    }

    bool readString(std::string& out) {
        uint32_t len = 0;
        if (!readU32(len) || restantes() < len) return false;
        out.assign(reinterpret_cast<const char*>(data_.data() + pos_), len);
        pos_ += len;
        return true;
    }

    bool readBytes(std::vector<uint8_t>& out) {
        uint32_t len = 0;
        if (!readU32(len) || restantes() < len) return false;
        out.assign(data_.begin() + static_cast<std::ptrdiff_t>(pos_),
                   data_.begin() + static_cast<std::ptrdiff_t>(pos_ + len));
        pos_ += len;
        return true;
    }

    bool readCelda(VorCelda& out) {
        uint8_t tipo_id = 0;
        if (!readU8(tipo_id)) return false;
        std::vector<uint8_t> raw;
        if (!readBytes(raw)) return false;

        switch (tipo_id) {
            case 0: out = VortexTraits<int64_t>::fromBytes(raw); return true;
            case 1: out = VortexTraits<double>::fromBytes(raw); return true;
            case 2: out = VortexTraits<bool>::fromBytes(raw); return true;
            case 3: out = VortexTraits<std::string>::fromBytes(raw); return true;
            case 4: out = VortexTraits<R3>::fromBytes(raw); return true;
            case 5: out = VortexTraits<Moment>::fromBytes(raw); return true;
            case 6: out = VortexTraits<std::vector<uint8_t>>::fromBytes(raw); return true;
            default: return false;
        }
    }
};

} // namespace klib::ipc
