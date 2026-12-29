#pragma once

#include <cstdint>

namespace emugbds::core { class StateStream; }
namespace emugbds::ingb {

class Timers {
public:
    void Reset() noexcept;
    uint8_t Read8(uint16_t address) const noexcept;
    void Write8(uint16_t address, uint8_t value) noexcept;
    // Returns true when the delayed reload requests the timer interrupt.
    bool TickM() noexcept;
    void SyncState(core::StateStream& s);

private:
    bool Signal() const noexcept;
    void Increment() noexcept;
    uint16_t counter_ = 0;
    uint8_t tima_ = 0, tma_ = 0, tac_ = 0;
    uint8_t reload_delay_ = 0;
    bool reloaded_ = false;
};

} // namespace emugbds::ingb
