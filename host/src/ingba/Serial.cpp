#include "emugbds/core/StateStream.h"
#include "emugbds/ingba/MemoryBus.h"
#include "emugbds/ingba/MemoryConstants.h"

#include <algorithm>
#include <utility>

// Original clean-room serial implementation, from GBATEK "GBA Communication Ports" and "GBA Wireless Adapter".
// The existing unplugged register masks/timings are retained. Connected transfers run in bounded transport quanta.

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
        if (Mode(siocnt) == kUart && multiplayer_.link != nullptr) {
            const uint16_t status = static_cast<uint16_t>(siocnt | (serial_.uart_rx.empty() ? 0x20u : 0u) |
                (serial_.uart_tx.size() >= ((siocnt & 0x100u) != 0u ? 5u : 1u) ? 0x10u : 0u) |
                (serial_.uart_error ? 0x40u : 0u));
            serial_.uart_error = false;
            return status;
        }
        if (Mode(siocnt) == kNormal32 && serial_.rfu.attached) {
            return static_cast<uint16_t>(siocnt | ((siocnt & kSioIdleOutput) != 0u ? kSioChild : 0u));
        }
        if (Mode(siocnt) <= kNormal32 && InLinkedSerial() && multiplayer_.connected()) {
            return static_cast<uint16_t>(siocnt | (serial_.peer_ready ? 0u : kSioChild));
        }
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
            lines = 0x01u | (siocnt & kSioIdleOutput) | (multiplayer_.connected() && serial_.peer_ready ? 0u : 4u);
        } else if (InMultiplayer() && multiplayer_.connected() && multiplayer_.seat.id == 0u) {
            lines = 0x0Bu; // the parent's end of the cable holds SI low
        }
        return static_cast<uint16_t>((rcnt & ~0x0Fu) | lines);
    }
    case kData8Address:
        if (Mode(siocnt) == kUart && multiplayer_.link != nullptr) {
            if (serial_.uart_rx.empty()) return 0u;
            const uint8_t value = serial_.uart_rx.front();
            serial_.uart_rx.pop_front();
            return value;
        }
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
        serial_.enabled = true;
        break;
    case kData8Address:
        stored = value;
        if (Mode(before) == kUart && multiplayer_.link != nullptr && (Io16(kRcntAddress) & kRcntNotSio) == 0u) {
            const size_t capacity = (before & 0x100u) != 0u ? 5u : 1u; // shift register plus four FIFO entries
            if (serial_.uart_tx.size() < capacity) serial_.uart_tx.push_back(static_cast<uint8_t>(value));
            StartUart();
        }
        break;
    case kRcntAddress: {
        stored = value & 0xC1FFu;
        auto& rfu = serial_.rfu;
        if (multiplayer_.link != nullptr || rfu.selected) {
            constexpr uint16_t wake[] = {0x8000u, 0x80A0u, 0x80A2u, 0x80A0u};
            if (stored == wake[rfu.wake]) ++rfu.wake;
            else rfu.wake = stored == wake[0] ? 1u : 0u;
            if (rfu.wake == 4u) {
                const bool selected = rfu.selected;
                rfu = {};
                rfu.selected = selected;
                rfu.attached = true;
            }
        }
        break;
    }
    case kJoyCntAddress: stored = value & 0x40u; break;
    case kJoyStatAddress: stored = value & 0x30u; break;
    default: break;
    }
    WriteIo16Direct(address, static_cast<uint16_t>(stored));
    if (address != kSioCntAddress && address != kRcntAddress) {
        return;
    }
    if (Mode(before) != Mode(Io16(kSioCntAddress)) || (Io16(kRcntAddress) & kRcntNotSio) != 0u) {
        serial_.active = false;
        serial_.incoming.reset();
        serial_.uart_tx.clear();
        serial_.uart_rx.clear();
        serial_.uart_error = false;
        serial_.peer_ready = false;
        serial_event_ = kNever;
        multiplayer_.sent.clear();
    }
    UpdateMultiplayer();
    const uint32_t siocnt = Io16(kSioCntAddress);
    if (Mode(siocnt) == kUart && multiplayer_.link != nullptr) {
        if ((siocnt & 0x400u) == 0u) serial_event_ = kNever;
        if ((siocnt & 0x100u) == 0u && address == kSioCntAddress) {
            serial_.uart_rx.clear();
            if (serial_.uart_tx.size() > 1u) serial_.uart_tx.erase(serial_.uart_tx.begin() + 1, serial_.uart_tx.end());
        }
        StartUart();
        RefreshNextEvent();
        return;
    }
    const bool adapter = Mode(siocnt) == kNormal32 && serial_.rfu.attached;
    const bool sends = (siocnt & (kSioStart | kSioInternalClock)) == (kSioStart | kSioInternalClock) && Mode(siocnt) <= kNormal32 &&
        (Io16(kRcntAddress) & kRcntNotSio) == 0u;
    const bool adapter_sends = adapter && (siocnt & kSioStart) != 0u && (Io16(kRcntAddress) & kRcntNotSio) == 0u;
    if (!sends && !adapter_sends) {
        serial_event_ = kNever;
        if ((siocnt & kSioStart) == 0u) serial_.active = false;
    } else if (address == kSioCntAddress && (before & kSioStart) == 0u) {
        serial_event_ = now_ + (Mode(siocnt) == kNormal32 ? 32u : 8u) * ((siocnt & kSioFastClock) != 0u ? 8u : 64u) + kSerialDelay;
        serial_.outgoing = Mode(siocnt) == kNormal32 ? Io16(kData32Address) | (uint32_t{Io16(kData32Address + 2u)} << 16u) : Io16(kData8Address) & 0xFFu;
        serial_.incoming.reset();
        serial_.active = true;
        serial_.deadline = now_ + kAnswerQuanta * MultiplayerPort::kQuantumCycles;
        ++serial_.sequence;
    }
    RefreshNextEvent();
}


void MemoryBus::FinishSerial() noexcept {
    serial_event_ = kNever;
    const uint32_t siocnt = Io16(kSioCntAddress);
    if (Mode(siocnt) == kUart) {
        if (!serial_.uart_tx.empty()) {
            MultiplayerPacket p{};
            p.kind = SerialPacketKind::Uart;
            p.value = serial_.uart_tx.front() & ((siocnt & 0x80u) != 0u ? 0xFFu : 0x7Fu);
            multiplayer_.sent.push_back(std::move(p));
            serial_.uart_tx.pop_front();
            if ((siocnt & kSioIrq) != 0u) SetInterruptRequest(kSerialInterrupt);
        }
        StartUart();
        return;
    }
    const bool adapter = Mode(siocnt) == kNormal32 && serial_.rfu.attached;
    const bool discovering = multiplayer_.link != nullptr &&
        now_ < serial_.deadline - (kAnswerQuanta - 2u) * MultiplayerPort::kQuantumCycles;
    if (!adapter && serial_.active && (multiplayer_.connected() || discovering) && !serial_.incoming && now_ < serial_.deadline) {
        serial_event_ = std::min(serial_.deadline, now_ + MultiplayerPort::kQuantumCycles);
        return;
    }
    const uint32_t received = adapter ? TransferRfu(serial_.outgoing) : serial_.incoming.value_or(0xFFFFFFFFu);
    serial_.active = false;
    if (Mode(siocnt) == kNormal32) {
        WriteIo32Direct(kData32Address, received);
    } else {
        WriteIo16Direct(kData8Address, static_cast<uint16_t>((Io16(kData8Address) & 0xFF00u) | (received & 0xFFu)));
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
    const bool selected = serial_.rfu.selected;
    const bool attached = selected || (link != nullptr && serial_.rfu.attached);
    const uint16_t sequence = static_cast<uint16_t>(serial_.sequence + 1u);
    serial_ = {};
    serial_.enabled = Io16(kSioCntAddress) != 0u;
    serial_.sequence = sequence;
    serial_.rfu.selected = selected;
    serial_.rfu.attached = attached;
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
    port.link->SelectMode(static_cast<uint8_t>(Mode(Io16(kSioCntAddress)) == kNormal32 && serial_.rfu.attached ? 4u : Mode(Io16(kSioCntAddress))));
    if (!InMultiplayer()) {
        port.active = port.announce = false; // the next tick unplugs
        if (InLinkedSerial() && port.tick == kNever) port.tick = now_ + MultiplayerPort::kQuantumCycles;
        ScheduleMultiplayer();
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
        WriteIo16Direct(kMultiplayerAddress + i * 2u, i < port.players && port.Has(i) ? static_cast<uint16_t>(port.words[i]->value) : uint16_t{0xFFFFu});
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
    if (InLinkedSerial()) {
        if (now_ >= port.tick) ExchangeLinkedSerial();
        ScheduleMultiplayer();
        return;
    }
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
        // GPIO wake can deliberately wait across several quanta. Going quiet must preserve its partially received sequence.
        port.link->Leave();
        port.tick = kNever;
        port.seat = {};
        port.active = port.announce = false;
        port.words = {};
        port.held.reset();
        port.sent.clear();
        port.received.clear();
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
        if (packet.kind != SerialPacketKind::Multiplayer) continue;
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


bool MemoryBus::InLinkedSerial() const noexcept {
    return multiplayer_.link != nullptr && serial_.enabled && !InMultiplayer() && (Io16(kRcntAddress) & kRcntNotSio) == 0u;
}

void MemoryBus::StartUart() noexcept {
    const uint32_t control = Io16(kSioCntAddress);
    if (Mode(control) != kUart || (control & 0x400u) == 0u || (Io16(kRcntAddress) & kRcntNotSio) != 0u ||
        serial_.uart_tx.empty() || serial_event_ != kNever || ((control & 4u) != 0u && !serial_.peer_ready)) return;
    constexpr uint32_t baud[] = {9600u, 38400u, 57600u, 115200u};
    const uint32_t bits = 9u + ((control >> 7u) & 1u) + ((control >> 9u) & 1u);
    serial_event_ = now_ + bits * 16777216u / baud[control & 3u];
    RefreshNextEvent();
}

void MemoryBus::ExchangeLinkedSerial() {
    auto& port = multiplayer_;
    port.tick = now_ + MultiplayerPort::kQuantumCycles;
    const uint32_t control = Io16(kSioCntAddress);
    if (Mode(control) == kUart || (Mode(control) <= kNormal32 && !serial_.rfu.attached)) {
        MultiplayerPacket status{};
        status.kind = SerialPacketKind::Status;
        status.value = Mode(control) == kUart ? ((control & 0x800u) != 0u &&
            serial_.uart_rx.size() < ((control & 0x100u) != 0u ? 4u : 1u) ? 1u : 0u) : ((control & kSioIdleOutput) == 0u ? 1u : 0u);
        port.sent.push_back(status);
    }
    if (serial_.active && !serial_.incoming && !serial_.rfu.attached && Mode(control) <= kNormal32 && (control & 1u) != 0u) {
        const uint32_t cycles = (Mode(control) == kNormal32 ? 32u : 8u) * ((control & kSioFastClock) != 0u ? 8u : 64u) + kSerialDelay;
        MultiplayerPacket p{true, port.seat.id, serial_.sequence, serial_.outgoing, cycles};
        p.kind = Mode(control) == kNormal32 ? SerialPacketKind::Normal32 : SerialPacketKind::Normal8;
        port.sent.push_back(p);
    }
    auto& rfu = serial_.rfu;
    rfu.id = static_cast<uint16_t>(0x61F1u + (port.seat.slot == 0xFFu ? port.seat.id : port.seat.slot));
    if (rfu.attached && (rfu.hosting || rfu.connected) && now_ >= rfu.broadcast_at) {
        MultiplayerPacket p{};
        p.kind = SerialPacketKind::RfuBroadcast;
        p.value = rfu.id;
        p.start = rfu.hosting;
        p.payload.assign(rfu.broadcast.begin(), rfu.broadcast.end());
        rfu.sent.push_back(std::move(p));
        rfu.broadcast_at = now_ + 32u * MultiplayerPort::kQuantumCycles;
    }
    port.sent.insert(port.sent.end(), rfu.sent.begin(), rfu.sent.end());
    rfu.sent.clear();
    for (auto& p : port.sent) p.player = port.seat.id;
    const auto before = port.seat;
    port.seat = port.link->Exchange(port.sent, port.received);
    port.sent.clear();
    if (!port.connected() || port.seat.id != before.id || port.seat.count < before.count) serial_.normal_received.reset();
    rfu.id = static_cast<uint16_t>(0x61F1u + (port.seat.slot == 0xFFu ? port.seat.id : port.seat.slot));
    for (const auto& p : port.received) {
        if (p.player >= port.seat.count || p.player == port.seat.id || p.payload.size() > 255u) continue;
        if (p.kind >= SerialPacketKind::RfuBroadcast) ReceiveRfu(p);
        else ReceiveLinkedSerial(p);
    }
    for (auto& peer : rfu.peers) {
        if (peer.id != 0u && now_ - peer.seen > 16777216u * 3u) peer = {};
    }
    if (rfu.connected && now_ - rfu.last_air > 16777216u * 3u) {
        rfu.connected = false;
        rfu.remote = 0;
        rfu.inbox.clear();
    }
    if (!port.connected()) serial_.peer_ready = false;
    StartUart();
}

void MemoryBus::ReceiveLinkedSerial(const MultiplayerPacket& p) {
    const uint32_t control = Io16(kSioCntAddress);
    const uint32_t mode = Mode(control);
    if (p.kind == SerialPacketKind::Status) {
        if (mode == kUart || mode <= kNormal32) serial_.peer_ready = p.value == 1u;
        return;
    }
    if (p.kind == SerialPacketKind::Uart) {
        if (mode != kUart || (control & 0x800u) == 0u) return;
        const size_t capacity = (control & 0x100u) != 0u ? 4u : 1u;
        if (serial_.uart_rx.size() < capacity) serial_.uart_rx.push_back(static_cast<uint8_t>(p.value & ((control & 0x80u) != 0u ? 0xFFu : 0x7Fu)));
        else serial_.uart_error = true;
        if ((control & kSioIrq) != 0u) SetInterruptRequest(kSerialInterrupt);
        return;
    }
    if (mode > kNormal32 || serial_.rfu.attached ||
        p.kind != (mode == kNormal32 ? SerialPacketKind::Normal32 : SerialPacketKind::Normal8)) return;
    if (p.start && (control & kSioInternalClock) == 0u && serial_.normal_received) {
        if (p.sequence == *serial_.normal_received) {
            // Retry the answer, without shifting a second word or interrupting again if the first answer was lost.
            MultiplayerPacket reply{false, multiplayer_.seat.id, p.sequence, serial_.outgoing, 0u};
            reply.kind = p.kind;
            multiplayer_.sent.push_back(reply);
            return;
        }
        if (static_cast<int16_t>(p.sequence - *serial_.normal_received) < 0) return;
    }
    if ((control & kSioStart) == 0u) return;
    if (p.start && (control & kSioInternalClock) == 0u && !serial_.active && p.cycles <= 32u * 64u + kSerialDelay) {
        const uint32_t outgoing = mode == kNormal32 ? Io16(kData32Address) | (uint32_t{Io16(kData32Address + 2u)} << 16u) : Io16(kData8Address) & 0xFFu;
        MultiplayerPacket reply{false, multiplayer_.seat.id, p.sequence, outgoing, 0u};
        reply.kind = p.kind;
        multiplayer_.sent.push_back(reply);
        serial_.outgoing = outgoing;
        serial_.normal_received = p.sequence;
        serial_.active = true;
        serial_.incoming = p.value;
        serial_.sequence = p.sequence;
        serial_.deadline = now_ + 32u * 64u + kSerialDelay;
        serial_event_ = now_ + std::max(1u, p.cycles);
    } else if (!p.start && (control & kSioInternalClock) != 0u && serial_.active && p.sequence == serial_.sequence) {
        serial_.incoming = p.value;
        serial_event_ = std::min(serial_event_, now_ + 1u);
    }
}

void MemoryBus::SetWirelessAdapter(bool selected) {
    serial_.rfu = {};
    serial_.rfu.selected = serial_.rfu.attached = selected;
}

uint32_t MemoryBus::TransferRfu(uint32_t word) {
    auto& rfu = serial_.rfu;
    // Each adapter halfword acknowledges the previous GBA halfword. The five login words spell the documented key.
    if (!rfu.logged_in && (word >> 16u) != 0x9966u) {
        constexpr uint16_t key[] = {0x494Eu, 0x544Eu, 0x4E45u, 0x4F44u, 0x8001u};
        const auto low = static_cast<uint16_t>(word);
        if (low == key[0]) rfu.login_index = 0;
        else if (rfu.login_index < 4u && low == key[rfu.login_index + 1u] &&
            static_cast<uint16_t>(word >> 16u) == static_cast<uint16_t>(~key[rfu.login_index])) ++rfu.login_index;
        const uint16_t own = key[rfu.login_index];
        const uint32_t result = (uint32_t{own} << 16u) | static_cast<uint16_t>(~rfu.previous_login);
        rfu.previous_login = low;
        if (rfu.login_index == 4u) rfu.logged_in = true;
        return result;
    }
    if (rfu.parameters_left != 0u) {
        rfu.parameters.push_back(word);
        if (--rfu.parameters_left == 0u) ExecuteRfu();
        return 0x80000000u;
    }
    if (!rfu.response.empty()) {
        const uint32_t result = rfu.response.front();
        rfu.response.pop_front();
        return result;
    }
    if ((word >> 16u) == 0x9966u) {
        rfu.logged_in = true;
        rfu.command = static_cast<uint8_t>(word);
        rfu.parameters_left = static_cast<uint8_t>(word >> 8u);
        rfu.parameters.clear();
        if (rfu.parameters_left == 0u) ExecuteRfu();
    }
    return 0x80000000u;
}

void MemoryBus::ExecuteRfu() {
    auto& rfu = serial_.rfu;
    std::vector<uint32_t> reply;
    uint8_t ack = static_cast<uint8_t>(rfu.command | 0x80u);
    const auto send = [&](SerialPacketKind kind, uint16_t target, const std::vector<uint32_t>& payload) {
        if (rfu.sent.size() >= 64u) return;
        MultiplayerPacket p{};
        p.kind = kind;
        p.value = rfu.id;
        p.cycles = target;
        p.payload = payload;
        rfu.sent.push_back(std::move(p));
    };
    switch (rfu.command) {
    case 0x10u:
        send(SerialPacketKind::RfuDisconnect, rfu.remote, {});
        rfu.hosting = rfu.scanning = rfu.connected = false;
        rfu.remote = 0;
        rfu.peers = {};
        rfu.inbox.clear();
        break;
    case 0x11u: reply.push_back(rfu.connected ? 0xFFu : 0u); break;
    case 0x13u: reply.push_back((uint32_t{rfu.id} << 16u) | (rfu.connected ? 1u : 0u)); break;
    case 0x16u:
        if (rfu.parameters.size() == 6u) std::copy(rfu.parameters.begin(), rfu.parameters.end(), rfu.broadcast.begin());
        else { ack = 0xEEu; reply.push_back(1u); }
        rfu.broadcast_at = 0;
        break;
    case 0x17u: break; // configuration retained by the game's library; transport uses its own bounded scheduling
    case 0x19u: rfu.hosting = true; rfu.broadcast_at = 0; break;
    case 0x18u:
    case 0x1Au:
    case 0x1Bu:
        if (rfu.connected) reply.push_back(rfu.remote);
        break;
    case 0x1Cu: rfu.scanning = true; break;
    case 0x1Du:
    case 0x1Eu:
        for (const auto& peer : rfu.peers) {
            if (peer.id == 0u) continue;
            reply.push_back(peer.id);
            reply.insert(reply.end(), peer.broadcast.begin(), peer.broadcast.end());
        }
        if (rfu.command == 0x1Eu) rfu.scanning = false;
        break;
    case 0x1Fu:
        if (rfu.parameters.size() == 1u) {
            rfu.remote = static_cast<uint16_t>(rfu.parameters[0]);
            rfu.connected = false;
            send(SerialPacketKind::RfuConnect, rfu.remote, {});
        } else { ack = 0xEEu; reply.push_back(1u); }
        break;
    case 0x20u:
    case 0x21u: reply.push_back(rfu.remote | (rfu.connected ? 0u : 0xFF0000u)); break;
    case 0x24u:
    case 0x25u:
    case 0x35u:
        if (rfu.connected && !rfu.parameters.empty()) send(SerialPacketKind::RfuData, rfu.remote, rfu.parameters);
        break;
    case 0x26u:
    case 0x36u:
        if (!rfu.inbox.empty()) {
            reply = std::move(rfu.inbox.front());
            rfu.inbox.pop_front();
        }
        break;
    case 0x27u:
    case 0x37u: break;
    case 0x30u:
    case 0x3Du:
        send(SerialPacketKind::RfuDisconnect, rfu.remote, {});
        rfu.connected = rfu.hosting = rfu.scanning = false;
        rfu.remote = 0;
        rfu.inbox.clear();
        break;
    default: ack = 0xEEu; reply.push_back(1u); break;
    }
    rfu.response.push_back(0x99660000u | (static_cast<uint32_t>(reply.size()) << 8u) | ack);
    for (const auto word : reply) rfu.response.push_back(word);
    // These commands hand the clock to the adapter. Complete the following external-clock transfer with its notification.
    if (rfu.command == 0x25u || rfu.command == 0x27u || rfu.command == 0x35u || rfu.command == 0x37u) {
        rfu.response.push_back(0x99660028u);
    }
}

void MemoryBus::ReceiveRfu(const MultiplayerPacket& p) {
    auto& rfu = serial_.rfu;
    if (!rfu.attached || !rfu.logged_in || p.value > 0xFFFFu || p.value == rfu.id) return;
    const uint16_t id = static_cast<uint16_t>(p.value);
    if (rfu.connected && rfu.remote == id) rfu.last_air = now_;
    if (p.kind == SerialPacketKind::RfuBroadcast && p.start && p.payload.size() == 6u && rfu.scanning) {
        auto peer = std::find_if(rfu.peers.begin(), rfu.peers.end(), [id](const RfuPort::Peer& e) { return e.id == id; });
        if (peer == rfu.peers.end()) peer = std::find_if(rfu.peers.begin(), rfu.peers.end(), [](const RfuPort::Peer& e) { return e.id == 0u; });
        if (peer != rfu.peers.end()) {
            peer->id = id;
            peer->seen = now_;
            std::copy(p.payload.begin(), p.payload.end(), peer->broadcast.begin());
        }
    } else if (p.cycles == rfu.id) {
        if (p.kind == SerialPacketKind::RfuConnect && rfu.hosting && (!rfu.connected || rfu.remote == id)) {
            rfu.connected = true;
            rfu.last_air = now_;
            rfu.remote = id;
            MultiplayerPacket reply{};
            reply.kind = SerialPacketKind::RfuAccept;
            reply.value = rfu.id;
            reply.cycles = id;
            if (rfu.sent.size() < 64u) rfu.sent.push_back(reply);
        } else if (p.kind == SerialPacketKind::RfuAccept && rfu.remote == id) { rfu.connected = true; rfu.last_air = now_; }
        else if (p.kind == SerialPacketKind::RfuData && rfu.connected && rfu.remote == id && !p.payload.empty() && rfu.inbox.size() < 16u) rfu.inbox.push_back(p.payload);
        else if (p.kind == SerialPacketKind::RfuDisconnect && rfu.remote == id) {
            rfu.connected = false;
            rfu.remote = 0;
            rfu.inbox.clear();
        }
    }
}

void MemoryBus::SyncSerial(core::StateStream& s) {
    if (s.loading()) {
        SetMultiplayerLink(multiplayer_.link); // another moment, with another clock
    }
    if (s.version() >= 15u) {
        s.Value(serial_event_);
        s.Require(serial_event_ == kNever || (serial_event_ >= now_ && serial_event_ - now_ <= 20000u));
        // New connection/FIFO state has no on-disk fields, so v22/v23 layouts stay byte-for-byte compatible.
        if (s.loading() && (Mode(Io16(kSioCntAddress)) == kUart || multiplayer_.link != nullptr || serial_.rfu.attached)) {
            serial_event_ = kNever;
            if (Mode(Io16(kSioCntAddress)) <= kNormal32) WriteIo16Direct(kSioCntAddress, static_cast<uint16_t>(Io16(kSioCntAddress) & ~kSioStart));
        }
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
