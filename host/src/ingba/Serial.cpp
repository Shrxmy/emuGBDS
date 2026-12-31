#include "emugbds/core/StateStream.h"
#include "emugbds/ingba/MemoryBus.h"
#include "emugbds/ingba/MemoryConstants.h"

#include <algorithm>
#include <utility>

// The serial port of a GBA: Multi-Player mode with other consoles, and all modes with nothing plugged in (GBATEK "GBA Communication Ports"; what each register reads in each mode is
// from the values mGBA's test suite was given by a console). Lines nobody drives are high. A transfer with the GBA's own clock
// goes through and brings in ones; one that waits for another console's clock never ends, and neither does multi-player mode alone.
// shortcut: UART mode sends nothing and stays ready, and only Multi-Player mode reaches another console; add the others to
// MultiplayerLink when a game needs them.

namespace emugbds::ingba {
namespace {

constexpr uint32_t kData32Address = 0x04000120u;
constexpr uint32_t kData8Address = 0x0400012Au; // SIOMLT_SEND too
constexpr uint32_t kJoyCntAddress = 0x04000140u;
constexpr uint32_t kJoyStatAddress = 0x04000158u;
constexpr uint32_t kSioInternalClock = 1u << 0;
constexpr uint32_t kSioFastClock = 1u << 1;
constexpr uint32_t kSioIdleOutput = 1u << 3;
constexpr uint32_t kSioStart = 1u << 7;
constexpr uint32_t kSioIrq = 1u << 14;
constexpr uint32_t kRcntJoyBus = 1u << 14;
constexpr uint32_t kRcntNotSio = 1u << 15; // general purpose, or JOY bus
constexpr uint16_t kSerialInterrupt = 1u << 7;
constexpr uint32_t kSerialDelay = 6u; // on top of the bits, whatever the clock and the length (mGBA's test suite)

constexpr uint32_t kSioChild = 1u << 2;    // SI
constexpr uint32_t kSioAllReady = 1u << 3; // SD
constexpr uint32_t kSioIdShift = 4u;
constexpr uint32_t kMultiplayerAddress = 0x04000120u; // SIOMULTI0-3
constexpr uint32_t kMaxTransferCycles = 4u * 18u * (16777216u / 9600u + 1u);
constexpr uint32_t kAnswerQuanta = 16u; // past the end of a transfer; whoever has not answered by then reads as FFFFh

enum : uint32_t { kNormal8, kNormal32, kMultiplayer, kUart };
uint32_t Mode(uint32_t siocnt) noexcept {
    return (siocnt >> 12u) & 3u;
}

// 18 bits a console: a start bit, the word and a stop bit.
uint32_t TransferCycles(uint32_t siocnt, uint32_t players) noexcept {
    constexpr uint32_t kBaud[4] = {9600u, 38400u, 57600u, 115200u};
    return players * 18u * 16777216u / kBaud[siocnt & 3u];
}

} // namespace

uint16_t MemoryBus::ReadSerial(uint32_t address) const noexcept {
    const uint32_t siocnt = Io16(kSioCntAddress);
    switch (address) {
    case kSioCntAddress:
        if (InMultiplayer() && multiplayer_.connected()) {
            const uint32_t id = multiplayer_.seat.id;
            return static_cast<uint16_t>(siocnt | kSioAllReady | (id != 0u ? kSioChild : 0u) | (id << kSioIdShift));
        }
        return static_cast<uint16_t>(siocnt | (Mode(siocnt) == kUart ? 0x20u : Mode(siocnt) == kMultiplayer ? 0x0Cu : 0x04u));
    case kRcntAddress: {
        const uint32_t rcnt = Io16(kRcntAddress);
        uint32_t lines = 0x0Fu; // SC, SD, SI, SO
        if ((rcnt & kRcntNotSio) != 0u) {
            lines = (rcnt & kRcntJoyBus) != 0u ? 0x0Cu : (rcnt | ~(rcnt >> 4u)) & 0x0Fu; // an input reads its pull-up
        } else if (Mode(siocnt) <= kNormal32) {
            lines = 0x05u | (siocnt & kSioIdleOutput);
        } else if (InMultiplayer() && multiplayer_.connected() && multiplayer_.seat.id == 0u) {
            lines = 0x0Bu; // the parent's end of the cable holds SI low
        }
        return static_cast<uint16_t>((rcnt & ~0x0Fu) | lines);
    }
    case kData8Address:
        return Mode(siocnt) == kUart ? uint16_t{0u} : Io16(address); // nothing was received
    default:
        return Io16(address);
    }
}


void MemoryBus::WriteSerial(uint32_t address, uint16_t value) noexcept {
    const uint32_t before = Io16(kSioCntAddress);
    uint32_t stored = 0u; // all others are read-only, or write-only for a partner that is not there
    switch (address) {
    case kData32Address:
    case kData32Address + 2u:
        if (Mode(before) != kNormal32) {
            return;
        }
        stored = value;
        break;
    case kSioCntAddress:
        stored = value & (Mode(value) == kMultiplayer ? 0x7F83u : Mode(value) == kUart ? 0x7F8Fu : 0x7F8Bu);
        break;
    case kData8Address: stored = value; break;
    case kRcntAddress: stored = value & 0xC1FFu; break;
    case kJoyCntAddress: stored = value & 0x40u; break;
    case kJoyStatAddress: stored = value & 0x30u; break;
    default: break;
    }
    WriteIo16Direct(address, static_cast<uint16_t>(stored));
    if (address != kSioCntAddress && address != kRcntAddress) {
        return;
    }
    UpdateMultiplayer();
    const uint32_t siocnt = Io16(kSioCntAddress);
    const bool sends = (siocnt & (kSioStart | kSioInternalClock)) == (kSioStart | kSioInternalClock) && Mode(siocnt) <= kNormal32 &&
        (Io16(kRcntAddress) & kRcntNotSio) == 0u;
    if (!sends) {
        serial_event_ = kNever;
    } else if (address == kSioCntAddress && (before & kSioStart) == 0u) {
        serial_event_ = now_ + (Mode(siocnt) == kNormal32 ? 32u : 8u) * ((siocnt & kSioFastClock) != 0u ? 8u : 64u) + kSerialDelay;
    }
    RefreshNextEvent();
}


void MemoryBus::FinishSerial() noexcept {
    serial_event_ = kNever;
    const uint32_t siocnt = Io16(kSioCntAddress);
    if (Mode(siocnt) == kNormal32) {
        WriteIo32Direct(kData32Address, 0xFFFFFFFFu);
    } else {
        WriteIo16Direct(kData8Address, static_cast<uint16_t>(Io16(kData8Address) | 0x00FFu));
    }
    WriteIo16Direct(kSioCntAddress, static_cast<uint16_t>(siocnt & ~kSioStart));
    if ((siocnt & kSioIrq) != 0u) {
        SetInterruptRequest(kSerialInterrupt);
    }
}


bool MemoryBus::InMultiplayer() const noexcept {
    return Mode(Io16(kSioCntAddress)) == kMultiplayer && (Io16(kRcntAddress) & kRcntNotSio) == 0u;
}


void MemoryBus::SetMultiplayerLink(MultiplayerLink* link) {
    if (multiplayer_.link != nullptr && multiplayer_.tick != kNever) {
        multiplayer_.link->Leave();
    }
    multiplayer_ = {};
    multiplayer_.link = link;
    UpdateMultiplayer();
    ScheduleMultiplayer();
    RefreshNextEvent();
}


// The game may have chosen another mode, or begun a transfer.
void MemoryBus::UpdateMultiplayer() noexcept {
    MultiplayerPort& port = multiplayer_;
    if (port.link == nullptr) {
        return;
    }
    if (!InMultiplayer()) {
        port.active = port.announce = false; // the next tick unplugs
        return;
    }
    if (port.tick == kNever) {
        port.tick = now_ + MultiplayerPort::kQuantumCycles;
    }
    if (port.connected()) {
        const uint32_t siocnt = Io16(kSioCntAddress);
        if (!port.active && port.seat.id == 0u && (siocnt & kSioStart) != 0u) {
            port.announce = true;
            ++port.sequence;
            BeginMultiplayer(port.seat.count, TransferCycles(siocnt, port.seat.count));
        }
        // Read-only for a child, and nobody can take it back.
        WriteIo16Direct(kSioCntAddress, static_cast<uint16_t>((siocnt & ~kSioStart) | (port.active ? kSioStart : 0u)));
    }
    ScheduleMultiplayer();
}


void MemoryBus::BeginMultiplayer(uint8_t players, uint32_t cycles) noexcept {
    MultiplayerPort& port = multiplayer_;
    port.active = true;
    port.players = players;
    port.end = now_ + cycles;
    port.words[port.seat.id] = MultiplayerPacket{port.announce, port.seat.id, port.sequence, Io16(kData8Address), 0u};
    WriteIo32Direct(kMultiplayerAddress, 0xFFFFFFFFu);
    WriteIo32Direct(kMultiplayerAddress + 4u, 0xFFFFFFFFu);
    WriteIo16Direct(kSioCntAddress, static_cast<uint16_t>(Io16(kSioCntAddress) | kSioStart));
}


void MemoryBus::FinishMultiplayer() noexcept {
    MultiplayerPort& port = multiplayer_;
    port.active = port.announce = false;
    port.ready = now_ + MultiplayerPort::kQuantumCycles;
    for (uint8_t i = 0u; i < port.words.size(); ++i) {
        WriteIo16Direct(kMultiplayerAddress + i * 2u, i < port.players && port.Has(i) ? port.words[i]->value : uint16_t{0xFFFFu});
    }
    const uint32_t siocnt = Io16(kSioCntAddress);
    WriteIo16Direct(kSioCntAddress, static_cast<uint16_t>(siocnt & ~kSioStart));
    if ((siocnt & kSioIrq) != 0u) {
        SetInterruptRequest(kSerialInterrupt);
    }
}


void MemoryBus::ScheduleMultiplayer() noexcept {
    const MultiplayerPort& port = multiplayer_;
    multiplayer_event_ = port.active && port.end > now_ ? std::min(port.tick, port.end) : port.tick;
}


void MemoryBus::StepMultiplayer() {
    MultiplayerPort& port = multiplayer_;
    if (now_ >= port.tick) {
        ExchangeMultiplayer();
    }
    if (port.active && now_ >= port.end &&
        (port.Complete() || now_ - port.end > kAnswerQuanta * MultiplayerPort::kQuantumCycles)) {
        FinishMultiplayer();
    }
    ScheduleMultiplayer();
}


void MemoryBus::ExchangeMultiplayer() {
    MultiplayerPort& port = multiplayer_;
    if (!InMultiplayer()) {
        SetMultiplayerLink(port.link); // unplugged until the game comes back to this mode
        return;
    }
    port.tick = now_ + MultiplayerPort::kQuantumCycles;
    if (port.announce) {
        port.announce = false;
        MultiplayerPacket start = *port.words[port.seat.id];
        start.cycles = static_cast<uint32_t>(port.end - std::min(port.end, now_));
        port.sent.push_back(start);
    }
    const MultiplayerSeat before = port.seat;
    port.seat = port.link->Exchange(port.sent, port.received);
    port.sent.clear();
    if (port.active && (port.seat.id != before.id || port.seat.count < port.players)) {
        FinishMultiplayer(); // somebody pulled the cable
    }
    if (port.seat.id != before.id || !port.connected()) {
        port.words = {};
        port.held.reset();
    }
    if (!port.connected()) {
        return;
    }
    // Senders come in any order: what still belongs to this transfer goes before the start of the next one.
    std::stable_partition(port.received.begin(), port.received.end(),
        [&port](const MultiplayerPacket& packet) { return packet.sequence == port.sequence; });
    for (const MultiplayerPacket& packet : port.received) {
        if (packet.player >= port.seat.count || packet.player == port.seat.id || packet.cycles > kMaxTransferCycles) {
            continue;
        }
        if (packet.start && packet.player != 0u) {
            continue; // from before it knew of a console in front of it
        }
        const bool newer = static_cast<int16_t>(packet.sequence - port.sequence) > 0;
        if (port.active && port.seat.id != 0u && (packet.start || newer)) {
            FinishMultiplayer(); // the others have gone on, so nothing more comes for this one
        }
        port.words[packet.player] = packet;
        if (packet.start) {
            port.held = packet;
        }
    }
    if (port.held && now_ >= port.ready) {
        const MultiplayerPacket start = *std::exchange(port.held, std::nullopt);
        port.sequence = start.sequence;
        BeginMultiplayer(port.seat.count, start.cycles);
        port.sent.push_back(*port.words[port.seat.id]);
    } else if (port.held) {
        port.held->cycles -= std::min(port.held->cycles, MultiplayerPort::kQuantumCycles);
    }
    UpdateMultiplayer(); // a parent that began alone, or whose state was made during a transfer, begins now
}


void MemoryBus::SyncSerial(core::StateStream& s) {
    if (s.loading()) {
        SetMultiplayerLink(multiplayer_.link); // another moment, with another clock
    }
    if (s.version() >= 15u) {
        s.Value(serial_event_);
        s.Require(serial_event_ == kNever || (serial_event_ >= now_ && serial_event_ - now_ <= 32u * 64u + kSerialDelay));
        return;
    }
    // The registers used to keep whatever was written. Nothing was ever under way.
    serial_event_ = kNever;
    if (s.ok()) {
        // SIOCNT first: its mode decides what the others may hold.
        for (const uint32_t address : {kSioCntAddress, kRcntAddress, kData32Address, kData32Address + 2u, 0x04000124u, 0x04000126u,
                 kData8Address, kJoyCntAddress, 0x04000150u, 0x04000152u, 0x04000154u, 0x04000156u, kJoyStatAddress}) {
            const uint16_t value = Io16(address);
            WriteIo16Direct(address, 0u);
            WriteSerial(address, value);
        }
    }
}

} // namespace emugbds::ingba
