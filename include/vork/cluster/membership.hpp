#pragma once

// Encrypted cluster membership built on vork::net.
//
// Each node listens on VORK_CLUSTER_BIND, connects to seeds/peers, performs an
// authenticated vork::net handshake and exchanges HELLO/GOSSIP frames carrying
// the node identity, advertise address and a lightweight SWIM-style peer list.
// Direct heartbeats plus configurable SUSPECT/DEAD timeouts track liveness.

#include "types.hpp"
#include "../net/node_transport.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace vork::cluster {

class ClusterNode {
public:
    using FrameHandler = std::function<void(std::string_view from_peer_id,
                                            std::span<const std::uint8_t> frame)>;
    using PeerAliveHandler = std::function<void(std::string_view peer_id)>;

    explicit ClusterNode(ClusterConfig config);
    ~ClusterNode();

    ClusterNode(const ClusterNode&) = delete;
    ClusterNode& operator=(const ClusterNode&) = delete;

    [[nodiscard]] bool start(std::string* error = nullptr);
    void stop();
    [[nodiscard]] bool running() const noexcept;

    void setFrameHandler(FrameHandler handler);
    void setPeerAliveHandler(PeerAliveHandler handler);

    // Non-blocking bounded enqueue to one peer. Returns false when the peer is
    // not currently connected or the frame cannot be queued.
    [[nodiscard]] bool sendToPeer(std::string_view peer_id,
                                  std::span<const std::uint8_t> payload);

    [[nodiscard]] std::vector<std::string> alivePeerIds() const;
    // Number of cluster members currently known to this node (self + peers).
    [[nodiscard]] std::size_t memberCount() const;
    [[nodiscard]] ClusterStatusInfo status() const;
    [[nodiscard]] const ClusterConfig& config() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace vork::cluster
