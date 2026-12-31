#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

namespace emugbds::ingba {

struct MultiplayerPacket {
    bool start = false;     // true: the parent's word begins a transfer; false: a child's word in answer to it
    uint8_t player = 0;     // who sent it, 0-3
    uint16_t sequence = 0;  // an answer repeats the number of the start
    uint16_t value = 0xFFFF;
    uint32_t cycles = 0;    // of a start: what is left of the transfer
};

struct MultiplayerSeat {
    uint8_t id = 0;    // 0 is the parent
    uint8_t count = 1; // consoles on the cable, this one included
};

// The Multi-Player cable. As with the DS's WifiLink, all consoles run in short quanta and swap what happened at the end of
// each one, so none gets more than a quantum ahead of the others.
class MultiplayerLink {
public:
    virtual ~MultiplayerLink() = default;
    virtual MultiplayerSeat Exchange(const std::vector<MultiplayerPacket>& sent, std::vector<MultiplayerPacket>& received) = 0;
    // The game stopped using the cable: the other consoles no longer wait for this one.
    virtual void Leave() {}
};

// What goes on in the cable; the registers stay in MemoryBus. None of this is in save states, so a transfer that a state was
// made in the middle of begins again on the parent, and is over on a child.
struct MultiplayerPort {
    static constexpr uint32_t kQuantumCycles = 2048u; // a word and its answer fit in the shortest transfer, about 5243 cycles
    static constexpr uint64_t kNever = ~uint64_t{0};

    MultiplayerLink* link = nullptr;
    MultiplayerSeat seat{};
    uint64_t tick = kNever; // the end of the quantum; kNever while the game does not use the cable
    uint64_t end = 0u;      // of the transfer
    uint64_t ready = 0u;    // when a child takes the next start: its game has had time to put a new word there
    bool active = false;
    bool announce = false;  // the start still has to go out
    uint8_t players = 0u;   // in this transfer
    uint16_t sequence = 0u;
    std::array<std::optional<MultiplayerPacket>, 4u> words{}; // the last one from each
    std::optional<MultiplayerPacket> held;                    // a start that came before `ready`
    std::vector<MultiplayerPacket> sent, received;

    bool connected() const noexcept { return seat.count > 1u; }
    bool Has(uint8_t player) const noexcept { return words[player] && words[player]->sequence == sequence; }
    bool Complete() const noexcept {
        for (uint8_t i = 0u; i < players; ++i) {
            if (!Has(i)) {
                return false;
            }
        }
        return true;
    }
};

} // namespace emugbds::ingba
