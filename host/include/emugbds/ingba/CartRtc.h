#pragma once

// GBA cartridge real-time clock (Seiko S3511, GBATEK "GBA Cart Real-Time Clock"),
// on the ROM's GPIO pins: bit 0 SCK, bit 1 SIO, bit 2 CS. The serial protocol is
// the DS RTC's (bytes LSB first; MSB-first commands accepted too), with the GBA
// register set: control (24-hour mode, power-off flag), date/time, time, and the
// force-reset and force-IRQ strobes; the alarm and free registers read FFh.
// What the game sets goes to <game>.rtc (see core/SettableClock.h).

#include "emugbds/core/SettableClock.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>

namespace emugbds::core {
class StateStream;
}

namespace emugbds::ingba {

class CartRtc {
public:
    // Saves or loads this part of a save state (see core/StateStream.h).
    void SyncState(core::StateStream& s);
    static constexpr uint8_t kSck = 1u << 0;
    static constexpr uint8_t kSio = 1u << 1;
    static constexpr uint8_t kCs = 1u << 2;

    // A chip whose battery kept what is in `path`, or a new one that shows the host's time.
    void Load(const std::filesystem::path& path);
    // Writes the file if the game has set the clock.
    bool Flush(std::string& error);
    void DetachFile() noexcept { clock_.DetachFile(); }
    bool changed() const noexcept { return clock_.changed(); }
    // The GPIO data bits as the GBA drives them.
    void WritePins(uint8_t pins) noexcept;
    // SIO as driven by the RTC (meaningful while the GBA reads it).
    bool sio() const noexcept { return sio_out_; }
    // Whether the cartridge interrupt has come since the last call. Once a frame is enough: the clock counts seconds.
    bool ConsumeInterrupt() noexcept;

private:
    enum class Register : uint8_t { ForceReset, Control, DateTime, Time, ForceIrq, Unused, None };

    void ClockIn(bool bit) noexcept;
    void StartCommand(uint8_t command) noexcept;
    uint8_t ParameterByte(uint32_t index) const noexcept;
    void StoreParameter(uint32_t index, uint8_t value) noexcept;

    uint8_t pins_ = 0;
    bool sio_out_ = false;
    bool selected_ = false;
    uint32_t bit_index_ = 0;
    uint32_t byte_index_ = 0; // 0 = command byte, then parameters
    uint8_t shift_ = 0;
    Register register_ = Register::None;
    bool reading_ = false;
    uint8_t control_ = 0x40u; // 24-hour mode, power-off flag clear: a cartridge with a good battery
    core::SettableClock clock_;
    bool interrupt_low_ = false; // the chip's own interrupt pin; the cartridge inverts it
    bool interrupt_ = false;
    core::SettableClock::Registers date_time_{}; // as last read or written
};

} // namespace emugbds::ingba
