#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <optional>
#include <vector>

namespace emugbds::ingba {

enum class SerialPacketKind : uint8_t { Multiplayer, Normal8, Normal32, Uart, Status, RfuBroadcast, RfuConnect, RfuAccept, RfuData, RfuDisconnect };

struct MultiplayerPacket {
    bool start = false;     // true: the parent's word begins a transfer; false: a child's word in answer to it
    uint8_t player = 0;     // who sent it, 0-3
    uint16_t sequence = 0;  // an answer repeats the number of the start
    uint32_t value = 0xFFFF;
    uint32_t cycles = 0;    // of a start: what is left of the transfer
    SerialPacketKind kind = SerialPacketKind::Multiplayer;
    std::vector<uint32_t> payload; // bounded RFU words; empty for cable traffic
};

// Connection state is deliberately outside save states, just like the existing cable. Loading a state disconnects air peers.
// RFU framing/login is documented by GBATEK; the incomplete directory/data commands are an experimental subset.
struct RfuPort {
    bool selected = false, attached = false, logged_in = false, hosting = false, scanning = false, connected = false;
    uint8_t wake = 0, login_index = 0, command = 0, parameters_left = 0;
    uint16_t previous_login = 0, id = 0x61F1u, remote = 0;
    uint64_t broadcast_at = 0;
    uint64_t last_air = 0;
    std::vector<uint32_t> parameters;
    std::deque<uint32_t> response;
    std::array<uint32_t, 6> broadcast{};
    struct Peer {
        uint16_t id = 0;
        uint64_t seen = 0;
        std::array<uint32_t, 6> broadcast{};
    };
    std::array<Peer, 4> peers{};
    std::deque<std::vector<uint32_t>> inbox;
    std::vector<MultiplayerPacket> sent;
};

struct SerialPort {
    bool enabled = false, active = false;
    uint16_t sequence = 0;
    uint32_t outgoing = 0;
    uint64_t deadline = 0;
    std::optional<uint32_t> incoming;
    std::optional<uint16_t> normal_received;
    std::deque<uint8_t> uart_tx, uart_rx;
    bool uart_error = false, peer_ready = false; // UART receive-ready, or Normal mode's peer SO low
    RfuPort rfu;
};

struct MultiplayerSeat {
    uint8_t id = 0;    // 0 is the parent
    uint8_t count = 1; // consoles on the cable, this one included
    uint8_t slot = 0xFFu; // stable transport identity, even when another console leaves
};

// The Multi-Player cable. As with the DS's WifiLink, all consoles run in short quanta and swap what happened at the end of
// each one, so none gets more than a quantum ahead of the others.
class MultiplayerLink {
public:
    virtual ~MultiplayerLink() = default;
    virtual MultiplayerSeat Exchange(const std::vector<MultiplayerPacket>& sent, std::vector<MultiplayerPacket>& received) = 0;
    // The game stopped using the cable: the other consoles no longer wait for this one.
    virtual void Leave() {}
    virtual void SelectMode(uint8_t) {} // normal widths, Multi-Player, UART, RFU occupy separate virtual cables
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
