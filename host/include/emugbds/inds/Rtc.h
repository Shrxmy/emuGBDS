#pragma once

// ARM7 real-time clock (Seiko S-35180), bit-banged through 4000138h: CS, /SCK,
// and SIO with per-line directions. Bytes go LSB first; MSB-first commands are
// accepted too. What a program sets, usually the console's own menu, goes to <firmware>.rtc (see core/SettableClock.h).
// Its interrupts (alarms, minutes, frequencies) follow Seiko's S-35190A data sheet, "Interrupts". They pull /INT low, which is
// the SI line of the ARM7's RCNT.
// shortcut: they come on a grid of 1/128 s, and are not in the .rtc file: closing the game forgets them, a console reset does not.

#include "emugbds/core/SettableClock.h"

#include <array>
#include <cstdint>

namespace emugbds::core {
class StateStream;
}

namespace emugbds::inds {

class Rtc {
public:
    void SyncState(core::StateStream& s);
    void Reset() noexcept; // the battery keeps the clock, its alarms and settings
    core::SettableClock& clock() noexcept { return clock_; }
    const core::SettableClock& clock() const noexcept { return clock_; }
    uint16_t Read() const noexcept;
    void Write(uint16_t value, uint16_t mask) noexcept;

    // An interrupt is set up, so time matters. Asked for every slice of a frame.
    bool running() const noexcept { return cycles_left_ != 0u; }
    // Time passes, in ARM7 cycles, also while the console sleeps.
    void Advance(uint32_t cycles) noexcept;
    // Until /INT may change; ~0 while no interrupt is set up.
    uint32_t CyclesUntilEvent() const noexcept { return running() ? cycles_left_ : ~0u; }
    bool interrupt_low() const noexcept { return interrupt_low_; }
    // True once after /INT has gone from high to low.
    bool ConsumeFallingEdge() noexcept {
        const bool fell = fell_;
        fell_ = false;
        return fell;
    }

private:
    enum class Register : uint8_t { Status1, Status2, DateTime, Time, Int1, Alarm2, ClockAdjust, Free, None };

    bool InterruptsOn() const noexcept;
    uint32_t TickCycles() const noexcept;
    void StartInterrupts() noexcept; // after any change of Status 2 or the time
    void WriteStatus2(uint8_t value) noexcept;
    void MinuteCarry(int64_t seconds) noexcept;
    bool AlarmMatches(const std::array<uint8_t, 3>& alarm, int64_t seconds) const noexcept;
    void RefreshInterrupt() noexcept;
    void ClockIn(bool bit) noexcept;
    void StartCommand(uint8_t command) noexcept;
    void StoreParameter(uint32_t index, uint8_t value) noexcept;
    uint8_t* ParameterByte(uint32_t index) noexcept;

    uint16_t lines_ = 0;    // Last written register value (data and direction bits)
    bool data_out_ = false; // SIO as driven by the RTC
    bool selected_ = false;
    uint32_t bit_index_ = 0;
    uint32_t byte_index_ = 0; // 0 = command byte, then parameters
    uint8_t shift_ = 0;
    Register register_ = Register::None;
    bool reading_ = false;

    uint8_t status1_ = 0;
    uint8_t status2_ = 0;
    core::SettableClock::Registers date_time_{}; // as last read or written
    std::array<uint8_t, 3> alarm1_{};    // alarm1_[2] doubles as the INT1 frequency register
    std::array<uint8_t, 3> alarm2_{};
    uint8_t clock_adjust_ = 0;
    uint8_t free_ = 0;
    core::SettableClock clock_;

    int64_t seen_ = 0;            // the clock at the last tick, in seconds; 0 while no interrupt is set up
    uint32_t cycles_left_ = 0;    // of this tick; 0 while no interrupt is set up
    uint8_t tick_ = 0;            // 0-127 within a second; the frequencies are its bits
    uint8_t status1_read_ = 0;    // reading Status 1 clears its flags, so what goes out is a copy
    std::array<bool, 2> held_{};  // INT1, INT2: a minute or an alarm has come since it was turned on
    bool pulse_ = false;          // the short one at a minute's start
    bool interrupt_low_ = false;
    bool fell_ = false;
};

} // namespace emugbds::inds
