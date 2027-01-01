#pragma once
#include <array>
#include <cstdint>
namespace emugbds::core { class StateStream; }
namespace emugbds::inds {
class DsiI2c {
public:
    DsiI2c() { Reset(); }
    void Reset(bool warm = false);
    bool reset_requested() const noexcept { return reset_requested_; }
    uint8_t boot_flag() const noexcept { return bptwl_[0x70]; }
    uint32_t ReadWord() const noexcept { return data_ | (uint32_t(control_) << 8); }
    void WriteWord(uint32_t value, uint32_t mask);
    bool TakeIrq() noexcept;
    uint64_t transactions() const noexcept { return transactions_; }
    // The picture size of the sensor that drives the camera data bus, 0 x 0 while none does.
    struct CameraOutput { uint32_t width = 0, height = 0; };
    CameraOutput camera_output() const noexcept;
    void SyncState(core::StateStream& s);
private:
    std::array<uint8_t, 128> bptwl_{};
    // Registers of the external [0] and the internal [1] sensor. [2] and [3] only keep the save state layout.
    std::array<uint16_t, 4> camera_index_{};
    std::array<uint16_t, 4> camera_standby_{};
    std::array<uint16_t, 4> camera_pll_{};
    struct Sensor {
        uint16_t misc = 0x0050u;        // RESET_AND_MISC_CONTROL, bit 9 = parallel data on
        uint16_t mcu_address = 0u, mcu_data = 0u;
        std::array<uint16_t, 4> size{800u, 600u, 1600u, 1200u}; // MODE_OUTPUT_WIDTH_A, HEIGHT_A, WIDTH_B, HEIGHT_B
        bool capture = false;           // SEQ: context B (capture) instead of A (preview)
    };
    std::array<Sensor, 2> sensors_{};
    uint8_t data_ = 0, control_ = 0, device_ = 0, index_bytes_ = 0, index_ = 0;
    bool active_ = false, irq_ = false;
    bool reset_requested_ = false;
    uint64_t transactions_ = 0;
};
} // namespace emugbds::inds
