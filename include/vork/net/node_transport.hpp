#pragma once

// Cross-platform TCP transport for authenticated Vork nodes.
// Uses vork::platform for socket lifecycle, timeouts, TCP_NODELAY and polling.

#include "../core/platform.hpp"
#include "secure_channel.hpp"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>
#include <system_error>

namespace vork::net {

struct NodeTransportConfig {
    std::size_t max_frame_size{kDefaultMaxFrameSize};
    std::chrono::milliseconds handshake_timeout{5000};
    std::chrono::milliseconds io_timeout{15000};
    int backlog{128};
    bool tcp_nodelay{true};
};

// Stream adapter owning a platform::SocketHandle.
class SocketStream final : public Stream {
public:
    explicit SocketStream(platform::SocketHandle socket) noexcept;
    ~SocketStream() override;

    SocketStream(const SocketStream&) = delete;
    SocketStream& operator=(const SocketStream&) = delete;

    bool readExact(std::span<std::uint8_t> out) override;
    bool writeAll(std::span<const std::uint8_t> data) override;
    void close() noexcept override;

    [[nodiscard]] platform::SocketHandle handle() const noexcept;

private:
    std::atomic<platform::SocketHandle> socket_;
};

class NodeListener {
public:
    NodeListener() noexcept = default;
    ~NodeListener();

    NodeListener(NodeListener&& other) noexcept;
    NodeListener& operator=(NodeListener&& other) noexcept;
    NodeListener(const NodeListener&) = delete;
    NodeListener& operator=(const NodeListener&) = delete;

    [[nodiscard]] static std::optional<NodeListener> bind(
        std::string_view host,
        std::uint16_t port,
        const NodeTransportConfig& config = {},
        std::error_code* ec = nullptr) noexcept;

    [[nodiscard]] bool valid() const noexcept {
        return socket_ != platform::kInvalidSocket;
    }
    [[nodiscard]] std::uint16_t localPort() const noexcept;
    [[nodiscard]] const NodeTransportConfig& config() const noexcept { return config_; }
    [[nodiscard]] bool waitReadable(std::chrono::milliseconds timeout) const noexcept;

    // Waits for, accepts and mutually authenticates one node connection.
    // Returns nullptr on timeout, I/O failure or handshake rejection.
    [[nodiscard]] std::unique_ptr<SecureChannel> accept(
        const ClusterKey& cluster_key,
        std::error_code* ec = nullptr) noexcept;

    // Accepts a TCP connection without running the handshake. The caller owns
    // the returned socket and is responsible for its timeouts/handshake.
    [[nodiscard]] platform::SocketHandle acceptRaw(
        std::error_code* ec = nullptr) noexcept;

    void close() noexcept;

private:
    platform::SocketHandle socket_{platform::kInvalidSocket};
    NodeTransportConfig config_{};
};

class NodeConnector {
public:
    // Connects to a peer, runs the client side of the mutual handshake and
    // returns an established SecureChannel, or nullptr on failure.
    [[nodiscard]] static std::unique_ptr<SecureChannel> connect(
        std::string_view host,
        std::uint16_t port,
        const ClusterKey& cluster_key,
        const NodeTransportConfig& config = {},
        std::error_code* ec = nullptr) noexcept;
};

} // namespace vork::net
