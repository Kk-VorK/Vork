#include "vork/net/node_transport.hpp"

#include <atomic>
#include <utility>

namespace vork::net {

SocketStream::SocketStream(platform::SocketHandle socket) noexcept
    : socket_(socket) {}

SocketStream::~SocketStream() { close(); }

bool SocketStream::readExact(std::span<std::uint8_t> out) {
    const platform::SocketHandle s = socket_.load();
    if (s == platform::kInvalidSocket) return false;
    return platform::recv_all(s, out);
}

bool SocketStream::writeAll(std::span<const std::uint8_t> data) {
    const platform::SocketHandle s = socket_.load();
    if (s == platform::kInvalidSocket) return false;
    return platform::send_all(s, data);
}

void SocketStream::close() noexcept {
    const platform::SocketHandle s =
        socket_.exchange(platform::kInvalidSocket);
    if (s != platform::kInvalidSocket) {
        platform::shutdown_socket(s);
        platform::close_socket(s);
    }
}

platform::SocketHandle SocketStream::handle() const noexcept {
    return socket_.load();
}

NodeListener::~NodeListener() { close(); }

NodeListener::NodeListener(NodeListener&& other) noexcept
    : socket_(other.socket_), config_(other.config_) {
    other.socket_ = platform::kInvalidSocket;
}

NodeListener& NodeListener::operator=(NodeListener&& other) noexcept {
    if (this != &other) {
        close();
        socket_ = other.socket_;
        config_ = other.config_;
        other.socket_ = platform::kInvalidSocket;
    }
    return *this;
}

std::optional<NodeListener> NodeListener::bind(
    std::string_view host,
    std::uint16_t port,
    const NodeTransportConfig& config,
    std::error_code* ec) noexcept {
    std::error_code platform_ec;
    auto socket = platform::listen_tcp(host, port, config.backlog, &platform_ec);
    if (!socket) {
        if (ec) *ec = platform_ec;
        return std::nullopt;
    }
    NodeListener listener;
    listener.socket_ = *socket;
    listener.config_ = config;
    return listener;
}

std::uint16_t NodeListener::localPort() const noexcept {
    return platform::socket_local_port(socket_);
}

bool NodeListener::waitReadable(std::chrono::milliseconds timeout) const noexcept {
    return platform::wait_readable(socket_, timeout);
}

void NodeListener::close() noexcept {
    if (socket_ != platform::kInvalidSocket) {
        platform::close_socket(socket_);
        socket_ = platform::kInvalidSocket;
    }
}

platform::SocketHandle NodeListener::acceptRaw(std::error_code* ec) noexcept {
    if (socket_ == platform::kInvalidSocket) {
        if (ec) *ec = make_error_code(NetErrc::invalid_state);
        return platform::kInvalidSocket;
    }
    std::error_code platform_ec;
    auto accepted = platform::accept_socket(socket_, &platform_ec);
    if (!accepted) {
        if (ec) *ec = platform_ec;
        return platform::kInvalidSocket;
    }
    const platform::SocketHandle fd = *accepted;
    if (config_.tcp_nodelay && !platform::set_tcp_nodelay(fd, true)) {
        platform::close_socket(fd);
        if (ec) *ec = make_error_code(NetErrc::io_error);
        return platform::kInvalidSocket;
    }
    return fd;
}

std::unique_ptr<SecureChannel> NodeListener::accept(
    const ClusterKey& cluster_key,
    std::error_code* ec) noexcept {
    if (socket_ == platform::kInvalidSocket) {
        if (ec) *ec = make_error_code(NetErrc::invalid_state);
        return nullptr;
    }
    if (!platform::wait_readable(socket_, config_.handshake_timeout)) {
        if (ec) *ec = make_error_code(NetErrc::timeout);
        return nullptr;
    }

    std::error_code platform_ec;
    auto accepted = platform::accept_socket(socket_, &platform_ec);
    if (!accepted) {
        if (ec) *ec = platform_ec;
        return nullptr;
    }
    const platform::SocketHandle fd = *accepted;

    if (config_.tcp_nodelay && !platform::set_tcp_nodelay(fd, true)) {
        platform::close_socket(fd);
        if (ec) *ec = make_error_code(NetErrc::io_error);
        return nullptr;
    }
    if (!platform::set_socket_timeouts(fd, config_.handshake_timeout,
                                       config_.handshake_timeout)) {
        platform::close_socket(fd);
        if (ec) *ec = make_error_code(NetErrc::io_error);
        return nullptr;
    }

    auto channel = std::make_unique<SecureChannel>(
        std::make_unique<SocketStream>(fd), config_.max_frame_size);
    if (!channel->handshakeServer(cluster_key, ec)) {
        return nullptr;
    }
    if (!platform::set_socket_timeouts(fd, config_.io_timeout, config_.io_timeout)) {
        if (ec) *ec = make_error_code(NetErrc::io_error);
        return nullptr;
    }
    return channel;
}

std::unique_ptr<SecureChannel> NodeConnector::connect(
    std::string_view host,
    std::uint16_t port,
    const ClusterKey& cluster_key,
    const NodeTransportConfig& config,
    std::error_code* ec) noexcept {
    std::error_code platform_ec;
    auto socket = platform::connect_tcp(host, port, &platform_ec);
    if (!socket) {
        if (ec) *ec = platform_ec;
        return nullptr;
    }
    const platform::SocketHandle fd = *socket;

    if (config.tcp_nodelay && !platform::set_tcp_nodelay(fd, true)) {
        platform::close_socket(fd);
        if (ec) *ec = make_error_code(NetErrc::io_error);
        return nullptr;
    }
    if (!platform::set_socket_timeouts(fd, config.handshake_timeout,
                                       config.handshake_timeout)) {
        platform::close_socket(fd);
        if (ec) *ec = make_error_code(NetErrc::io_error);
        return nullptr;
    }

    auto channel = std::make_unique<SecureChannel>(
        std::make_unique<SocketStream>(fd), config.max_frame_size);
    if (!channel->handshakeClient(cluster_key, ec)) {
        return nullptr;
    }
    if (!platform::set_socket_timeouts(fd, config.io_timeout, config.io_timeout)) {
        if (ec) *ec = make_error_code(NetErrc::io_error);
        return nullptr;
    }
    return channel;
}

} // namespace vork::net
