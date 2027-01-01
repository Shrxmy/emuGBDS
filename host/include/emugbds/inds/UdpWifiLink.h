#pragma once

// Local wireless between emulator windows: a WifiLink over UDP on ports kFirstPort..kFirstPort+7 (each window takes the
// first free one, or the one of its player number). It stays on 127.0.0.1 unless it is given the addresses of other PCs;
// then it also sends to those, and listens to those only. Nothing here looks up a name. Every quantum a console sends
// its frames to the consoles it knows (and, every 64th quantum, to the whole port range, which is
// how new ones are found), then waits up to kWaitMs for one quantum from each of them. A window
// that stops answering (paused, closed) is no longer waited for until it sends again.

#include "emugbds/inds/WifiLink.h"

#include <chrono>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace emugbds::inds {

class UdpWifiLink final : public WifiLink {
public:
    static constexpr uint16_t kFirstPort = 7064u;
    static constexpr uint32_t kPorts = 8u;
    static constexpr int kWaitMs = 50;

    static constexpr uint16_t kInfraredPort = 7084u; // behind the GB's (7072-7079) and the GBA's (7080-7083)
    static constexpr uint32_t kInfraredPorts = 2u;   // infrared joins two consoles
    static constexpr size_t kMaxPeerAddresses = kPorts - 1u;

    // The GB and GBA link cables and the DS cards' infrared use the same transport on ports of their own.
    // With wait_ms = 0 the windows do not keep step: Exchange sends only when there is something, to the whole port range,
    // and returns at once with what has come.
    // `peer_ips` is what ParsePeerAddresses reads; if it is not valid, or names only this PC, the link stays on 127.0.0.1.
    // `player` 1.. takes that port and no other, so that two PCs can agree on who is first. 0, or one past the last port
    // (infrared has two), takes the first free one.
    explicit UdpWifiLink(uint16_t first_port = kFirstPort, uint32_t ports = kPorts, int wait_ms = kWaitMs,
                         const std::string& peer_ips = {}, int player = 0);
    ~UdpWifiLink() override;
    UdpWifiLink(const UdpWifiLink&) = delete;
    UdpWifiLink& operator=(const UdpWifiLink&) = delete;

    // Numeric IPv4 addresses (host byte order) between commas or spaces. Nothing if any of it is something else: a host name,
    // an address no single PC can have (0.x, multicast, broadcast), or too many.
    static std::optional<std::vector<uint32_t>> ParsePeerAddresses(const std::string& text);

    // False (with the reason) when no port could be opened; the link then acts as empty air.
    bool open() const noexcept { return socket_ != kNoSocket; }
    const std::string& error() const noexcept { return error_; }
    uint16_t port() const noexcept { return port_; }
    // Whether it listens beyond 127.0.0.1.
    bool reaches_lan() const noexcept { return open() && !lan_addresses_.empty(); }
    // Which of the ports this window got: 0..ports-1.
    uint8_t slot() const noexcept { return static_cast<uint8_t>(port_ - first_port_); }

    void Exchange(const MacAddress& mac, std::vector<WifiPacket>& sent, std::vector<WifiPacket>& received,
                  std::vector<MacAddress>& peers) override;
    void Leave() override;

private:
    using Clock = std::chrono::steady_clock;
    struct Peer {
        uint32_t address = 0;
        uint16_t port = 0;
        MacAddress mac{};
        bool waited_for = true;              // false after it missed a quantum, until it sends again
        std::deque<std::vector<WifiPacket>> quanta; // received, not yet taken
    };
    static constexpr uintptr_t kNoSocket = ~uintptr_t{0};

    void SendTo(uint32_t address, uint16_t port, const std::vector<uint8_t>& message) const;
    void ReadPending(int wait_ms);
    void Handle(const uint8_t* data, size_t size, uint32_t address, uint16_t port);
    Peer& PeerAt(uint32_t address, uint16_t port);

    uintptr_t socket_ = kNoSocket;
    uint16_t first_port_ = kFirstPort;
    uint32_t ports_ = kPorts;
    int wait_ms_ = kWaitMs;
    uint16_t port_ = 0;
    std::vector<uint32_t> lan_addresses_; // the other PCs
    std::string error_;
    uint32_t sequence_ = 0;
    std::vector<Peer> peers_;
    std::vector<uint8_t> buffer_ = std::vector<uint8_t>(65536u); // one datagram being read
};

} // namespace emugbds::inds
