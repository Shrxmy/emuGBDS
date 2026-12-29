#include "emugbds/ingb/Timers.h"
#include "emugbds/core/StateStream.h"

namespace emugbds::ingb {

void Timers::Reset() noexcept { *this = Timers{}; }

bool Timers::Signal() const noexcept {
    constexpr unsigned bits[] = {9, 3, 5, 7};
    return (tac_ & 4) != 0 && ((counter_ >> bits[tac_ & 3]) & 1) != 0;
}

void Timers::Increment() noexcept {
    if (reload_delay_ == 0 && !reloaded_ && ++tima_ == 0) {
        reload_delay_ = 4;
    }
}

bool Timers::TickM() noexcept {
    bool irq = false;
    for (unsigned t = 0; t < 4; ++t) {
        reloaded_ = false;
        if (reload_delay_ != 0 && --reload_delay_ == 0) {
            tima_ = tma_;
            reloaded_ = true;
            irq = true;
        }
        const bool old = Signal();
        ++counter_;
        if (old && !Signal()) { Increment(); }
    }
    return irq;
}

uint8_t Timers::Read8(uint16_t address) const noexcept {
    switch (address) {
    case 0xFF04: return static_cast<uint8_t>(counter_ >> 8);
    case 0xFF05: return tima_;
    case 0xFF06: return tma_;
    default: return static_cast<uint8_t>(tac_ | 0xF8);
    }
}

void Timers::Write8(uint16_t address, uint8_t value) noexcept {
    const bool old = Signal();
    switch (address) {
    case 0xFF04: counter_ = 0; break;
    case 0xFF05:
        if (!reloaded_) { tima_ = value; reload_delay_ = 0; }
        return;
    case 0xFF06:
        tma_ = value;
        if (reloaded_) { tima_ = value; }
        return;
    case 0xFF07: tac_ = value & 7; break;
    default: return;
    }
    // DIV and TAC feed the same gate as the running counter, including writes.
    if (old && !Signal()) { Increment(); }
}

void Timers::SyncState(core::StateStream& s) {
    s.Tag("GBTM");
    s.Value(counter_); s.Value(tima_); s.Value(tma_); s.Value(tac_);
    s.Value(reload_delay_); s.Value(reloaded_);
    s.Require(tac_ < 8 && reload_delay_ <= 4);
}

} // namespace emugbds::ingb
