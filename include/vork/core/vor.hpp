#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <random>
#include <span>
#include <sstream>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "memguard.hpp"
#include "traits.hpp"

namespace vork {

// ----------------------------------------------------------------------------
// 1. 3D Geometry Enumerations (Triangular Bipyramid) and 3x3 Board
// ----------------------------------------------------------------------------
enum class BipyramidNode : std::size_t {
    Constructor = 0, // North Pole (+Z)
    Nuller      = 1, // Central core (0, 0, 0)
    Setter      = 2, // Equator V1: Single input port
    Customs     = 3, // Equator V2: Formatter (Sanitization) + Value (Integrity)
    Getter      = 4, // Equator V3: Single output port
    Destructor  = 5  // South Pole (-Z)
};

enum class InputPort : std::size_t {
    IngestBinary = 0, // (0,0) Top-left
    Reader       = 1, // (0,1) Top
    PythonIn     = 2, // (0,2) Top-right
    Digitizer    = 3  // (1,0) Left
};

enum class OutputPort : std::size_t {
    Viewer          = 5, // (1,2) Right
    PythonOut       = 6, // (2,0) Bottom-left
    Printer         = 7, // (2,1) Bottom
    AuditExport     = 8  // (2,2) Bottom-right
};

// ----------------------------------------------------------------------------
// 2. Memory Security Utilities (Secure Zeroing, Obfuscation and Checksum)
// ----------------------------------------------------------------------------
namespace security {

    // Physically overwrites bytes in RAM preventing the compiler from optimizing it out
    inline void secureZeroRAM(void* ptr, std::size_t size) noexcept {
        if (!ptr || size == 0) return;
        volatile unsigned char* p = static_cast<volatile unsigned char*>(ptr);
        for (std::size_t i = 0; i < size; ++i) {
            p[i] = 0;
        }
    }

    // Generates a random 64-bit session key
    inline uint64_t generateSessionKey() {
        std::random_device rd;
        std::mt19937_64 gen(rd());
        uint64_t key = gen();
        return (key == 0) ? 0x9E3779B97F4A7C15ULL : key;
    }

    // In-RAM stream encryption/decryption (rotating XOR with session key)
    inline void applyXORStream(std::vector<uint8_t>& buffer, uint64_t key) noexcept {
        if (buffer.empty()) return;
        uint64_t state = key;
        for (std::size_t i = 0; i < buffer.size(); ++i) {
            state ^= (state << 13);
            state ^= (state >> 7);
            state ^= (state << 17);
            buffer[i] ^= static_cast<uint8_t>(state & 0xFF);
        }
    }

    // 64-bit FNV-1a hash for integrity at Customs
    inline uint64_t computeIntegrity(std::span<const uint8_t> buffer) noexcept {
        uint64_t hash = 14695981039346656037ULL;
        for (uint8_t b : buffer) {
            hash ^= static_cast<uint64_t>(b);
            hash *= 1099511628211ULL;
        }
        return hash;
    }

    inline uint64_t computeIntegrity(const std::vector<uint8_t>& buffer) noexcept {
        return computeIntegrity(std::span<const uint8_t>(buffer));
    }

} // namespace security

// ----------------------------------------------------------------------------
// 3. Main Class: VorData<T> (Governed by the VorCompatible contract)
// ----------------------------------------------------------------------------
template <VorCompatible T>
class VorData {
private:
    std::vector<uint8_t> encrypted_payload_{};
    security::MemoryLockStatus payload_lock_{};
    uint64_t session_key_{0};
    uint64_t integrity_checksum_{0};
    bool valid_{false};
    BipyramidNode current_node_{BipyramidNode::Constructor};

    // Activity log for the 3x3 macro-board (9 cells: 0-3 Input, 4 Core, 5-8 Output)
    std::array<uint64_t, 9> board_telemetry_{};

    // Unlock and wipe the previous encrypted payload before overwriting
    void releasePayloadStorage() noexcept {
        if (!encrypted_payload_.empty()) {
            security::secureZeroRAM(encrypted_payload_.data(), encrypted_payload_.size());
            security::unlockMemoryRegion(encrypted_payload_.data(), encrypted_payload_.size(), payload_lock_);
            payload_lock_ = {};
        }
    }

    bool commitEncryptedPayload() noexcept {
        // Page locking in Linux kernel (MADV_DONTDUMP + mlock with graceful degradation)
        payload_lock_ = security::lockMemoryRegion(encrypted_payload_.data(), encrypted_payload_.size());
        valid_ = true;
        board_telemetry_[4]++; // Center cell (1,1): Active core
        return true;
    }

    // Internal transition to Customs (Formatter + Value) - Optimized C++23 (Zero-Copy)
    bool processBytesAtCustoms(std::vector<uint8_t>&& raw) {
        current_node_ = BipyramidNode::Customs;

        if (raw.empty()) {
            clearCore();
            return false;
        }

        // 1. Compute integrity signature before encryption
        integrity_checksum_ = security::computeIntegrity(std::span<const uint8_t>(raw));

        // 2. Unlock and wipe RAM before overwriting
        releasePayloadStorage();

        session_key_ = security::generateSessionKey();
        security::applyXORStream(raw, session_key_);

        encrypted_payload_ = std::move(raw);
        return commitEncryptedPayload();
    }

    // Zero-copy ingestion from a borrowed byte range (single storage write, no temporary vector)
    bool processBytesAtCustoms(std::span<const uint8_t> raw) {
        current_node_ = BipyramidNode::Customs;

        if (raw.empty()) {
            clearCore();
            return false;
        }

        integrity_checksum_ = security::computeIntegrity(raw);
        releasePayloadStorage();

        // Reuses existing capacity when possible; allocates at most one encrypted buffer
        encrypted_payload_.assign(raw.begin(), raw.end());
        session_key_ = security::generateSessionKey();
        security::applyXORStream(encrypted_payload_, session_key_);
        return commitEncryptedPayload();
    }

    bool processAtCustoms(const T& candidate) {
        current_node_ = BipyramidNode::Customs;

        // 1. Semantic validation delegated to the VorTraits<T> contract
        if (!VorTraits<T>::validate(candidate)) {
            clearCore();
            return false;
        }

        // 2. Serialization to bytes through the contract (avoiding an extra copy for vector<uint8_t>)
        if constexpr (std::is_same_v<T, std::vector<uint8_t>>) {
            return processBytesAtCustoms(std::span<const uint8_t>(candidate));
        } else {
            return processBytesAtCustoms(VorTraits<T>::toBytes(candidate));
        }
    }

    // Temporarily decrypts in local memory and verifies integrity before delivering
    bool extractFromGetter(T& destination) const {
        if (!valid_ || encrypted_payload_.empty()) return false;

        std::vector<uint8_t> copy = encrypted_payload_;
        // Temporarily lock the plaintext buffer in RAM during decryption
        auto temp_lock = security::lockMemoryRegion(copy.data(), copy.size());
        security::applyXORStream(copy, session_key_);

        // Integrity check at the Getter step
        if (security::computeIntegrity(copy) != integrity_checksum_) {
            security::secureZeroRAM(copy.data(), copy.size());
            security::unlockMemoryRegion(copy.data(), copy.size(), temp_lock);
            return false;
        }

        if constexpr (std::is_same_v<T, std::vector<uint8_t>>) {
            destination = std::move(copy);
            security::unlockMemoryRegion(destination.data(), destination.size(), temp_lock);
        } else {
            destination = VorTraits<T>::fromBytes(copy);
            security::secureZeroRAM(copy.data(), copy.size());
            security::unlockMemoryRegion(copy.data(), copy.size(), temp_lock);
        }
        return true;
    }

public:
    // --- NORTH POLE (+Z): Constructor ---
    VorData() : current_node_(BipyramidNode::Constructor) {
        board_telemetry_.fill(0);
    }

    explicit VorData(const T& initial) : VorData() {
        setter(initial, InputPort::Digitizer);
    }

    // Prevent accidental copies of encrypted memory without control
    VorData(const VorData&) = delete;
    VorData& operator=(const VorData&) = delete;

    // Allow safe moves
    VorData(VorData&& other) noexcept {
        *this = std::move(other);
    }

    VorData& operator=(VorData&& other) noexcept {
        if (this != &other) {
            safeDestructor();
            encrypted_payload_ = std::move(other.encrypted_payload_);
            payload_lock_ = other.payload_lock_;
            other.payload_lock_ = {};
            session_key_ = other.session_key_;
            integrity_checksum_ = other.integrity_checksum_;
            valid_ = other.valid_;
            current_node_ = other.current_node_;
            board_telemetry_ = other.board_telemetry_;
            other.clearCore();
        }
        return *this;
    }

    // --- CENTRAL CORE (0,0,0): Nuller ---
    void clearCore() noexcept {
        current_node_ = BipyramidNode::Nuller;
        if (!encrypted_payload_.empty()) {
            security::secureZeroRAM(encrypted_payload_.data(), encrypted_payload_.size());
            security::unlockMemoryRegion(encrypted_payload_.data(), encrypted_payload_.size(), payload_lock_);
            payload_lock_ = {};
            encrypted_payload_.clear();
        }
        security::secureZeroRAM(&session_key_, sizeof(session_key_));
        security::secureZeroRAM(&integrity_checksum_, sizeof(integrity_checksum_));
        valid_ = false;
    }

    // --- EQUATOR V1: Setter (Single input port with 4 board channels) ---
    bool setter(const T& datum, InputPort port = InputPort::Digitizer) {
        current_node_ = BipyramidNode::Setter;
        board_telemetry_[static_cast<std::size_t>(port)]++;
        return processAtCustoms(datum);
    }

    // Direct ingestion from a borrowed binary range (IngestBinary / PythonIn port)
    bool ingestBinary(std::span<const uint8_t> bytes,
                      InputPort port = InputPort::IngestBinary) {
        current_node_ = BipyramidNode::Setter;
        board_telemetry_[static_cast<std::size_t>(port)]++;

        if constexpr (std::is_same_v<T, std::vector<uint8_t>>) {
            if (!VorTraits<T>::validateBytes(bytes)) {
                clearCore();
                return false;
            }
            return processBytesAtCustoms(bytes);
        } else {
            std::vector<uint8_t> owned(bytes.begin(), bytes.end());
            T candidate = VorTraits<T>::fromBytes(owned);
            return processAtCustoms(candidate);
        }
    }

    // Source-compatible vector overload; binary payloads use the zero-copy span path
    bool ingestBinary(const std::vector<uint8_t>& bytes,
                      InputPort port = InputPort::IngestBinary) {
        if constexpr (std::is_same_v<T, std::vector<uint8_t>>) {
            return ingestBinary(std::span<const uint8_t>(bytes), port);
        } else {
            current_node_ = BipyramidNode::Setter;
            board_telemetry_[static_cast<std::size_t>(port)]++;
            T candidate = VorTraits<T>::fromBytes(bytes);
            return processAtCustoms(candidate);
        }
    }

    // --- EQUATOR V3: Getter (Single output port with 4 board channels) ---
    bool getter(T& output, OutputPort port = OutputPort::Viewer) const {
        const_cast<VorData*>(this)->current_node_ = BipyramidNode::Getter;
        const_cast<VorData*>(this)->board_telemetry_[static_cast<std::size_t>(port)]++;
        return extractFromGetter(output);
    }

    // Direct export to bytes (PythonOut / AuditExport port)
    std::vector<uint8_t> exportBinary(OutputPort port = OutputPort::PythonOut) const {
        const_cast<VorData*>(this)->current_node_ = BipyramidNode::Getter;
        const_cast<VorData*>(this)->board_telemetry_[static_cast<std::size_t>(port)]++;

        if constexpr (std::is_same_v<T, std::vector<uint8_t>>) {
            std::vector<uint8_t> temp;
            if (!extractFromGetter(temp)) return {};
            return temp;
        } else {
            T temp{};
            if (!extractFromGetter(temp)) return {};
            return VorTraits<T>::toBytes(temp);
        }
    }

    // --- STATE QUERIES ---
    bool isValid() const noexcept { return valid_; }
    BipyramidNode currentNode() const noexcept { return current_node_; }
    std::size_t bytesInRAM() const noexcept { return encrypted_payload_.size(); }
    const std::array<uint64_t, 9>& boardTelemetry() const noexcept { return board_telemetry_; }
    security::MemoryLockStatus lockStatus() const noexcept { return payload_lock_; }

    // --- SOUTH POLE (-Z): Destructor ---
    void safeDestructor() noexcept {
        clearCore();
        current_node_ = BipyramidNode::Destructor;
        board_telemetry_.fill(0);
    }

    ~VorData() {
        safeDestructor();
    }
};

} // namespace vork
