#pragma once

#include "emugbds/inds/WifiLink.h"

#include <memory>
#include <optional>
#include <string>

namespace emugbds::inds {

// Original indirect AP: IEEE 802.11 open infrastructure BSS + RFC 2131/791/792/768/793.
// Disabled by default. No listener, discovery or host name resolution. See docs/DS_WFC.md.
class WfcAccessPoint final : public WifiLink {
public:
    static constexpr MacAddress kBssid = {0x00, 0x09, 0xBF, 0x00, 0x00, 0x01};
    static constexpr uint32_t kGateway = 0x0A400001u;
    static constexpr uint32_t kClient = 0x0A400002u;
    explicit WfcAccessPoint(bool enabled = false, const std::string& dns = {});
    ~WfcAccessPoint() override;
    // Empty is valid (advertises the gateway); a nonempty value must be one numeric unicast IPv4 address.
    static std::optional<uint32_t> ParseDns(const std::string& text);
    bool enabled() const noexcept;
    size_t active_sockets() const noexcept;
    size_t sockets_opened() const noexcept;
    void Exchange(const MacAddress& mac, std::vector<WifiPacket>& sent, std::vector<WifiPacket>& received,
                  std::vector<MacAddress>& peers) override;
    void Leave() override;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace emugbds::inds
