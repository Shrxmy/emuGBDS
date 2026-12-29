#pragma once

// The two cartridge sensors that feel how the console moves (GBATEK "GBA Cart Gyro Sensor", "GBA Cart Tilt Sensor").
// The player's own input is not part of a state, like a held button; a reading already taken is.

#include <algorithm>
#include <cstdint>

namespace emugbds::ingba {

// WarioWare: Twisted! (game codes R...): how fast the console turns around the axis through the screen, from a serial
// 12-bit converter on the GPIO pins. Bit 0 starts a reading, bit 1 is the clock, bit 2 the data, highest bit first behind
// four zeros. Bit 3 runs the rumble motor.
class GyroSensor {
public:
    static constexpr uint8_t kStart = 1u << 0;
    static constexpr uint8_t kClock = 1u << 1;
    static constexpr uint8_t kData = 1u << 2;

    void WritePins(uint8_t pins) noexcept {
        if ((pins & kStart) != 0u) {
            shift_ = static_cast<uint16_t>(kStill + turn_ * kFastest / 100);
        } else if ((pins_ & kClock) != 0u && (pins & kClock) == 0u) {
            shift_ = static_cast<uint16_t>(shift_ << 1u);
        }
        pins_ = pins;
    }
    bool data() const noexcept { return (shift_ >> 15u) != 0u; }
    // -100 to 100 % of a jerk as fast as the sensor can tell, clockwise above 0.
    void set_turn(int32_t percent) noexcept { turn_ = std::clamp(percent, -100, 100); }

    template <typename Stream>
    void SyncState(Stream& s) {
        s.Value(pins_);
        s.Value(shift_);
    }

private:
    static constexpr int32_t kStill = 0x6C0;   // GBATEK's readings
    static constexpr int32_t kFastest = 0x323; // up to 9E3h clockwise, and about as far down

    uint8_t pins_ = 0u;
    uint16_t shift_ = 0u;
    int32_t turn_ = 0;
};

// Yoshi's Universal Gravitation and Koro Koro Puzzle (game codes K...): how far the console leans, through byte registers
// in the upper half of the SRAM area.
class TiltSensor {
public:
    // `offset` counts from E000000h.
    static bool Owns(uint32_t offset) noexcept { return (offset & 0xF000u) == 0x8000u; }

    void Write(uint32_t offset, uint8_t value) noexcept {
        const uint32_t reg = offset & 0xFF00u;
        if (reg == 0x8000u) {
            armed_ = value == 0x55u;
        } else if (reg == 0x8100u && value == 0xAAu && armed_) {
            armed_ = false;
            x_ = static_cast<uint16_t>(kLevelX + tilt_x_ * kSteepest / 100);
            y_ = static_cast<uint16_t>(kLevelY + tilt_y_ * kSteepest / 100);
        }
    }
    uint8_t Read(uint32_t offset) const noexcept {
        switch (offset & 0xFF00u) {
        case 0x8200u: return static_cast<uint8_t>(x_);
        case 0x8300u: return static_cast<uint8_t>(kReady | (x_ >> 8u));
        case 0x8400u: return static_cast<uint8_t>(y_);
        case 0x8500u: return static_cast<uint8_t>(y_ >> 8u);
        default: return 0xFFu;
        }
    }
    // -100 to 100 %: X above 0 is the right side down, Y above 0 the near edge down.
    // shortcut: GBATEK has the range of the readings but not which way each goes; check against a cartridge.
    void set_tilt(int32_t x, int32_t y) noexcept {
        tilt_x_ = std::clamp(x, -100, 100);
        tilt_y_ = std::clamp(y, -100, 100);
    }

    template <typename Stream>
    void SyncState(Stream& s) {
        s.Value(armed_);
        s.Value(x_);
        s.Value(y_);
    }

private:
    static constexpr int32_t kLevelX = 0x392; // GBATEK's readings
    static constexpr int32_t kLevelY = 0x3A0;
    static constexpr int32_t kSteepest = 0xE0;
    static constexpr uint32_t kReady = 0x80u; // a reading is done at once

    bool armed_ = false;
    uint16_t x_ = kLevelX;
    uint16_t y_ = kLevelY;
    int32_t tilt_x_ = 0;
    int32_t tilt_y_ = 0;
};

} // namespace emugbds::ingba
