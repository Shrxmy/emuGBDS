#pragma once

// The light sensor of the Boktai cartridges (GBATEK "GBA Cart Solar Sensor"): a 74LV4040 counter feeds a voltage ramp
// that a comparator holds against a photo diode. On the ROM's GPIO pins, sharing the first two with the clock chip:
// bit 0 counts, bit 1 resets, bit 3 goes high once the ramp has passed the light. The brighter, the sooner.

#include <cstdint>

namespace emugbds::ingba {

class SolarSensor {
public:
    static constexpr uint8_t kClock = 1u << 0;
    static constexpr uint8_t kReset = 1u << 1;
    static constexpr uint8_t kFlag = 1u << 3;

    void WritePins(uint8_t pins) noexcept {
        if ((pins & kReset) != 0u) {
            count_ = 0u; // for as long as it is high
        } else if ((pins_ & kClock) != 0u && (pins & kClock) == 0u) {
            ++count_; // the chip counts falling edges; 8 of its 12 bits are wired
        }
        pins_ = pins;
    }
    bool flag() const noexcept { return count_ > level_; }
    // How much sun the player asks for, 0-100 %.
    void set_sunlight(uint32_t percent) noexcept {
        level_ = static_cast<uint8_t>(kDark - (percent < 100u ? percent : 100u) * (kDark - kBright) / 100u);
    }

    // The light is not part of a state: it is the player's, like a held button.
    template <typename Stream>
    void SyncState(Stream& s) {
        s.Value(pins_);
        s.Value(count_);
    }

private:
    // GBATEK's readings: total darkness, and what fills the games' solar gauge.
    static constexpr uint32_t kDark = 0xE8u;
    static constexpr uint32_t kBright = 0x50u;

    uint8_t pins_ = 0u;
    uint8_t count_ = 0u;
    uint8_t level_ = kDark;
};

} // namespace emugbds::ingba
