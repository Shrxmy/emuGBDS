#include "emugbds/ingba/CartRtc.h"

#include "emugbds/core/StateStream.h"

namespace emugbds::ingba {
namespace {

constexpr uint8_t k24Hour = 1u << 6;          // control register
constexpr uint8_t kControlWritable = 0x6Au;   // bits 1, 3, 5, 6 (bit 7, power-off, is read-only)
constexpr uint8_t kMinuteInterrupt = 1u << 3; // control register: low for the first 30 seconds of each minute
constexpr uint8_t kPm = 1u << 7;              // hour register (bit 6 on the DS)

uint8_t ReverseBits(uint8_t value) noexcept {
    uint8_t reversed = 0u;
    for (int i = 0; i < 8; ++i) {
        reversed = static_cast<uint8_t>((reversed << 1u) | ((value >> i) & 1u));
    }
    return reversed;
}

} // namespace

void CartRtc::Load(const std::filesystem::path& path) {
    *this = CartRtc{};
    control_ = clock_.Load(path, control_) & kControlWritable;
}


bool CartRtc::Flush(std::string& error) {
    return clock_.Flush(error, control_);
}


bool CartRtc::ConsumeInterrupt() noexcept {
    // The console takes the falling edge of its pin, and the cartridge inverts the chip's: the interrupt comes when that rises.
    const bool low = (control_ & kMinuteInterrupt) != 0u && clock_.Now().tm_sec < 30;
    const bool taken = interrupt_ || (interrupt_low_ && !low);
    interrupt_low_ = low;
    interrupt_ = false;
    return taken;
}


void CartRtc::WritePins(uint8_t pins) noexcept {
    const uint8_t old_pins = pins_;
    pins_ = pins;
    if ((pins & kCs) == 0u) {
        selected_ = false;
        return;
    }
    if (!selected_) {
        selected_ = true; // CS rising edge starts a new command
        bit_index_ = 0u;
        byte_index_ = 0u;
        shift_ = 0u;
        register_ = Register::None;
        reading_ = false;
        return;
    }
    const bool old_clock = (old_pins & kSck) != 0u;
    const bool clock = (pins & kSck) != 0u;
    if (old_clock && !clock && reading_) {
        // Falling edge: the RTC drives the next parameter bit, read after the rising edge.
        sio_out_ = ((ParameterByte(byte_index_ - 1u) >> bit_index_) & 1u) != 0u;
    } else if (!old_clock && clock) {
        ClockIn((pins & kSio) != 0u);
    }
}


void CartRtc::ClockIn(bool bit) noexcept {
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


void CartRtc::StartCommand(uint8_t command) noexcept {
    if ((command & 0x0Fu) != 0x06u && (command & 0xF0u) == 0x60u) {
        command = ReverseBits(command); // sent MSB first
    }
    if ((command & 0x0Fu) != 0x06u) {
        register_ = Register::None; // not a command: the rest of the transfer is ignored
        return;
    }
    // Command bits 4-6 (LSB-first numbering), in the DS RTC's order: GBATEK maps DS stat1 to force
    // reset, stat2 to control, and clkadjust to force IRQ; alarm1, alarm2 and free read FFh.
    static constexpr Register kRegisters[8] = {Register::ForceReset, Register::Unused, Register::DateTime,
        Register::ForceIrq, Register::Control, Register::Unused, Register::Time, Register::Unused};
    register_ = kRegisters[(command >> 4u) & 7u];
    reading_ = (command & 0x80u) != 0u;
    if (register_ == Register::ForceReset) {
        control_ = 0u; // strobed by any access, a read too
        clock_.Reset();
    } else if (register_ == Register::ForceIrq) {
        interrupt_ = true; // low for a moment, whatever was there before
    } else if (reading_ && (register_ == Register::DateTime || register_ == Register::Time)) {
        date_time_ = clock_.Read((control_ & k24Hour) != 0u, kPm);
    }
}


uint8_t CartRtc::ParameterByte(uint32_t index) const noexcept {
    switch (register_) {
    case Register::Control: return index == 0u ? control_ : 0xFFu;
    case Register::DateTime: return index < 7u ? date_time_[index] : 0xFFu;
    case Register::Time: return index < 3u ? date_time_[4u + index] : 0xFFu;
    default: return 0xFFu;
    }
}


void CartRtc::StoreParameter(uint32_t index, uint8_t value) noexcept {
    if (register_ == Register::Control && index == 0u) {
        const uint8_t control = static_cast<uint8_t>((control_ & ~kControlWritable) | (value & kControlWritable));
        if (control != control_) {
            clock_.MarkChanged();
        }
        control_ = control;
        return;
    }
    const uint32_t first = register_ == Register::DateTime ? 0u : register_ == Register::Time ? 4u : 7u;
    if (first + index >= date_time_.size()) {
        return;
    }
    date_time_[first + index] = value;
    if (first + index == 6u) { // the chip takes the new time over with its last byte
        clock_.Write(date_time_, first == 0u, (control_ & k24Hour) != 0u, kPm);
    }
}


void CartRtc::SyncState(core::StateStream& s) {
    s.Tag("CRTC");
    s.Value(pins_);
    s.Value(sio_out_);
    s.Value(selected_);
    s.Value(bit_index_);
    s.Require(bit_index_ < 8u);
    s.Value(byte_index_);
    s.Value(shift_);
    s.Value(register_);
    s.Value(reading_);
    s.Value(control_);
    s.Value(date_time_);
    if (s.version() >= 13u) {
        clock_.SyncState(s);
        s.Value(interrupt_low_);
        s.Value(interrupt_);
    } else {
        clock_.FollowPc();
        interrupt_low_ = interrupt_ = false;
    }
}

} // namespace emugbds::ingba
