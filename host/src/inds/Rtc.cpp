#include "emugbds/inds/Rtc.h"

#include "emugbds/core/StateStream.h"

#include <algorithm>

namespace emugbds::inds {
namespace {

constexpr uint16_t kData = 1u << 0;
constexpr uint16_t kClock = 1u << 1;
constexpr uint16_t kSelect = 1u << 2;
constexpr uint16_t kDataWrite = 1u << 4;
constexpr uint8_t kReset = 1u << 0;
constexpr uint8_t k24Hour = 1u << 1;
constexpr uint8_t kPm = 1u << 6;         // hour register
constexpr uint8_t kAlarm1Mode = 1u << 2; // Status 2: the INT1 parameter is the 3-byte alarm, not the frequency
constexpr uint8_t kInt1Flag = 1u << 4;   // Status 1
constexpr uint8_t kInt2Flag = 1u << 5;
constexpr uint8_t kInt1Mode = 0x0Fu;     // Status 2
constexpr uint8_t kOutput32k = 1u << 3;
constexpr uint8_t kAlarm2On = 1u << 6;
constexpr uint32_t kTick = 261828u;      // 1/128 s
constexpr uint32_t kFastTick = 511u;     // half a cycle of 32 kHz
constexpr int64_t kWeek = 7 * 24 * 60;   // in minutes: alarms repeat after that

enum : uint8_t { kMinuteEdge = 2u, kMinuteHalf = 3u, kAlarm = 4u, kMinutePulse = 7u };

// The frequency modes and the minute's edge do not look at the alarm bit (data sheet, table 10).
uint8_t Int1Mode(uint8_t status2) noexcept {
    const uint8_t mode = status2 & 7u;
    return (mode & 3u) == 1u || (mode & 3u) == 2u ? mode & 3u : mode;
}

uint8_t ReverseBits(uint8_t value) noexcept {
    uint8_t reversed = 0u;
    for (int i = 0; i < 8; ++i) {
        reversed = static_cast<uint8_t>((reversed << 1u) | ((value >> i) & 1u));
    }
    return reversed;
}

} // namespace

// Only the console's side starts over. The chip runs on its battery, with its alarms and an /INT that may be low.
void Rtc::Reset() noexcept {
    lines_ = 0u;
    data_out_ = false;
    selected_ = false;
    bit_index_ = 0u;
    byte_index_ = 0u;
    shift_ = 0u;
    register_ = Register::None;
    reading_ = false;
    fell_ = false;
    status1_ |= k24Hour; // as the firmware leaves it
}


uint16_t Rtc::Read() const noexcept {
    if ((lines_ & kDataWrite) != 0u) {
        return lines_;
    }
    return static_cast<uint16_t>((lines_ & ~kData) | (data_out_ ? kData : 0u)); // SIO is an input: read the RTC
}


void Rtc::Write(uint16_t value, uint16_t mask) noexcept {
    const uint16_t old_lines = lines_;
    lines_ = static_cast<uint16_t>((lines_ & ~mask) | (value & mask));
    if ((lines_ & kSelect) == 0u) {
        selected_ = false;
        return;
    }
    if (!selected_) {
        selected_ = true; // CS rising edge starts a new command.
        bit_index_ = 0u;
        byte_index_ = 0u;
        shift_ = 0u;
        register_ = Register::None;
        reading_ = false;
        return;
    }
    const bool old_clock = (old_lines & kClock) != 0u;
    const bool clock = (lines_ & kClock) != 0u;
    if (old_clock && !clock && reading_) {
        // Falling edge: the RTC drives the next parameter bit, read after the rising edge.
        const uint8_t* byte = ParameterByte(byte_index_ - 1u);
        data_out_ = byte != nullptr && ((*byte >> bit_index_) & 1u) != 0u;
    } else if (!old_clock && clock) {
        ClockIn((lines_ & kData) != 0u);
    }
}


bool Rtc::InterruptsOn() const noexcept {
    return (status2_ & (kInt1Mode | kAlarm2On)) != 0u;
}


uint32_t Rtc::TickCycles() const noexcept {
    return (status2_ & kOutput32k) != 0u ? kFastTick : kTick;
}


void Rtc::StartInterrupts() noexcept {
    const bool on = InterruptsOn();
    if (!on || cycles_left_ == 0u || cycles_left_ > TickCycles()) {
        cycles_left_ = on ? TickCycles() : 0u;
        tick_ = 0u;
    }
    seen_ = on ? clock_.Seconds() : 0;
    RefreshInterrupt();
}


// Low stays low until the program turns the interrupt off.
void Rtc::WriteStatus2(uint8_t value) noexcept {
    if (((status2_ ^ value) & kInt1Mode) != 0u) {
        held_[0] = pulse_ = false;
    }
    held_[1] = held_[1] && (value & kAlarm2On) != 0u;
    const bool restart = ((status2_ ^ value) & (kInt1Mode | kAlarm2On)) != 0u;
    status2_ = value;
    if (restart) {
        StartInterrupts();
    }
}


void Rtc::Advance(uint32_t cycles) noexcept {
    if (!running()) {
        return;
    }
    for (; cycles >= cycles_left_; cycles_left_ = TickCycles()) {
        cycles -= cycles_left_;
        tick_ = static_cast<uint8_t>((tick_ + 1u) & 0x7Fu);
        pulse_ = false;
        const int64_t now = clock_.Seconds();
        // The PC's clock may have gone on without the console: a state from last night, a paused game. The battery did not stop.
        for (int64_t minute = std::max(seen_ / 60, now / 60 - kWeek) + 1; minute <= now / 60; ++minute) {
            MinuteCarry(minute * 60);
        }
        seen_ = now;
        RefreshInterrupt();
    }
    cycles_left_ -= cycles;
}


void Rtc::MinuteCarry(int64_t seconds) noexcept {
    const uint8_t mode = Int1Mode(status2_);
    if (mode == kAlarm && (status2_ & kOutput32k) == 0u && AlarmMatches(alarm1_, seconds)) {
        held_[0] = true;
        status1_ |= kInt1Flag;
    } else if (mode == kMinuteEdge || mode == kMinuteHalf) {
        held_[0] = true;
    }
    pulse_ = mode == kMinutePulse;
    if ((status2_ & kAlarm2On) != 0u && AlarmMatches(alarm2_, seconds)) {
        held_[1] = true;
        status1_ |= kInt2Flag;
    }
}


// Day of the week, hour and minute; bit 7 of each says whether it counts. The hour's PM flag has to be right in 24-hour mode too.
bool Rtc::AlarmMatches(const std::array<uint8_t, 3>& alarm, int64_t seconds) const noexcept {
    const core::SettableClock::Registers time = clock_.ReadAt(seconds, (status1_ & k24Hour) != 0u, kPm);
    for (size_t i = 0u; i < alarm.size(); ++i) {
        if ((alarm[i] & 0x80u) != 0u && ((alarm[i] ^ time[3u + i]) & (i == 0u ? 0x07u : 0x7Fu)) != 0u) {
            return false;
        }
    }
    return true;
}


void Rtc::RefreshInterrupt() noexcept {
    bool low = held_[1];
    if ((status2_ & kOutput32k) != 0u) {
        low = low || (tick_ & 1u) != 0u;
    } else {
        switch (Int1Mode(status2_)) {
        case 1u: // 1, 2, 4, 8 and 16 Hz are bits 6 to 2 of the tick. Low if any of them is: here in the second half of its cycle.
            low = low || (ReverseBits(alarm1_[2]) >> 1u & tick_ & 0x7Cu) != 0u;
            break;
        case kMinuteEdge:
        case kAlarm: low = low || held_[0]; break;
        case kMinuteHalf: low = low || (held_[0] && seen_ % 60 < 30); break;
        case kMinutePulse: low = low || pulse_; break;
        default: break;
        }
    }
    fell_ = fell_ || (low && !interrupt_low_);
    interrupt_low_ = low;
}


void Rtc::ClockIn(bool bit) noexcept {
    // Rising edge: the RTC samples SIO, or (when reading) moves on to the next bit.
    if (bit) {
        shift_ = static_cast<uint8_t>(shift_ | (1u << bit_index_));
    }
    if (++bit_index_ < 8u) {
        return;
    }
    bit_index_ = 0u;
    if (byte_index_ == 0u) {
        StartCommand(shift_);
    } else if (!reading_) {
        StoreParameter(byte_index_ - 1u, shift_);
    }
    ++byte_index_;
    shift_ = 0u;
}


void Rtc::StartCommand(uint8_t command) noexcept {
    if ((command & 0x0Fu) != 0x06u && (command & 0xF0u) == 0x60u) {
        command = ReverseBits(command); // Sent MSB first
    }
    if ((command & 0x0Fu) != 0x06u) {
        register_ = Register::None; // Not a command: the rest of the transfer is ignored.
        return;
    }
    // Command bits 4-6 (LSB-first numbering) select the register.
    static constexpr Register kRegisters[8] = {Register::Status1, Register::Int1, Register::DateTime,
        Register::ClockAdjust, Register::Status2, Register::Alarm2, Register::Time, Register::Free};
    register_ = kRegisters[(command >> 4u) & 7u];
    reading_ = (command & 0x80u) != 0u;
    if (reading_ && (register_ == Register::DateTime || register_ == Register::Time)) {
        date_time_ = clock_.Read((status1_ & k24Hour) != 0u, kPm);
    } else if (reading_ && register_ == Register::Status1) {
        status1_read_ = status1_;
        status1_ &= 0x0Fu; // the flags in it are for one reader
    }
}


void Rtc::StoreParameter(uint32_t index, uint8_t value) noexcept {
    if (register_ == Register::Status1) {
        if ((value & kReset) != 0u) {
            WriteStatus2(0u);
            alarm1_ = {};
            alarm2_ = {};
            clock_adjust_ = 0u;
            free_ = 0u;
            clock_.Reset();
        }
        status1_ = static_cast<uint8_t>(((value & kReset) != 0u ? 0u : status1_ & ~0x0Eu) | (value & 0x0Eu)); // 12/24h and general bits
        return;
    }
    if (register_ == Register::Status2) {
        if (index == 0u) {
            WriteStatus2(value);
        }
        return;
    }
    if (uint8_t* byte = ParameterByte(index)) {
        *byte = value;
        if (byte == &date_time_[6]) { // the chip takes the new time over with its last byte
            clock_.Write(date_time_, register_ == Register::DateTime, (status1_ & k24Hour) != 0u, kPm);
            StartInterrupts();
        }
        if (register_ == Register::Int1) {
            RefreshInterrupt(); // another frequency
        }
    }
}


uint8_t* Rtc::ParameterByte(uint32_t index) noexcept {
    const bool int1_alarm = (status2_ & kAlarm1Mode) != 0u;
    switch (register_) {
    case Register::Status1: return index == 0u ? &status1_read_ : nullptr; // written by StoreParameter itself
    case Register::Status2: return index == 0u ? &status2_ : nullptr;
    case Register::DateTime: return index < 7u ? &date_time_[index] : nullptr;
    case Register::Time: return index < 3u ? &date_time_[4u + index] : nullptr;
    case Register::Int1:
        return int1_alarm ? (index < 3u ? &alarm1_[index] : nullptr) : (index == 0u ? &alarm1_[2] : nullptr);
    case Register::Alarm2: return index < 3u ? &alarm2_[index] : nullptr;
    case Register::ClockAdjust: return index == 0u ? &clock_adjust_ : nullptr;
    case Register::Free: return index == 0u ? &free_ : nullptr;
    default: return nullptr;
    }
}


void Rtc::SyncState(core::StateStream& s) {
    s.Value(lines_);
    s.Value(data_out_);
    s.Value(selected_);
    s.Value(bit_index_);
    s.Require(bit_index_ < 8u);
    s.Value(byte_index_);
    s.Value(shift_);
    s.Value(register_);
    s.Value(reading_);
    s.Value(status1_);
    s.Value(status2_);
    s.Value(date_time_);
    s.Value(alarm1_);
    s.Value(alarm2_);
    s.Value(clock_adjust_);
    s.Value(free_);
    if (s.version() >= 14u) {
        clock_.SyncState(s);
    } else {
        clock_.FollowPc();
    }
    if (s.version() >= 15u) {
        s.Value(seen_);
        s.Value(cycles_left_);
        s.Value(tick_);
        s.Value(status1_read_);
        s.Value(held_[0]);
        s.Value(held_[1]);
        s.Value(pulse_);
        s.Value(interrupt_low_);
        s.Value(fell_);
        s.Require(tick_ < 128u && (InterruptsOn() ? cycles_left_ != 0u && cycles_left_ <= TickCycles() : cycles_left_ == 0u));
    } else {
        held_ = {};
        pulse_ = interrupt_low_ = fell_ = false;
        status1_read_ = reading_ && register_ == Register::Status1 ? status1_ : uint8_t{0u};
        cycles_left_ = 0u;
        StartInterrupts();
        fell_ = false;
    }
}

} // namespace emugbds::inds
