#include "emugbds/core/StateStream.h"
#include "emugbds/ingba/MemoryBus.h"
#include "emugbds/ingba/MemoryConstants.h"

// The serial port of a GBA with nothing plugged in (GBATEK "GBA Communication Ports"; what each register reads in each mode is
// from the values mGBA's test suite was given by a console). Lines nobody drives are high. A transfer with the GBA's own clock
// goes through and brings in ones; one that waits for another console's clock never ends, and neither does multi-player mode.
// shortcut: UART mode sends nothing and stays ready.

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

enum : uint32_t { kNormal8, kNormal32, kMultiplayer, kUart };
uint32_t Mode(uint32_t siocnt) noexcept {
    return (siocnt >> 12u) & 3u;
}

} // namespace

uint16_t MemoryBus::ReadSerial(uint32_t address) const noexcept {
    const uint32_t siocnt = Io16(kSioCntAddress);
    switch (address) {
    case kSioCntAddress:
        return static_cast<uint16_t>(siocnt | (Mode(siocnt) == kUart ? 0x20u : Mode(siocnt) == kMultiplayer ? 0x0Cu : 0x04u));
    case kRcntAddress: {
        const uint32_t rcnt = Io16(kRcntAddress);
        uint32_t lines = 0x0Fu; // SC, SD, SI, SO
        if ((rcnt & kRcntNotSio) != 0u) {
            lines = (rcnt & kRcntJoyBus) != 0u ? 0x0Cu : (rcnt | ~(rcnt >> 4u)) & 0x0Fu; // an input reads its pull-up
        } else if (Mode(siocnt) <= kNormal32) {
            lines = 0x05u | (siocnt & kSioIdleOutput);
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


void MemoryBus::SyncSerial(core::StateStream& s) {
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
