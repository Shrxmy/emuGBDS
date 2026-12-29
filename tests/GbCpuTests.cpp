#include "TestSupport.h"
#include "emugbds/ingb/MemoryBus.h"
#include "emugbds/ingb/Sm83Cpu.h"

namespace emugbds::tests {
namespace {
using ingb::MemoryBus;
using ingb::Sm83Cpu;

std::vector<uint8_t> GbRom(uint8_t type = 0, uint8_t size = 0, uint8_t ram = 0) {
    std::vector<uint8_t> rom(size_t{0x8000} << size);
    for (size_t bank = 0; bank < rom.size() / 0x4000; ++bank) {
        std::fill_n(rom.begin() + bank * 0x4000, 0x4000, static_cast<uint8_t>(bank));
    }
    rom[0x147] = type; rom[0x148] = size; rom[0x149] = ram;
    return rom;
}

struct GbMachine {
    MemoryBus bus;
    Sm83Cpu cpu;
    explicit GbMachine(std::initializer_list<uint8_t> program = {}) {
        bus.Reset(); cpu.pc = 0xC000; cpu.sp = 0xDFF0; cpu.h = 0xC1;
        uint16_t address = cpu.pc;
        for (const auto byte : program) { bus.Write8(address++, byte); }
    }
    void Opcode(uint8_t opcode, uint8_t next = 0, uint8_t last = 0) {
        cpu.pc = 0xC000;
        bus.Write8(0xC000, opcode); bus.Write8(0xC001, next); bus.Write8(0xC002, last);
    }
};

void TestGbAlu(TestContext& t) {
    // Every input pair exposes half-carry mistakes that ordinary programs can hide.
    GbMachine m;
    for (unsigned operation = 0; operation < 8; ++operation) {
        for (unsigned carry = 0; carry < 2; ++carry) {
            for (unsigned lhs = 0; lhs < 256; ++lhs) {
                for (unsigned rhs = 0; rhs < 256; ++rhs) {
                    m.Opcode(static_cast<uint8_t>(0xC6 + operation * 8), static_cast<uint8_t>(rhs));
                    m.cpu.a = static_cast<uint8_t>(lhs); m.cpu.f = carry != 0 ? 0x10 : 0;
                    const unsigned cycles = m.cpu.Step(m.bus);
                    unsigned result = 0, flags = 0;
                    if (operation < 4 || operation == 7) {
                        const bool sub = operation == 2 || operation == 3 || operation == 7;
                        const unsigned extra = operation == 1 || operation == 3 ? carry : 0;
                        result = sub ? (lhs - rhs - extra) & 255 : (lhs + rhs + extra) & 255;
                        flags = (sub ? 0x40 : 0) | (((lhs ^ rhs ^ result) & 16) != 0 ? 0x20 : 0);
                        if (sub ? lhs < rhs + extra : lhs + rhs + extra > 255) { flags |= 0x10; }
                    } else if (operation == 4) { result = lhs & rhs; flags = 0x20; }
                    else if (operation == 5) { result = lhs ^ rhs; }
                    else { result = lhs | rhs; }
                    if (result == 0) { flags |= 0x80; }
                    if (cycles != 2 || m.cpu.a != (operation == 7 ? lhs : result) || m.cpu.f != flags) {
                        t.Expect(false, "all immediate ALU inputs match the arithmetic and flag rules"); return;
                    }
                }
            }
        }
    }
}

void TestGbDaaAndSignedSp(TestContext& t) {
    GbMachine m;
    for (unsigned lhs = 0; lhs < 100; ++lhs) {
        for (unsigned rhs = 0; rhs < 100; ++rhs) {
            const auto bcd = [](unsigned n) { return static_cast<uint8_t>((n / 10) * 16 + n % 10); };
            for (unsigned sub = 0; sub < 2; ++sub) {
                m.Opcode(sub != 0 ? 0xD6 : 0xC6, bcd(rhs)); m.cpu.a = bcd(lhs); m.cpu.f = 0;
                m.cpu.Step(m.bus); m.Opcode(0x27);
                const unsigned cycles = m.cpu.Step(m.bus);
                const unsigned result = sub != 0 ? (lhs + 100 - rhs) % 100 : (lhs + rhs) % 100;
                const unsigned flags = (result == 0 ? 0x80 : 0) | (sub != 0 ? 0x40 : 0) |
                    ((sub != 0 ? lhs < rhs : lhs + rhs >= 100) ? 0x10 : 0);
                if (cycles != 1 || m.cpu.a != bcd(result) || m.cpu.f != flags) {
                    t.Expect(false, "DAA preserves decimal add/subtract results and flags"); return;
                }
            }
        }
    }
    for (unsigned low = 0; low < 256; ++low) {
        for (unsigned offset = 0; offset < 256; ++offset) {
            for (unsigned hl = 0; hl < 2; ++hl) {
                m.Opcode(hl != 0 ? 0xF8 : 0xE8, static_cast<uint8_t>(offset));
                m.cpu.sp = static_cast<uint16_t>(0xD000 + low); m.cpu.f = 0xF0;
                const auto cycles = m.cpu.Step(m.bus);
                const auto result = static_cast<uint16_t>(0xD000 + low + static_cast<int8_t>(offset));
                const unsigned flags = ((low & 15) + (offset & 15) >= 16 ? 0x20 : 0) | (low + offset >= 256 ? 0x10 : 0);
                const unsigned value = hl != 0 ? (m.cpu.h << 8) | m.cpu.l : m.cpu.sp;
                if (cycles != (hl != 0 ? 3u : 4u) || value != result || m.cpu.f != flags || (hl != 0 && m.cpu.sp != 0xD000 + low)) {
                    t.Expect(false, "signed SP arithmetic uses unsigned low-byte carries and exact timing"); return;
                }
            }
        }
    }
}

void TestGbCbOpcodes(TestContext& t) {
    for (unsigned opcode = 0; opcode < 256; ++opcode) {
        for (unsigned input = 0; input < 256; ++input) {
            for (unsigned carry = 0; carry < 2; ++carry) {
                GbMachine m({0xCB, static_cast<uint8_t>(opcode)});
                const unsigned reg = opcode & 7, group = opcode >> 6, bit = (opcode >> 3) & 7;
                m.cpu.b = m.cpu.c = m.cpu.d = m.cpu.e = m.cpu.a = static_cast<uint8_t>(input);
                // H and L are also the address for the memory form, so set just the selected register.
                if (reg == 4) { m.cpu.h = static_cast<uint8_t>(input); }
                if (reg == 5) { m.cpu.l = static_cast<uint8_t>(input); }
                m.bus.Write8(0xC100, static_cast<uint8_t>(input));
                m.cpu.f = static_cast<uint8_t>(0xE0 | (carry != 0 ? 0x10 : 0));
                unsigned value = input, flags = m.cpu.f, out = 0;
                if (group == 0) {
                    switch (bit) {
                    case 0: out = input >> 7; value = ((input * 2) | out) & 255; break;
                    case 1: out = input & 1; value = (input >> 1) | (out * 128); break;
                    case 2: out = input >> 7; value = ((input * 2) | carry) & 255; break;
                    case 3: out = input & 1; value = (input >> 1) | (carry * 128); break;
                    case 4: out = input >> 7; value = (input * 2) & 255; break;
                    case 5: out = input & 1; value = (input >> 1) | (input & 128); break;
                    case 6: value = ((input * 16) | (input >> 4)) & 255; break;
                    case 7: out = input & 1; value = input >> 1; break;
                    }
                    flags = (value == 0 ? 0x80 : 0) | (out != 0 ? 0x10 : 0);
                } else if (group == 1) { flags = (carry != 0 ? 0x10 : 0) | 0x20 | ((input & (1u << bit)) == 0 ? 0x80 : 0); }
                else if (group == 2) { value &= ~(1u << bit); }
                else { value |= 1u << bit; }
                const auto cycles = m.cpu.Step(m.bus);
                const uint8_t actual[] = {m.cpu.b, m.cpu.c, m.cpu.d, m.cpu.e, m.cpu.h, m.cpu.l, m.bus.Read8(0xC100), m.cpu.a};
                if (cycles != (reg == 6 ? (group == 1 ? 3u : 4u) : 2u) || actual[reg] != value || m.cpu.f != flags) {
                    t.Expect(false, "all CB operations, registers, inputs and carries match flags and timing"); return;
                }
            }
        }
    }
    GbMachine m;
    for (const uint8_t opcode : {0x07, 0x0F, 0x17, 0x1F}) {
        m.Opcode(opcode); m.cpu.a = 0; m.cpu.f = 0x80;
        t.Expect(m.cpu.Step(m.bus) == 1 && m.cpu.f == 0, "accumulator rotates always clear Z");
    }
}

void TestGbLoadsAndWords(TestContext& t) {
    GbMachine m({0x31, 0x00, 0xD0, 0x21, 0xFF, 0x0F, 0x01, 0x01, 0x00, 0x09});
    t.Expect(m.cpu.Step(m.bus) == 3 && m.cpu.sp == 0xD000, "LD SP,d16");
    m.cpu.Step(m.bus); m.cpu.Step(m.bus); m.cpu.f = 0xC0;
    t.Expect(m.cpu.Step(m.bus) == 2 && m.cpu.h == 0x10 && m.cpu.l == 0 && m.cpu.f == 0xA0, "ADD HL preserves Z and sets bit-11 carry");
    m.Opcode(0x23); m.cpu.f = 0xF0;
    t.Expect(m.cpu.Step(m.bus) == 2 && m.cpu.l == 1 && m.cpu.f == 0xF0, "INC HL preserves flags");
    m.Opcode(0x2B);
    t.Expect(m.cpu.Step(m.bus) == 2 && m.cpu.l == 0 && m.cpu.f == 0xF0, "DEC HL preserves flags");
    m.cpu.sp = 0xD000; m.bus.Write8(0xD000, 0xFF); m.bus.Write8(0xD001, 0x12); m.Opcode(0xF1);
    t.Expect(m.cpu.Step(m.bus) == 3 && m.cpu.a == 0x12 && m.cpu.f == 0xF0 && m.cpu.sp == 0xD002, "POP AF masks unused flags");
    m.Opcode(0xF5);
    t.Expect(m.cpu.Step(m.bus) == 4 && m.cpu.sp == 0xD000 && m.bus.Read8(0xD000) == 0xF0 && m.bus.Read8(0xD001) == 0x12, "PUSH AF stores little-endian with internal cycle");
    m.Opcode(0x08, 0x10, 0xC1);
    t.Expect(m.cpu.Step(m.bus) == 5 && m.bus.Read8(0xC110) == 0 && m.bus.Read8(0xC111) == 0xD0, "LD (a16),SP stores both bytes");
    for (unsigned dst = 0; dst < 8; ++dst) {
        for (unsigned src = 0; src < 8; ++src) {
            if (dst == 6 && src == 6) { continue; }
            GbMachine load;
            load.cpu.a = load.cpu.b = load.cpu.c = load.cpu.d = load.cpu.e = 0x53;
            load.bus.Write8(0xC100, 0x53);
            const uint8_t expected[] = {0x53, 0x53, 0x53, 0x53, 0xC1, 0, 0x53, 0x53};
            load.Opcode(static_cast<uint8_t>(0x40 | (dst << 3) | src));
            const auto cycles = load.cpu.Step(load.bus);
            const uint8_t actual[] = {load.cpu.b, load.cpu.c, load.cpu.d, load.cpu.e, load.cpu.h, load.cpu.l, load.bus.Read8(0xC100), load.cpu.a};
            t.Expect(cycles == (dst == 6 || src == 6 ? 2u : 1u) && actual[dst] == expected[src], "LD register matrix and (HL) timing");
        }
    }
}

void TestGbBaseTimingAndIncDec(TestContext& t) {
    // F=0 takes NZ/NC branches and leaves Z/C branches untaken.
    constexpr unsigned cycles[256] = {
        1,3,2,2,1,1,2,1,5,2,2,2,1,1,2,1,
        1,3,2,2,1,1,2,1,3,2,2,2,1,1,2,1,
        3,3,2,2,1,1,2,1,2,2,2,2,1,1,2,1,
        3,3,2,2,3,3,3,1,2,2,2,2,1,1,2,1,
        1,1,1,1,1,1,2,1,1,1,1,1,1,1,2,1,
        1,1,1,1,1,1,2,1,1,1,1,1,1,1,2,1,
        1,1,1,1,1,1,2,1,1,1,1,1,1,1,2,1,
        2,2,2,2,2,2,1,2,1,1,1,1,1,1,2,1,
        1,1,1,1,1,1,2,1,1,1,1,1,1,1,2,1,
        1,1,1,1,1,1,2,1,1,1,1,1,1,1,2,1,
        1,1,1,1,1,1,2,1,1,1,1,1,1,1,2,1,
        1,1,1,1,1,1,2,1,1,1,1,1,1,1,2,1,
        5,3,4,4,6,4,2,4,2,4,3,2,3,6,2,4,
        5,3,4,1,6,4,2,4,2,4,3,1,3,1,2,4,
        3,3,2,1,1,4,2,4,4,1,4,1,1,1,2,4,
        3,3,2,1,1,4,2,4,3,2,4,1,1,1,2,4,
    };
    for (unsigned opcode = 0; opcode < 256; ++opcode) {
        GbMachine m; m.Opcode(static_cast<uint8_t>(opcode), 0, 0xC1);
        const auto elapsed = m.cpu.Step(m.bus);
        t.Expect(elapsed == cycles[opcode], "base opcode " + std::to_string(opcode) + " has documented M-cycle count");
        const bool illegal = opcode == 0xD3 || opcode == 0xDB || opcode == 0xDD || opcode == 0xE3 || opcode == 0xE4 ||
            opcode == 0xEB || opcode == 0xEC || opcode == 0xED || opcode == 0xF4 || opcode == 0xFC || opcode == 0xFD;
        t.Expect(m.cpu.locked() == illegal, "only the eleven undefined opcodes lock the CPU");
    }
    for (unsigned value = 0; value < 256; ++value) {
        for (unsigned decrement = 0; decrement < 2; ++decrement) {
            GbMachine m;
            m.cpu.b = static_cast<uint8_t>(value); m.cpu.f = 0x10;
            m.Opcode(decrement != 0 ? 0x05 : 0x04);
            const auto result = static_cast<uint8_t>(value + (decrement != 0 ? -1 : 1));
            const unsigned flags = 0x10 | (decrement != 0 ? 0x40 : 0) | (result == 0 ? 0x80 : 0) |
                ((decrement != 0 ? (value & 15) == 0 : (value & 15) == 15) ? 0x20 : 0);
            t.Expect(m.cpu.Step(m.bus) == 1 && m.cpu.b == result && m.cpu.f == flags, "INC/DEC preserve C and compute Z/N/H for every input");
        }
    }
}

void TestGbControlTiming(TestContext& t) {
    for (unsigned condition = 0; condition < 4; ++condition) {
        for (unsigned taken = 0; taken < 2; ++taken) {
            const uint8_t flags = static_cast<uint8_t>((condition < 2 ? 0x80 : 0x10) * ((condition & 1) == taken ? 1 : 0));
            GbMachine m;
            m.cpu.f = flags; m.Opcode(static_cast<uint8_t>(0x20 + condition * 8), 2);
            t.Expect(m.cpu.Step(m.bus) == (taken != 0 ? 3u : 2u) && m.cpu.pc == (taken != 0 ? 0xC004 : 0xC002), "JR cc timing and target");
            m.Opcode(static_cast<uint8_t>(0xC2 + condition * 8), 0x00, 0xC1);
            t.Expect(m.cpu.Step(m.bus) == (taken != 0 ? 4u : 3u) && m.cpu.pc == (taken != 0 ? 0xC100 : 0xC003), "JP cc timing and target");
            m.cpu.sp = 0xDFF0; m.Opcode(static_cast<uint8_t>(0xC4 + condition * 8), 0x00, 0xC1);
            t.Expect(m.cpu.Step(m.bus) == (taken != 0 ? 6u : 3u) && m.cpu.sp == (taken != 0 ? 0xDFEE : 0xDFF0), "CALL cc timing and stack");
            m.cpu.sp = 0xDFEE; m.bus.Write8(0xDFEE, 0x34); m.bus.Write8(0xDFEF, 0xC2);
            m.Opcode(static_cast<uint8_t>(0xC0 + condition * 8));
            t.Expect(m.cpu.Step(m.bus) == (taken != 0 ? 5u : 2u) && m.cpu.pc == (taken != 0 ? 0xC234 : 0xC001), "RET cc timing and target");
        }
    }
    GbMachine m({0xCD, 0x00, 0xC1});
    t.Expect(m.cpu.Step(m.bus) == 6 && m.cpu.pc == 0xC100, "CALL timing");
    m.bus.Write8(0xC100, 0xC9);
    t.Expect(m.cpu.Step(m.bus) == 4 && m.cpu.pc == 0xC003, "RET timing and return address");
    m.Opcode(0xFF);
    t.Expect(m.cpu.Step(m.bus) == 4 && m.cpu.pc == 0x38, "RST timing and vector");
    m.bus.Write8(0xC100, 0xD9); m.cpu.pc = 0xC100;
    t.Expect(m.cpu.Step(m.bus) == 4 && m.cpu.ime && m.cpu.pc == 0xC001, "RETI timing and immediate IME");
}

void TestGbInterrupts(TestContext& t) {
    GbMachine m({0xFB, 0x00, 0x00});
    m.bus.Write8(0xFFFF, 0x1F); m.bus.Write8(0xFF0F, 0x1F);
    t.Expect(m.cpu.Step(m.bus) == 1 && !m.cpu.ime, "EI leaves IME disabled during its instruction");
    t.Expect(m.cpu.Step(m.bus) == 1 && m.cpu.ime && m.cpu.pc == 0xC002, "EI enables IME after the following instruction");
    t.Expect(m.cpu.Step(m.bus) == 5 && m.cpu.pc == 0x40 && !m.cpu.ime && m.bus.Read8(0xFF0F) == 0xFE, "interrupt dispatch takes five cycles and clears highest-priority request");
    t.Expect(m.bus.Read8(0xDFEE) == 2 && m.bus.Read8(0xDFEF) == 0xC0, "interrupt saves the next instruction address");
    for (unsigned bit = 0; bit < 5; ++bit) {
        m.cpu.ime = true; m.bus.Write8(0xFF0F, static_cast<uint8_t>(0x1F << bit));
        t.Expect(m.cpu.Step(m.bus) == 5 && m.cpu.pc == 0x40 + bit * 8, "interrupt priority covers all five vectors");
    }
    GbMachine halt({0x76, 0x3E, 0x42});
    t.Expect(halt.cpu.Step(halt.bus) == 1 && halt.cpu.halted(), "HALT enters idle state");
    const auto pc = halt.cpu.pc;
    t.Expect(halt.cpu.Step(halt.bus) == 1 && halt.cpu.pc == pc, "HALT idles without fetching");
    halt.bus.Write8(0xFFFF, 1); halt.bus.Write8(0xFF0F, 1);
    t.Expect(halt.cpu.Step(halt.bus) == 2 && halt.cpu.a == 0x42 && !halt.cpu.halted(), "pending interrupt wakes HALT with IME disabled");
    GbMachine bug({0x76, 0x3E, 0x42});
    bug.bus.Write8(0xFFFF, 1); bug.bus.Write8(0xFF0F, 1); bug.cpu.Step(bug.bus);
    t.Expect(!bug.cpu.halted() && bug.cpu.Step(bug.bus) == 2 && bug.cpu.a == 0x3E && bug.cpu.pc == 0xC002, "HALT bug suppresses exactly one opcode PC increment");
    GbMachine ei({0xFB, 0xFB, 0xF3});
    ei.cpu.Step(ei.bus); ei.cpu.Step(ei.bus);
    t.Expect(ei.cpu.ime, "consecutive EI does not defer the first enable");
    ei.cpu.Step(ei.bus); t.Expect(!ei.cpu.ime, "DI disables IME immediately");
    GbMachine cancel({0xFB, 0xF3, 0}); cancel.cpu.Step(cancel.bus); cancel.cpu.Step(cancel.bus); cancel.cpu.Step(cancel.bus);
    t.Expect(!cancel.cpu.ime, "DI cancels a pending EI enable");
    GbMachine stop({0x10, 0, 0});
    t.Expect(stop.cpu.Step(stop.bus) == 1 && stop.cpu.pc == 0xC002 && stop.cpu.stopped(), "STOP consumes its padding without a second M-cycle");
    const auto clock = stop.bus.m_cycles();
    t.Expect(stop.cpu.Step(stop.bus) == 0 && stop.bus.m_cycles() == clock, "STOP freezes the system clock");
    stop.bus.Write8(0xFF00, 0x10); stop.bus.SetButtons(0x10);
    t.Expect(stop.cpu.Step(stop.bus) == 1 && !stop.cpu.stopped(), "joypad edge wakes STOP");
}

void TestGbTimers(TestContext& t) {
    ingb::Timers timer;
    timer.Write8(0xFF07, 5); timer.TickM(); timer.TickM();
    timer.Write8(0xFF04, 0xFF);
    t.Expect(timer.Read8(0xFF04) == 0 && timer.Read8(0xFF05) == 1, "DIV write resets all counter bits and clocks falling TIMA edge");
    timer.TickM(); timer.TickM(); timer.Write8(0xFF07, 0);
    t.Expect(timer.Read8(0xFF05) == 2, "disabling TAC while selected bit is high clocks TIMA");
    for (unsigned select = 0; select < 4; ++select) {
        constexpr unsigned periods[] = {256, 4, 16, 64};
        timer.Reset(); timer.Write8(0xFF07, static_cast<uint8_t>(4 | select));
        for (unsigned i = 1; i < periods[select]; ++i) { timer.TickM(); }
        t.Expect(timer.Read8(0xFF05) == 0, "TAC frequency waits for the falling edge");
        timer.TickM(); t.Expect(timer.Read8(0xFF05) == 1, "all TAC frequencies select the documented counter bit");
    }
    const auto overflow = [&] {
        timer.Reset(); timer.Write8(0xFF07, 5); timer.Write8(0xFF05, 0xFF); timer.Write8(0xFF06, 0x42);
        timer.TickM(); timer.TickM(); timer.TickM();
        t.Expect(!timer.TickM() && timer.Read8(0xFF05) == 0, "overflow exposes zero before reload and IRQ");
    };
    overflow();
    t.Expect(timer.TickM() && timer.Read8(0xFF05) == 0x42, "TIMA reload and IRQ occur one M-cycle after overflow");
    timer.Write8(0xFF05, 0x99);
    t.Expect(timer.Read8(0xFF05) == 0x42, "TIMA writes on reload cycle are ignored");
    timer.Write8(0xFF06, 0x77);
    t.Expect(timer.Read8(0xFF05) == 0x77, "TMA writes on reload cycle also change TIMA");
    overflow(); timer.Write8(0xFF05, 0x22);
    t.Expect(!timer.TickM() && timer.Read8(0xFF05) == 0x22, "TIMA write during delay cancels reload and IRQ");
    overflow(); timer.Write8(0xFF06, 0x66);
    t.Expect(timer.TickM() && timer.Read8(0xFF05) == 0x66, "reload uses TMA written during the delay");
}

void TestGbBus(TestContext& t) {
    MemoryBus bus; bus.Reset(); std::string error;
    auto rom = GbRom(); rom[0] = 0x12; rom[0x100] = 0x34; rom[0x200] = 0x56;
    t.Expect(bus.cartridge().Load(rom, error), "synthetic bus cartridge loads");
    bus.Write8(0xC123, 0x77); bus.Write8(0xFDFF, 0x88);
    t.Expect(bus.Read8(0xE123) == 0x77 && bus.Read8(0xDDFF) == 0x88, "Echo RAM mirrors WRAM in both directions");
    bus.Write8(0xFEA0, 0x42); t.Expect(bus.Read8(0xFEA0) == 0xFF, "unusable area reads open bus");
    for (unsigned i = 0; i < 160; ++i) { bus.Write8(static_cast<uint16_t>(0xC000 + i), static_cast<uint8_t>(i ^ 0xA5)); }
    bus.Write8(0xFF46, 0xC0);
    t.Expect(bus.CpuRead8(0xC000) == 0xFF && bus.Read8(0xFE00) == 0xA5, "DMA copies one byte per cycle and blocks CPU main bus");
    bus.CpuWrite8(0xFF80, 0x53); t.Expect(bus.Read8(0xFF80) == 0x53, "HRAM remains usable during DMA");
    bus.CpuWrite8(0xFF06, 0x2A); t.Expect(bus.CpuRead8(0xFF06) == 0x2A, "I/O registers remain usable during DMA");
    for (unsigned i = 4; i < 159; ++i) { bus.TickM(); }
    t.Expect(bus.dma_active() && bus.Read8(0xFE9F) == 0, "DMA has not completed after 159 cycles");
    bus.TickM(); t.Expect(!bus.dma_active(), "DMA completes after 160 cycles");
    for (unsigned i = 0; i < 160; ++i) { t.Expect(bus.Read8(static_cast<uint16_t>(0xFE00 + i)) == (i ^ 0xA5), "DMA byte matches source"); }
    std::vector<uint8_t> boot(256, 0xA1);
    t.Expect(bus.LoadBootRom(boot, error) && bus.Read8(0) == 0xA1 && bus.Read8(0x100) == 0x34, "DMG boot overlays only first 256 bytes");
    bus.Write8(0xFF50, 0); t.Expect(bus.Read8(0) == 0xA1, "zero FF50 write keeps boot mapping");
    bus.Write8(0xFF50, 1); bus.Write8(0xFF50, 0);
    t.Expect(bus.Read8(0) == 0x12, "FF50 cannot remap boot until reset");
    bus.Reset(); t.Expect(bus.Read8(0) == 0xA1, "reset restores boot overlay");
    boot.assign(2304, 0xB2);
    t.Expect(bus.LoadBootRom(boot, error) && bus.Read8(0) == 0xB2 && bus.Read8(0x100) == 0x34 && bus.Read8(0x200) == 0xB2 && bus.Read8(0x8FF) == 0xB2 && bus.Read8(0x900) == rom[0x900], "CGB boot overlay leaves cartridge header visible");
    bus.Write8(0xFF50, 0x80);
    t.Expect(bus.Read8(0x200) == 0x56, "FF50 unmaps extended CGB boot region");
    uint8_t captured = 0; unsigned captures = 0;
    bus.SetSerialCapture([&](uint8_t byte) { captured = byte; ++captures; });
    bus.Write8(0xFF01, 0x41); bus.Write8(0xFF02, 0x81);
    for (unsigned i = 0; i < 1023; ++i) { bus.TickM(); }
    t.Expect(captures == 0 && (bus.Read8(0xFF02) & 0x80) != 0, "serial needs all eight 512-T-cycle bit periods");
    bus.TickM();
    t.Expect(captures == 1 && captured == 0x41 && bus.Read8(0xFF01) == 0xFF && (bus.Read8(0xFF02) & 0x80) == 0 && (bus.Read8(0xFF0F) & 8) != 0, "serial captures sent byte, receives FF, clears start and raises IRQ");
    bus.Write8(0xFF0F, 0); bus.Write8(0xFF02, 0x80);
    for (unsigned i = 0; i < 1024; ++i) { bus.TickM(); }
    t.Expect(captures == 1 && bus.Read8(0xFF0F) == 0xE0, "external-clock transfer waits for a peer");
    bus.Write8(0xFF00, 0x20); bus.SetButtons(1);
    t.Expect((bus.Read8(0xFF00) & 0x0F) == 14 && (bus.Read8(0xFF0F) & 16) != 0, "selected joypad press reads active low and raises IRQ");
}

void TestGbCartridge(TestContext& t) {
    auto rom = GbRom(3, 6, 3);
    const std::string title = "GB TEST";
    std::copy(title.begin(), title.end(), rom.begin() + 0x134);
    rom[0x143] = 0x80; rom[0x146] = 3;
    uint8_t checksum = 0;
    for (size_t i = 0x134; i <= 0x14C; ++i) { checksum = static_cast<uint8_t>(checksum - rom[i] - 1); }
    rom[0x14D] = checksum;
    ingb::GbCartridgeHeaderInfo info; std::string error;
    t.Expect(ingb::InspectGbCartridgeHeader(rom, info, error) && info.title == title && info.cgb_flag == 0x80 && info.sgb_flag == 3 && info.header_checksum_valid && info.battery && !info.rtc && !info.rumble && info.rom_size == rom.size() && info.ram_size == 0x8000, "header parser reports title, flags, sizes and checksum");
    rom[0x14D] ^= 1;
    t.Expect(ingb::InspectGbCartridgeHeader(rom, info, error) && !info.header_checksum_valid, "bad header checksum is reported without hiding metadata");
    rom[0x147] = 0x10; ingb::InspectGbCartridgeHeader(rom, info, error);
    t.Expect(info.battery && info.rtc, "MBC3 RTC metadata is available before mapper support");
    rom[0x147] = 0x1E; ingb::InspectGbCartridgeHeader(rom, info, error);
    t.Expect(info.battery && info.rumble, "MBC5 rumble metadata is available before mapper support");
    rom[0x147] = 3;
    ingb::Cartridge cart;
    t.Expect(cart.Load(rom, error), "MBC1 cartridge loads"); cart.DetachFile();
    cart.Write8(0x2000, 0); t.Expect(cart.Read8(0x4000) == 1, "MBC1 translates low bank zero to one");
    cart.Write8(0x4000, 2);
    t.Expect(cart.Read8(0) == 0 && cart.Read8(0x4000) == 65, "MBC1 mode zero fixes lower ROM bank and combines upper bits");
    cart.Write8(0x6000, 1);
    t.Expect(cart.Read8(0) == 64 && cart.Read8(0x4000) == 65, "MBC1 mode one applies upper bits to both ROM windows");
    t.Expect(cart.Read8(0xA000) == 0xFF, "MBC1 disabled RAM reads FF");
    cart.Write8(0x0000, 0x1A); cart.Write8(0xA000, 0x22); cart.Write8(0x4000, 1); cart.Write8(0xA000, 0x11);
    cart.Write8(0x4000, 2); t.Expect(cart.Read8(0xA000) == 0x22, "MBC1 mode one selects independent RAM banks");
    cart.Write8(0x6000, 0); cart.Write8(0xA000, 0x55); cart.Write8(0x4000, 3);
    t.Expect(cart.Read8(0xA000) == 0x55, "MBC1 mode zero fixes RAM bank zero");
    cart.Write8(0, 0); cart.Write8(0xA000, 0x99); cart.Write8(0, 0xA);
    t.Expect(cart.Read8(0xA000) == 0x55, "disabled RAM writes are ignored");
    for (const uint8_t type : {0x00, 0x08, 0x09}) {
        auto plain = GbRom(type, 0, type == 0 ? 0 : 2);
        t.Expect(cart.Load(plain, error) && cart.Read8(0x4000) == 1, "ROM-only cartridge type loads");
        cart.Write8(0x2000, 7); t.Expect(cart.Read8(0x4000) == 1, "ROM-only ignores bank writes");
        cart.Write8(0xA000, 0x5A);
        t.Expect(cart.Read8(0xA000) == (type == 0 ? 0xFF : 0x5A), "ROM-only RAM is always accessible when present");
    }
    const auto path = MakeTempRoot() / "gb-battery" / "test.sav";
    std::filesystem::create_directories(path.parent_path());
    t.Expect(cart.LoadBattery(path, error), "battery attaches to a fresh synthetic save path");
    cart.Write8(0xA000, 0x61); t.Expect(cart.Flush(error), "battery RAM flushes through BatteryFile");
    ingb::Cartridge restored;
    t.Expect(restored.Load(GbRom(9, 0, 2), error) && restored.LoadBattery(path, error) && restored.Read8(0xA000) == 0x61, "battery RAM survives cartridge reload");
    restored.DetachFile(); restored.Write8(0xA000, 0x72); restored.Flush(error);
    t.Expect(cart.LoadBattery(path, error) && cart.Read8(0xA000) == 0x61, "detached battery writes stay in memory");
}

void TestGbState(TestContext& t) {
    GbMachine m({0xFB, 0, 0}); std::string error;
    t.Expect(m.bus.cartridge().Load(GbRom(3, 1, 3), error), "state test cartridge loads");
    m.bus.cartridge().DetachFile(); m.bus.Write8(0, 0xA); m.bus.Write8(0xA000, 0x23);
    m.bus.Write8(0xFF07, 5); m.bus.Write8(0xFF05, 0xFF); m.bus.Write8(0xFF06, 0x31);
    m.bus.TickM(); m.bus.TickM(); m.bus.TickM(); m.cpu.Step(m.bus);
    // The snapshot includes delayed EI, a pending timer reload, partial DMA and serial.
    m.bus.Write8(0xFF01, 0x51); m.bus.Write8(0xFF02, 0x81); m.bus.Write8(0xFF46, 0xC1);
    auto sync = [&](core::StateStream& s) { m.cpu.SyncState(s); m.bus.SyncState(s); };
    std::vector<uint8_t> first, again, later, resumed;
    core::StateStream::Save(sync, first); core::StateStream::Save(sync, again);
    t.Expect(first == again, "equal GB machines serialize to identical bytes");
    const auto run = [&] {
        for (unsigned i = 0; i < 1030; ++i) { m.bus.TickM(); }
        m.cpu.Step(m.bus); m.bus.Write8(0xA000, 0x54);
    };
    run(); core::StateStream::Save(sync, later);
    t.Expect(core::StateStream::Load(sync, first, error) && m.bus.Read8(0xFF05) == 0 && m.bus.dma_active() && !m.cpu.ime && m.bus.Read8(0xA000) == 0x23, "state restores CPU, timer delay, DMA and cartridge RAM");
    run(); core::StateStream::Save(sync, resumed);
    t.Expect(resumed == later, "restored GB machine continues deterministically through all pending events");
    m.cpu.pc = 0xC010; m.bus.Write8(0xC010, 0xD3); m.cpu.Step(m.bus);
    auto writer = core::StateStream::Writer(); m.cpu.SyncState(writer);
    m.cpu.Reset(); auto reader = core::StateStream::Reader(writer.data()); m.cpu.SyncState(reader);
    t.Expect(reader.ok() && m.cpu.locked() && m.cpu.Step(m.bus) == 1, "undefined opcode locks the CPU and survives state restore");
}

} // namespace

std::vector<NamedTest> GbCpuTests() {
    return {
        {"ingb ALU exhaustive inputs", TestGbAlu},
        {"ingb DAA and signed SP arithmetic", TestGbDaaAndSignedSp},
        {"ingb CB opcodes exhaustive inputs", TestGbCbOpcodes},
        {"ingb loads stack and word arithmetic", TestGbLoadsAndWords},
        {"ingb all base timings and INC DEC flags", TestGbBaseTimingAndIncDec},
        {"ingb conditional control timing", TestGbControlTiming},
        {"ingb interrupts HALT and STOP", TestGbInterrupts},
        {"ingb timer edges and delayed reload", TestGbTimers},
        {"ingb bus DMA boot overlay serial joypad", TestGbBus},
        {"ingb cartridge header MBC1 and battery", TestGbCartridge},
        {"ingb deterministic state continuation", TestGbState},
    };
}

} // namespace emugbds::tests
