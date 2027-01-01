#pragma once

#include <cstdint>

namespace emugbds::core { class StateStream; }

namespace emugbds::inds {

// Slot-2 latch and its ADNS-2030 optical sensor (GBATEK "DS Cart Slider with Rumble").
class SlideController {
public:
    void Move(int x, int y) noexcept;
    void Write(uint16_t pins) noexcept;
    uint16_t Read(uint32_t address) const noexcept;
    bool rumble_active() const noexcept { return (pins_ & 0x0100u) != 0u; }
    void SyncState(core::StateStream& s);

private:
    uint8_t ReadSensor(uint8_t index) noexcept;
    void WriteSensor(uint8_t index, uint8_t data) noexcept;
    void ResetSensor() noexcept;

    uint16_t pins_ = 0;
    int16_t x_ = 0;
    int16_t y_ = 0;
    uint8_t overflow_ = 0;
    uint8_t config_ = 0;
    uint16_t period_ = 0;
    uint8_t command_ = 0;
    uint8_t data_ = 0;
    uint8_t bits_ = 0;
};

} // namespace emugbds::inds
