#pragma once
#include <array>
#include <cstdint>
namespace emugbds::core { class StateStream; }
namespace emugbds::inds {
class DsiI2c {
public:
    DsiI2c() { Reset(); }
    void Reset();
    uint32_t ReadWord() const noexcept { return data_ | (uint32_t(control_) << 8); }
    void WriteWord(uint32_t value, uint32_t mask);
    bool TakeIrq() noexcept;
    uint64_t transactions() const noexcept { return transactions_; }
    void SyncState(core::StateStream& s);
private:
    std::array<uint8_t, 128> bptwl_{};
    std::array<uint16_t, 4> camera_index_{};
    std::array<uint16_t, 4> camera_standby_{};
    std::array<uint16_t, 4> camera_pll_{};
    uint8_t data_ = 0, control_ = 0, device_ = 0, index_bytes_ = 0, index_ = 0;
    bool active_ = false, irq_ = false;
    uint64_t transactions_ = 0;
};
} // namespace emugbds::inds
