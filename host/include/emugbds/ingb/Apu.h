#pragma once

#include <array>
#include <cstdint>
#include <vector>

namespace emugbds::core { class StateStream; }
namespace emugbds::ingb {

class Apu {
public:
    void Reset();
    uint8_t Read8(uint16_t address) const noexcept;
    void Write8(uint16_t address, uint8_t value) noexcept;
    void TickDot();
    const std::vector<int16_t>& samples() const noexcept { return samples_; }
    void ClearSamples() noexcept { samples_.clear(); }
    void SyncState(core::StateStream& s);

private:
    struct Channel {
        uint32_t timer = 0;
        uint16_t length = 0;
        uint8_t position = 0, volume = 0, envelope = 0;
        bool on = false;
    };
    unsigned Period(unsigned ch) const noexcept;
    unsigned Frequency(unsigned ch) const noexcept;
    bool Dac(unsigned ch) const noexcept;
    void Trigger(unsigned ch) noexcept;
    void Sequence() noexcept;
    unsigned Sweep() noexcept;
    int Output(unsigned ch) const noexcept;
    std::array<uint8_t, 23> registers_{};
    std::array<uint8_t, 16> wave_{};
    std::array<Channel, 4> channels_{};
    std::vector<int16_t> samples_;
    std::array<int32_t, 2> sum_{}, dc_input_{}, dc_output_{};
    uint16_t sequencer_clock_ = 0, lfsr_ = 0x7FFF, sweep_frequency_ = 0;
    uint8_t sequencer_step_ = 0, sample_clock_ = 0, sweep_clock_ = 0;
    bool powered_ = false, sweep_enabled_ = false, sweep_negated_ = false;
};

} // namespace emugbds::ingb
