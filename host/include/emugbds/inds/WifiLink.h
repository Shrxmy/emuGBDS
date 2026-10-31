#pragma once

// The air between consoles. Each console's wifi runs in quanta of Wifi::kQuantumUs microseconds;
// at the end of each one it hands over the frames it sent, waits (bounded) for the other consoles
// taking part to finish the same quantum, and takes in what they sent. So consoles stay within one
// quantum of each other, and a frame reaches the others at the start of the next quantum.

#include <array>
#include <cstdint>
#include <vector>

namespace emugbds::inds {

using MacAddress = std::array<uint8_t, 6>;

struct WifiPacket {
    uint16_t rate = 20;         // 10 = 1 Mbit/s, 20 = 2 Mbit/s
    uint8_t aid = 0;            // a multiplay reply's sender (its W_AID_LOW); the host uses it in
                                // place of the reply's time slot, which quanta do not keep
    uint8_t channel = 0;        // 1..14 the sender was tuned to, 0 = unknown (heard on any)
    std::vector<uint8_t> frame; // IEEE header + body, without FCS
};

class WifiLink {
public:
    virtual ~WifiLink() = default;
    // One quantum of this console's wifi has ended: `sent` goes to the others; `received` gets
    // their frames and `peers` the MAC addresses of the consoles taking part.
    virtual void Exchange(const MacAddress& mac, std::vector<WifiPacket>& sent, std::vector<WifiPacket>& received,
                          std::vector<MacAddress>& peers) = 0;
    // This console's wifi went quiet (powered down or reset): the others stop waiting for it.
    virtual void Leave() {}
};

} // namespace emugbds::inds
