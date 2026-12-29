#include "emugbds/ingb/Sm83Cpu.h"
#include "emugbds/ingb/MemoryBus.h"
#include "emugbds/core/StateStream.h"

namespace emugbds::ingb {
namespace {
constexpr uint8_t Z = 0x80, N = 0x40, H = 0x20, C = 0x10;
uint16_t Join(uint8_t hi, uint8_t lo) { return static_cast<uint16_t>((hi << 8) | lo); }
}

uint16_t Sm83Cpu::Pair(unsigned index) const noexcept {
    switch (index) {
    case 0: return Join(b, c);
    case 1: return Join(d, e);
    case 2: return Join(h, l);
    default: return sp;
    }
}

void Sm83Cpu::SetPair(unsigned index, uint16_t value) noexcept {
    const auto hi = static_cast<uint8_t>(value >> 8), lo = static_cast<uint8_t>(value);
    switch (index) {
    case 0: b = hi; c = lo; break;
    case 1: d = hi; e = lo; break;
    case 2: h = hi; l = lo; break;
    default: sp = value; break;
    }
}

uint8_t Sm83Cpu::ReadReg(MemoryBus& bus, unsigned index) {
    switch (index) {
    case 0: return b; case 1: return c; case 2: return d; case 3: return e;
    case 4: return h; case 5: return l; case 6: return bus.CpuRead8(Pair(2)); default: return a;
    }
}

void Sm83Cpu::WriteReg(MemoryBus& bus, unsigned index, uint8_t value) {
    switch (index) {
    case 0: b = value; break; case 1: c = value; break; case 2: d = value; break; case 3: e = value; break;
    case 4: h = value; break; case 5: l = value; break;
    case 6: bus.CpuWrite8(Pair(2), value); break; default: a = value; break;
    }
}

uint8_t Sm83Cpu::Fetch(MemoryBus& bus) { const auto value = bus.CpuRead8(pc); ++pc; return value; }
uint16_t Sm83Cpu::Fetch16(MemoryBus& bus) { const auto lo = Fetch(bus); return Join(Fetch(bus), lo); }
void Sm83Cpu::Push(MemoryBus& bus, uint16_t value) {
    bus.CpuWrite8(--sp, static_cast<uint8_t>(value >> 8)); bus.CpuWrite8(--sp, static_cast<uint8_t>(value));
}
uint16_t Sm83Cpu::Pop(MemoryBus& bus) { const auto lo = bus.CpuRead8(sp++); return Join(bus.CpuRead8(sp++), lo); }

bool Sm83Cpu::Condition(unsigned index) const noexcept {
    switch (index) { case 0: return (f & Z) == 0; case 1: return (f & Z) != 0;
    case 2: return (f & C) == 0; default: return (f & C) != 0; }
}

void Sm83Cpu::Alu(unsigned operation, uint8_t value) noexcept {
    const unsigned carry = (f & C) != 0 ? 1 : 0;
    if (operation <= 3 || operation == 7) {
        const bool subtract = operation == 2 || operation == 3 || operation == 7;
        const unsigned extra = operation == 1 || operation == 3 ? carry : 0;
        const unsigned rhs = value + extra;
        const auto result = static_cast<uint8_t>(subtract ? a - rhs : a + rhs);
        f = static_cast<uint8_t>((result == 0 ? Z : 0) | (subtract ? N : 0) |
            ((subtract ? (a & 15u) < (value & 15u) + extra : (a & 15u) + (value & 15u) + extra > 15) ? H : 0) |
            ((subtract ? a < rhs : a + rhs > 255) ? C : 0));
        if (operation != 7) { a = result; }
    } else {
        if (operation == 4) { a &= value; } else if (operation == 5) { a ^= value; } else { a |= value; }
        f = static_cast<uint8_t>((a == 0 ? Z : 0) | (operation == 4 ? H : 0));
    }
}

uint8_t Sm83Cpu::Rotate(unsigned operation, uint8_t value) noexcept {
    const unsigned carry = (f & C) != 0 ? 1 : 0;
    unsigned out = 0;
    uint8_t result = 0;
    switch (operation) {
    case 0: out = value >> 7; result = static_cast<uint8_t>((value << 1) | out); break;
    case 1: out = value & 1; result = static_cast<uint8_t>((value >> 1) | (out << 7)); break;
    case 2: out = value >> 7; result = static_cast<uint8_t>((value << 1) | carry); break;
    case 3: out = value & 1; result = static_cast<uint8_t>((value >> 1) | (carry << 7)); break;
    case 4: out = value >> 7; result = static_cast<uint8_t>(value << 1); break;
    case 5: out = value & 1; result = static_cast<uint8_t>((value >> 1) | (value & 0x80)); break;
    case 6: result = static_cast<uint8_t>((value << 4) | (value >> 4)); break;
    default: out = value & 1; result = value >> 1; break;
    }
    f = static_cast<uint8_t>((result == 0 ? Z : 0) | (out != 0 ? C : 0));
    return result;
}

unsigned Sm83Cpu::Step(MemoryBus& bus) {
    const auto start = bus.m_cycles();
    if (locked_) { bus.TickM(); return 1; }
    if (stopped_) {
        // STOP freezes the system clock; a joypad edge resumes it.
        if ((bus.Read8(0xFF0F) & 0x10) == 0) { return 0; }
        stopped_ = false;
    }
    const auto pending = bus.PendingInterrupts();
    if (pending != 0) { halted_ = false; }
    if (ime && pending != 0) {
        unsigned bit = 0; while ((pending & (1u << bit)) == 0) { ++bit; }
        ime = false; ime_delay_ = 0; halt_bug_ = false;
        bus.AcknowledgeInterrupt(bit);
        bus.TickM(); bus.TickM(); Push(bus, pc); bus.TickM();
        pc = static_cast<uint16_t>(0x40 + bit * 8);
    } else if (halted_) { bus.TickM(); }
    else {
        const auto opcode = bus.CpuRead8(pc);
        if (halt_bug_) { halt_bug_ = false; } else { ++pc; }
        Execute(bus, opcode);
        if (ime_delay_ != 0 && --ime_delay_ == 0) { ime = true; }
    }
    f &= 0xF0;
    return static_cast<unsigned>(bus.m_cycles() - start);
}

void Sm83Cpu::Execute(MemoryBus& bus, uint8_t opcode) {
    const unsigned x = opcode >> 6, y = (opcode >> 3) & 7, z = opcode & 7;
    const unsigned p = y >> 1, q = y & 1;
    if (x == 1) {
        if (opcode == 0x76) {
            if (!ime && bus.PendingInterrupts() != 0) { halt_bug_ = true; }
            else { halted_ = true; }
        } else { const auto value = ReadReg(bus, z); WriteReg(bus, y, value); }
        return;
    }
    if (x == 2) { Alu(y, ReadReg(bus, z)); return; }
    if (x == 0) {
        switch (z) {
        case 0:
            if (y == 1) {
                const auto address = Fetch16(bus);
                bus.CpuWrite8(address, static_cast<uint8_t>(sp));
                bus.CpuWrite8(static_cast<uint16_t>(address + 1), static_cast<uint8_t>(sp >> 8));
            } else if (y == 2) {
                // The padding byte belongs to STOP, but has no separate bus cycle.
                ++pc; bus.Write8(0xFF04, 0); stopped_ = !bus.SwitchSpeed();
            } else if (y >= 3) {
                const auto offset = static_cast<int8_t>(Fetch(bus));
                if (y == 3 || Condition(y - 4)) { bus.TickM(); pc = static_cast<uint16_t>(pc + offset); }
            }
            break;
        case 1:
            if (q == 0) { SetPair(p, Fetch16(bus)); }
            else {
                const unsigned lhs = Pair(2), rhs = Pair(p), result = lhs + rhs;
                bus.TickM(); SetPair(2, static_cast<uint16_t>(result));
                f = static_cast<uint8_t>((f & Z) | (((lhs & 0xFFF) + (rhs & 0xFFF) > 0xFFF) ? H : 0) | (result > 0xFFFF ? C : 0));
            }
            break;
        case 2: {
            const auto address = Pair(p < 2 ? p : 2);
            if (q == 0) { bus.CpuWrite8(address, a); } else { a = bus.CpuRead8(address); }
            if (p >= 2) { SetPair(2, static_cast<uint16_t>(address + (p == 2 ? 1 : -1))); }
            break;
        }
        case 3: bus.TickM(); SetPair(p, static_cast<uint16_t>(Pair(p) + (q == 0 ? 1 : -1))); break;
        case 4: case 5: {
            const auto old = ReadReg(bus, y);
            const auto value = static_cast<uint8_t>(old + (z == 4 ? 1 : -1));
            f = static_cast<uint8_t>((f & C) | (value == 0 ? Z : 0) | (z == 5 ? N : 0) |
                ((z == 4 ? (old & 15) == 15 : (old & 15) == 0) ? H : 0));
            WriteReg(bus, y, value); break;
        }
        case 6: { const auto value = Fetch(bus); WriteReg(bus, y, value); break; }
        case 7:
            if (y < 4) { a = Rotate(y, a); f &= static_cast<uint8_t>(~Z); }
            else if (y == 4) {
                unsigned correction = 0;
                bool carry = (f & C) != 0;
                if ((f & N) == 0) {
                    if (carry || a > 0x99) { correction |= 0x60; carry = true; }
                    if ((f & H) != 0 || (a & 15) > 9) { correction |= 6; }
                    a = static_cast<uint8_t>(a + correction);
                } else {
                    if (carry) { correction |= 0x60; }
                    if ((f & H) != 0) { correction |= 6; }
                    a = static_cast<uint8_t>(a - correction);
                }
                f = static_cast<uint8_t>((f & N) | (a == 0 ? Z : 0) | (carry ? C : 0));
            } else if (y == 5) { a ^= 0xFF; f |= N | H; }
            else if (y == 6) { f = static_cast<uint8_t>((f & Z) | C); }
            else { f = static_cast<uint8_t>((f & Z) | ((f & C) == 0 ? C : 0)); }
            break;
        }
        return;
    }
    switch (z) {
    case 0:
        if (y < 4) { bus.TickM(); if (Condition(y)) { pc = Pop(bus); bus.TickM(); } }
        else if (y == 4 || y == 6) {
            const auto address = static_cast<uint16_t>(0xFF00 | Fetch(bus));
            if (y == 4) { bus.CpuWrite8(address, a); } else { a = bus.CpuRead8(address); }
        } else {
            const auto offset = Fetch(bus);
            const auto result = static_cast<uint16_t>(sp + static_cast<int8_t>(offset));
            f = static_cast<uint8_t>(((sp & 15) + (offset & 15) > 15 ? H : 0) | ((sp & 255) + offset > 255 ? C : 0));
            bus.TickM();
            if (y == 5) { bus.TickM(); sp = result; } else { SetPair(2, result); }
        }
        break;
    case 1:
        if (q == 0) {
            const auto value = Pop(bus);
            if (p == 3) { a = static_cast<uint8_t>(value >> 8); f = value & 0xF0; } else { SetPair(p, value); }
        } else if (p < 2) {
            pc = Pop(bus); bus.TickM();
            if (p == 1) { ime = true; ime_delay_ = 0; }
        } else if (p == 2) { pc = Pair(2); }
        else { bus.TickM(); sp = Pair(2); }
        break;
    case 2:
        if (y < 4) {
            const auto address = Fetch16(bus);
            if (Condition(y)) { bus.TickM(); pc = address; }
        } else {
            const auto address = y == 4 || y == 6 ? static_cast<uint16_t>(0xFF00 | c) : Fetch16(bus);
            if (y < 6) { bus.CpuWrite8(address, a); } else { a = bus.CpuRead8(address); }
        }
        break;
    case 3:
        if (y == 0) { const auto address = Fetch16(bus); bus.TickM(); pc = address; }
        else if (y == 1) {
            const auto cb = Fetch(bus);
            const unsigned group = cb >> 6, operation = (cb >> 3) & 7, reg = cb & 7;
            auto value = ReadReg(bus, reg);
            if (group == 0) { value = Rotate(operation, value); }
            else if (group == 1) { f = static_cast<uint8_t>((f & C) | H | ((value & (1u << operation)) == 0 ? Z : 0)); }
            else if (group == 2) { value &= static_cast<uint8_t>(~(1u << operation)); }
            else { value |= static_cast<uint8_t>(1u << operation); }
            if (group != 1) { WriteReg(bus, reg, value); }
        } else if (y == 6) { ime = false; ime_delay_ = 0; }
        else if (y == 7) {
            // A second EI must not postpone an enable already due after this instruction.
            if (ime_delay_ == 0 && !ime) { ime_delay_ = 2; }
        } else { locked_ = true; }
        break;
    case 4:
        if (y < 4) {
            const auto address = Fetch16(bus);
            if (Condition(y)) { bus.TickM(); Push(bus, pc); pc = address; }
        } else { locked_ = true; }
        break;
    case 5:
        if (q == 0) { bus.TickM(); Push(bus, p == 3 ? Join(a, f) : Pair(p)); }
        else if (p == 0) { const auto address = Fetch16(bus); bus.TickM(); Push(bus, pc); pc = address; }
        else { locked_ = true; }
        break;
    case 6: Alu(y, Fetch(bus)); break;
    case 7: bus.TickM(); Push(bus, pc); pc = static_cast<uint16_t>(y * 8); break;
    }
}

void Sm83Cpu::SyncState(core::StateStream& s) {
    s.Tag("SM83");
    s.Value(a); s.Value(f); s.Value(b); s.Value(c); s.Value(d); s.Value(e); s.Value(h); s.Value(l);
    s.Value(sp); s.Value(pc); s.Value(ime); s.Value(ime_delay_);
    s.Value(halted_); s.Value(stopped_); s.Value(halt_bug_); s.Value(locked_);
    s.Require((f & 15) == 0 && ime_delay_ <= 2);
}

} // namespace emugbds::ingb
