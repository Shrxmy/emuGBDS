#pragma once

#include <cstdint>

namespace emugbds::core { class StateStream; }
namespace emugbds::ingb {
class MemoryBus;

class Sm83Cpu {
public:
    uint8_t a = 0, f = 0, b = 0, c = 0, d = 0, e = 0, h = 0, l = 0;
    uint16_t sp = 0, pc = 0;
    bool ime = false;

    void Reset() noexcept { *this = Sm83Cpu{}; }
    // Executes one instruction, interrupt entry, or halted idle M-cycle.
    unsigned Step(MemoryBus& bus);
    bool halted() const noexcept { return halted_; }
    bool stopped() const noexcept { return stopped_; }
    bool locked() const noexcept { return locked_; }
    void SyncState(core::StateStream& s);

private:
    uint16_t Pair(unsigned index) const noexcept;
    void SetPair(unsigned index, uint16_t value) noexcept;
    uint8_t ReadReg(MemoryBus& bus, unsigned index);
    void WriteReg(MemoryBus& bus, unsigned index, uint8_t value);
    uint8_t Fetch(MemoryBus& bus);
    uint16_t Fetch16(MemoryBus& bus);
    void Push(MemoryBus& bus, uint16_t value);
    uint16_t Pop(MemoryBus& bus);
    bool Condition(unsigned index) const noexcept;
    void Alu(unsigned operation, uint8_t value) noexcept;
    uint8_t Rotate(unsigned operation, uint8_t value) noexcept;
    void Execute(MemoryBus& bus, uint8_t opcode);
    uint8_t ime_delay_ = 0;
    bool halted_ = false, stopped_ = false, halt_bug_ = false, locked_ = false;
};

} // namespace emugbds::ingb
