#include "TestSupport.h"

namespace emugbds::tests {
namespace {

// Runs the shared ARM CPU directly on 64 KiB of flat RAM, with a CP15 stand-in.
struct ArmCpuHarness final : emugbds::arm::ICpuHost {
    struct RamBus final : emugbds::arm::IBus {
        std::vector<uint8_t> ram = std::vector<uint8_t>(0x10000u, 0u);
        uint8_t Read8(uint32_t a) const override { return ram[a & 0xFFFFu]; }
        uint16_t Read16(uint32_t a) const override { return static_cast<uint16_t>(Read8(a) | (Read8(a + 1u) << 8u)); }
        uint32_t Read32(uint32_t a) const override { return Read16(a) | (static_cast<uint32_t>(Read16(a + 2u)) << 16u); }
        void Write8(uint32_t a, uint8_t v) override { ram[a & 0xFFFFu] = v; }
        void Write16(uint32_t a, uint16_t v) override { Write8(a, static_cast<uint8_t>(v)); Write8(a + 1u, static_cast<uint8_t>(v >> 8u)); }
        void Write32(uint32_t a, uint32_t v) override { Write16(a, static_cast<uint16_t>(v)); Write16(a + 2u, static_cast<uint16_t>(v >> 16u)); }
    };

    explicit ArmCpuHarness(emugbds::arm::ArmArchitecture architecture, bool prefetch_pipeline = false)
        : cpu(bus, *this, architecture, prefetch_pipeline) {
        cpu.Reset(); // System mode, ARM state, PC = 0.
    }
    bool OnSoftwareInterrupt(uint8_t, uint32_t, bool, std::string&) override { return false; }
    bool OnCoprocessorRead(uint32_t cp, uint32_t, uint32_t crn, uint32_t, uint32_t, uint32_t& value) override {
        value = cp15_read_value + crn;
        return cp == 15u;
    }
    bool OnCoprocessorWrite(uint32_t cp, uint32_t, uint32_t crn, uint32_t crm, uint32_t, uint32_t value) override {
        cp15_written = (crn << 28u) | (crm << 24u) | (value & 0x00FFFFFFu);
        return cp == 15u;
    }
    void Arm(std::initializer_list<uint32_t> words) {
        uint32_t address = 0u;
        for (uint32_t word : words) {
            bus.Write32(address, word);
            address += 4u;
        }
    }
    void Run(uint32_t steps) {
        std::string error;
        for (uint32_t i = 0u; i < steps; ++i) {
            cpu.Step(error);
        }
    }
    emugbds::arm::CpuState& s() { return cpu.state(); }

    RamBus bus;
    emugbds::arm::ArmCpu cpu;
    uint32_t cp15_read_value = 0x00012000u;
    uint32_t cp15_written = 0u;
};

void TestArmV4EdgeCasesAndPipeline(TestContext& t) {
    using namespace emugbds::arm;

    // MSR immediate updates flags instead of misdecoding as MSR register.
    ArmCpuHarness msr(ArmArchitecture::V4T);
    msr.s().r[1] = 0u;
    msr.Arm({
        0xE328F101u, // MSR CPSR_f, #0x40000000 (Z=1)
        0xE3A00000u, // MOV r0, #0
        0xE1A0001Fu, // MOV r0, PC, LSL r0 -> PC+12 (0x14)
    });
    msr.Run(3u);
    t.Expect((msr.s().cpsr & (1u << 30u)) != 0u, "ARM MSR immediate sets Z flag");
    t.Expect(msr.s().r[0] == 0x14u, "ARM data processing register shift reads PC+12");

    // CMP with Rd=15 and S=1 copies SPSR to CPSR without branching.
    ArmCpuHarness cmpp(ArmArchitecture::V4T);
    cmpp.Arm({
        0xE329F011u, // MSR CPSR_fc, #0x11 (FIQ)
        0xE369F01Fu, // MSR SPSR_fc, #0x1F (System)
        0xE15FF000u, // CMPP PC, r0
        0xE3A00055u, // MOV r0, #0x55
    });
    cmpp.Run(4u);
    t.Expect((cmpp.s().cpsr & 0x1Fu) == 0x1Fu, "ARM CMPP restores mode from SPSR");
    t.Expect(cmpp.s().r[0] == 0x55u, "ARM CMPP continues sequentially to next instruction");

    // LDR writeback with Rd == Rn keeps the loaded value; ARMv4 misaligned LDRH rotates by 8.
    ArmCpuHarness mem(ArmArchitecture::V4T);
    mem.bus.Write32(0x1000u, 0x00000020u);
    mem.bus.Write16(0x1010u, 0x00FFu);
    mem.s().r[0] = 0x0FFCu;
    mem.s().r[1] = 0x1011u;
    mem.Arm({
        0xE5B00004u, // LDR r0, [r0, #4]!
        0xE1D120B0u, // LDRH r2, [r1] (odd address -> ROR 8)
    });
    mem.Run(2u);
    t.Expect(mem.s().r[0] == 0x20u, "ARM LDR writeback with Rd==Rn keeps loaded value");
    t.Expect(mem.s().r[2] == 0xFF000000u, "ARMv4 misaligned LDRH rotates by 8");

    // Empty Rlist on ARMv4 LDMIA loads PC and increments base by 0x40.
    ArmCpuHarness ldm(ArmArchitecture::V4T);
    ldm.bus.Write32(0x1000u, 0x00000020u);
    ldm.s().r[0] = 0x1000u;
    ldm.Arm({0xE8B00000u}); // LDMIA r0!, {}
    ldm.Run(1u);
    t.Expect(ldm.s().r[0] == 0x1040u && ldm.s().r[15] == 0x20u, "ARMv4 empty LDMIA loads PC and adds 0x40 to base");

    // 3-stage pipeline executes already-fetched instruction after STR overwrites PC+8.
    ArmCpuHarness pipe(ArmArchitecture::V4T, true);
    pipe.s().r[0] = 0x08u;
    pipe.s().r[1] = 0u;
    pipe.Arm({
        0xE5801000u, // STR r1, [0x08] (overwrites instruction at PC+8 with 0)
        0xE1A00000u, // NOP
        0xE3A02077u, // MOV r2, #0x77 (already prefetched before STR executes)
    });
    pipe.Run(3u);
    t.Expect(pipe.s().r[2] == 0x77u, "ARM 3-stage pipeline executes prefetched instruction at PC+8");

    // GBA bus: Wait State 1/2 mirrors ignore non-power-of-2 ROM size, and unaligned STRH writes the selected SRAM byte.
    const auto dir = MakeTempRoot() / "ingba-sram-ws-mirror";
    std::filesystem::create_directories(dir);
    const auto rom_path = dir / "small.gba";
    std::vector<uint8_t> rom(300u, 0u);
    std::memcpy(rom.data() + 0x100u, "SRAM_V113   ", 12u);
    rom[0x44u] = 0xABu;
    WriteFile(rom_path, rom);
    std::filesystem::remove(dir / "small.sav");
    emugbds::ingba::MemoryBus gba_bus;
    std::string error;
    t.Expect(gba_bus.LoadRom(rom_path, error), "small ROM loads for WS mirror and SRAM bus test");
    t.Expect(gba_bus.Read8(0x0A000044u) == 0xABu && gba_bus.Read8(0x0C000044u) == 0xABu,
        "ROM Wait State 1 and 2 mirror offset within 32 MiB window");
    gba_bus.Write16Unaligned(0x0E000001u, 0xAABBu);
    gba_bus.Write32Unaligned(0x0E000003u, 0x11223344u);
    t.Expect(gba_bus.Read8(0x0E000001u) == 0xAAu && gba_bus.Read8(0x0E000003u) == 0x11u,
        "unaligned 16/32-bit SRAM writes select rotated byte");
}

constexpr uint32_t kQFlag = 1u << 27u;

void TestArmV5ClzAndSaturation(TestContext& t) {
    using emugbds::arm::ArmArchitecture;
    const uint32_t inputs[] = {0u, 1u, 0x80000000u, 0x00010000u};
    const uint32_t expected[] = {32u, 31u, 0u, 15u};
    for (size_t i = 0; i < 4u; ++i) {
        ArmCpuHarness h(ArmArchitecture::V5TE);
        h.Arm({0xE16F0F11u}); // CLZ r0, r1
        h.s().r[1] = inputs[i];
        h.Run(1u);
        t.Expect(h.s().r[0] == expected[i], "ARMv5 CLZ counts leading zeros");
    }

    ArmCpuHarness q(ArmArchitecture::V5TE);
    q.Arm({0xE1012050u, 0xE1213050u, 0xE1414050u}); // QADD r2,r0,r1 ; QSUB r3,r0,r1 ; QDADD r4,r0,r1
    q.s().r[0] = 0x7FFFFFF0u;
    q.s().r[1] = 0x00000100u;
    q.Run(1u);
    t.Expect(q.s().r[2] == 0x7FFFFFFFu, "ARMv5 QADD saturates at INT32_MAX");
    t.Expect((q.s().cpsr & kQFlag) != 0u, "ARMv5 QADD sets Q on saturation");
    q.s().cpsr &= ~kQFlag;
    q.Run(1u);
    t.Expect(q.s().r[3] == 0x7FFFFEF0u, "ARMv5 QSUB subtracts without saturating");
    t.Expect((q.s().cpsr & kQFlag) == 0u, "ARMv5 QSUB leaves Q clear without saturation");
    q.s().r[0] = 0u;
    q.s().r[1] = 0xC0000000u; // Doubling -2^30 reaches INT32_MIN exactly.
    q.Run(1u);
    t.Expect(q.s().r[4] == 0x80000000u, "ARMv5 QDADD doubles the second operand");

    ArmCpuHarness v4(ArmArchitecture::V4T);
    v4.Arm({0xE16F0F11u});
    v4.s().r[0] = 0x55u;
    v4.s().r[1] = 1u;
    v4.Run(1u);
    t.Expect(v4.s().r[0] == 0x55u, "ARMv4 does not decode CLZ");
}

void TestArmV5HalfwordMultiplies(TestContext& t) {
    using emugbds::arm::ArmArchitecture;
    ArmCpuHarness h(ArmArchitecture::V5TE);
    h.Arm({
        0xE1600281u, // SMULBB r0, r1, r2
        0xE16005A1u, // SMULTB r0, r1, r5
        0xE1003281u, // SMLABB r0, r1, r2, r3
        0xE12002A1u, // SMULWB r0, r1, r2
        0xE1454281u, // SMLALBB r4, r5, r1, r2
    });
    h.s().r[1] = 0x0003FFFEu; // top = 3, bottom = -2
    h.s().r[2] = 0x00000005u;
    h.Run(1u);
    t.Expect(h.s().r[0] == static_cast<uint32_t>(-10), "ARMv5 SMULBB multiplies signed bottom halves");
    h.s().r[5] = 7u;
    h.Run(1u);
    t.Expect(h.s().r[0] == 21u, "ARMv5 SMULTB uses the top half of Rm");
    h.s().r[3] = 0x7FFFFFFFu;
    h.s().r[2] = 1u;
    h.s().cpsr &= ~kQFlag;
    h.Run(1u);
    t.Expect(h.s().r[0] == 0x7FFFFFFDu, "ARMv5 SMLABB accumulates");
    h.s().r[2] = 0x00000003u;
    h.s().r[1] = 0x00020000u;
    h.Run(1u);
    t.Expect(h.s().r[0] == 6u, "ARMv5 SMULWB keeps the top 32 bits of the 48-bit product");
    h.s().r[4] = 0xFFFFFFFFu;
    h.s().r[5] = 0u;
    h.s().r[1] = 0x00000002u;
    h.s().r[2] = 0x00000003u;
    h.Run(1u);
    t.Expect(h.s().r[4] == 5u && h.s().r[5] == 1u, "ARMv5 SMLALBB carries into RdHi");

    ArmCpuHarness overflow(ArmArchitecture::V5TE);
    overflow.Arm({0xE1003281u}); // SMLABB r0, r1, r2, r3
    overflow.s().r[1] = 2u;
    overflow.s().r[2] = 1u;
    overflow.s().r[3] = 0x7FFFFFFFu;
    overflow.Run(1u);
    t.Expect(overflow.s().r[0] == 0x80000001u, "ARMv5 SMLAxy wraps instead of saturating");
    t.Expect((overflow.s().cpsr & kQFlag) != 0u, "ARMv5 SMLAxy sets Q on accumulate overflow");
}

void TestArmV5BranchesAndInterworking(TestContext& t) {
    using emugbds::arm::ArmArchitecture;
    ArmCpuHarness blx(ArmArchitecture::V5TE);
    blx.Arm({0xFB000000u}); // BLX label with H=1: target = 0 + 8 + 2
    blx.Run(1u);
    t.Expect(blx.s().r[15] == 0x0Au && blx.s().thumb, "ARMv5 BLX label switches to Thumb at a halfword target");
    t.Expect(blx.s().r[14] == 4u, "ARMv5 BLX label sets LR to the next ARM instruction");

    ArmCpuHarness blx_reg(ArmArchitecture::V5TE);
    blx_reg.Arm({0xE12FFF33u}); // BLX r3
    blx_reg.s().r[3] = 0x101u;
    blx_reg.Run(1u);
    t.Expect(blx_reg.s().r[15] == 0x100u && blx_reg.s().thumb && blx_reg.s().r[14] == 4u, "ARMv5 BLX Rm calls with interworking");

    ArmCpuHarness thumb_blx(ArmArchitecture::V5TE);
    thumb_blx.bus.Write16(0x40u, 0xF000u); // BL prefix: LR = 0x44
    thumb_blx.bus.Write16(0x42u, 0xE802u); // BLX suffix: target = (LR + 4) & ~3
    thumb_blx.bus.Write16(0x44u, 0x4798u); // BLX r3 (hi-register form)
    thumb_blx.s().r[15] = 0x40u;
    thumb_blx.cpu.SetThumbState(true);
    thumb_blx.Run(2u);
    t.Expect(thumb_blx.s().r[15] == 0x48u && !thumb_blx.s().thumb, "ARMv5 Thumb BLX suffix switches to ARM");
    t.Expect(thumb_blx.s().r[14] == 0x45u, "ARMv5 Thumb BLX suffix returns to Thumb");
    thumb_blx.s().r[15] = 0x44u;
    thumb_blx.cpu.SetThumbState(true);
    thumb_blx.s().r[3] = 0x200u;
    thumb_blx.Run(1u);
    t.Expect(thumb_blx.s().r[15] == 0x200u && !thumb_blx.s().thumb && thumb_blx.s().r[14] == 0x47u, "ARMv5 Thumb BLX Rs calls ARM code");

    for (const auto architecture : {ArmArchitecture::V4T, ArmArchitecture::V5TE}) {
        const bool v5 = architecture == ArmArchitecture::V5TE;
        ArmCpuHarness ldr(architecture);
        ldr.Arm({0xE590F000u}); // LDR pc, [r0]
        ldr.s().r[0] = 0x100u;
        ldr.bus.Write32(0x100u, 0x301u);
        ldr.Run(1u);
        t.Expect(ldr.s().thumb == v5 && ldr.s().r[15] == 0x300u, "LDR pc interworks only on ARMv5");

        ArmCpuHarness ldm(architecture);
        ldm.Arm({0xE8908000u}); // LDMIA r0, {pc}
        ldm.s().r[0] = 0x100u;
        ldm.bus.Write32(0x100u, 0x301u);
        ldm.Run(1u);
        t.Expect(ldm.s().thumb == v5, "LDM {pc} interworks only on ARMv5");

        ArmCpuHarness pop(architecture);
        pop.bus.Write16(0x40u, 0xBD00u); // POP {pc}
        pop.s().r[15] = 0x40u;
        pop.s().r[13] = 0x100u;
        pop.cpu.SetThumbState(true);
        pop.bus.Write32(0x100u, 0x300u); // Bit 0 clear: ARMv5 returns to ARM, ARMv4 stays in Thumb.
        pop.Run(1u);
        t.Expect(pop.s().thumb == !v5 && pop.s().r[15] == 0x300u, "Thumb POP {pc} interworks only on ARMv5");
    }

    ArmCpuHarness nv(ArmArchitecture::V4T);
    nv.Arm({0xFB000000u});
    nv.Run(1u);
    t.Expect(nv.s().r[15] == 4u && !nv.s().thumb, "ARMv4 treats cond=1111 as never");
}

void TestArmMemoryAdditions(TestContext& t) {
    using emugbds::arm::ArmArchitecture;
    ArmCpuHarness d(ArmArchitecture::V5TE);
    d.Arm({0xE1C020D0u, 0xE1C120F0u}); // LDRD r2, [r0] ; STRD r2, [r1]
    d.s().r[0] = 0x100u;
    d.s().r[1] = 0x200u;
    d.bus.Write32(0x100u, 0x11111111u);
    d.bus.Write32(0x104u, 0x22222222u);
    d.Run(2u);
    t.Expect(d.s().r[2] == 0x11111111u && d.s().r[3] == 0x22222222u, "ARMv5 LDRD loads a register pair");
    t.Expect(d.bus.Read32(0x200u) == 0x11111111u && d.bus.Read32(0x204u) == 0x22222222u, "ARMv5 STRD stores a register pair");

    for (const auto architecture : {ArmArchitecture::V4T, ArmArchitecture::V5TE}) {
        ArmCpuHarness swap(architecture);
        swap.Arm({0xE1002091u, 0xE1403091u}); // SWP r2, r1, [r0] ; SWPB r3, r1, [r0]
        swap.s().r[0] = 0x100u;
        swap.s().r[1] = 0xAABBCCDDu;
        swap.bus.Write32(0x100u, 0x12345678u);
        swap.Run(1u);
        t.Expect(swap.s().r[2] == 0x12345678u && swap.bus.Read32(0x100u) == 0xAABBCCDDu, "SWP exchanges a word");
        swap.Run(1u);
        t.Expect(swap.s().r[3] == 0xDDu && swap.bus.Read8(0x100u) == 0xDDu, "SWPB exchanges a byte");
    }

    ArmCpuHarness pld(ArmArchitecture::V5TE);
    pld.Arm({0xF5D0F000u}); // PLD [r0]
    pld.Run(1u);
    t.Expect(pld.s().r[15] == 4u && pld.cpu.unsupported_arm_stats().generic == 0u, "ARMv5 PLD is a no-op");

    // Base register inside the list.
    for (const auto architecture : {ArmArchitecture::V4T, ArmArchitecture::V5TE}) {
        const bool v5 = architecture == ArmArchitecture::V5TE;
        ArmCpuHarness ldm_first(architecture);
        ldm_first.Arm({0xE8B00003u}); // LDMIA r0!, {r0, r1}: base is not the last register
        ldm_first.s().r[0] = 0x100u;
        ldm_first.bus.Write32(0x100u, 0x55u);
        ldm_first.Run(1u);
        t.Expect(ldm_first.s().r[0] == (v5 ? 0x108u : 0x55u), "LDM base-in-list writeback follows the architecture");

        ArmCpuHarness ldm_last(architecture);
        ldm_last.Arm({0xE8B10003u}); // LDMIA r1!, {r0, r1}: base is the last register
        ldm_last.s().r[1] = 0x100u;
        ldm_last.bus.Write32(0x104u, 0x66u);
        ldm_last.Run(1u);
        t.Expect(ldm_last.s().r[1] == 0x66u, "LDM keeps a loaded base that is the last register");

        ArmCpuHarness stm(architecture);
        stm.Arm({0xE8A10003u}); // STMIA r1!, {r0, r1}: base is not the first register
        stm.s().r[1] = 0x100u;
        stm.Run(1u);
        t.Expect(stm.bus.Read32(0x104u) == (v5 ? 0x100u : 0x108u), "STM stores the old base on ARMv5, the new one on ARMv4");

        ArmCpuHarness thumb_stm(architecture);
        thumb_stm.bus.Write16(0x40u, 0xC103u); // STMIA r1!, {r0, r1}
        thumb_stm.s().r[15] = 0x40u;
        thumb_stm.s().r[1] = 0x100u;
        thumb_stm.cpu.SetThumbState(true);
        thumb_stm.Run(1u);
        t.Expect(thumb_stm.bus.Read32(0x104u) == (v5 ? 0x100u : 0x108u), "Thumb STMIA base-in-list follows the architecture");
    }
}

void TestCpuCycleTiming(TestContext& t) {
    using namespace emugbds::arm;
    // Code at 00xxxxxxh costs 1 cycle; data at 01xxxxxxh costs 5 nonsequential, 2 sequential.
    struct TimedRam final : IBus, ICpuHost {
        std::vector<uint8_t> ram = std::vector<uint8_t>(0x10000u, 0u);
        bool table = false;
        AccessTimes times{};
        TimedRam() {
            for (int code = 0; code < 2; ++code) {
                for (int wide = 0; wide < 2; ++wide) {
                    times.cost[0][code][0][wide] = times.cost[0][code][1][wide] = 1u;
                    times.cost[1][code][0][wide] = 5u;
                    times.cost[1][code][1][wide] = 2u;
                }
            }
        }
        uint8_t Read8(uint32_t a) const override { return ram[a & 0xFFFFu]; }
        uint16_t Read16(uint32_t a) const override { return static_cast<uint16_t>(Read8(a) | (Read8(a + 1u) << 8u)); }
        uint32_t Read32(uint32_t a) const override { return Read16(a) | (static_cast<uint32_t>(Read16(a + 2u)) << 16u); }
        void Write8(uint32_t a, uint8_t v) override { ram[a & 0xFFFFu] = v; }
        void Write16(uint32_t a, uint16_t v) override { Write8(a, static_cast<uint8_t>(v)); Write8(a + 1u, static_cast<uint8_t>(v >> 8u)); }
        void Write32(uint32_t a, uint32_t v) override { Write16(a, static_cast<uint16_t>(v)); Write16(a + 2u, static_cast<uint16_t>(v >> 16u)); }
        uint32_t AccessCycles(uint32_t a, uint32_t, bool sequential, bool) const override {
            return (a >> 24u) == 1u ? (sequential ? 2u : 5u) : 1u;
        }
        const AccessTimes* access_times() const override { return table ? &times : nullptr; }
        bool OnSoftwareInterrupt(uint8_t, uint32_t, bool, std::string&) override { return false; }
    };
    for (const bool table : {false, true}) {
        TimedRam bus;
        bus.table = table;
        ArmCpu cpu(bus, bus, ArmArchitecture::V4T);
        cpu.Reset();
        const uint32_t program[] = {
            0xE3A00001u, // MOV r0, #1          1S
            0xE5921000u, // LDR r1, [r2]        1S + 1N + 1I
            0xE8920018u, // LDMIA r2, {r3, r4}  1S + 1N + 1S + 1I
            0xE0050594u, // MUL r5, r4, r5      1S + 4I (multiplier r5 needs all 4 bytes)
            0xEAFFFFFEu, // B .                 2S + 1N, as is every later round of the loop
        };
        for (uint32_t i = 0u; i < 5u; ++i) {
            bus.Write32(i * 4u, program[i]);
        }
        cpu.state().r[2] = 0x01008000u;
        cpu.state().r[5] = 0x12345678u;
        std::string error;
        uint32_t cycles[5] = {};
        for (uint32_t& c : cycles) {
            cpu.Step(error);
            c = cpu.TakeCycles();
        }
        t.Expect(cycles[0] == 1u && cycles[1] == 7u && cycles[2] == 9u && cycles[3] == 5u && cycles[4] == 3u,
            table ? "instruction cycles from an access table" : "instruction cycles from AccessCycles");
    }

    emugbds::ingba::MemoryBus gba;
    gba.Write16(0x04000204u, 0x000Cu); // WAITCNT: WS0 first access 8 waits
    t.Expect(gba.access_times()->cost[8][0][0][0] == 9u && gba.AccessCycles(0x08000000u, 2u, false, false) == 9u,
        "GBA access table follows WAITCNT");

    emugbds::inds::MemoryBus ds;
    ds.cp15().Write(0u, 9u, 1u, 0u, 0x0200000Au); // DTCM over 02000000h
    ds.cp15().Write(0u, 1u, 0u, 0u, 1u << 16);
    ds.RefreshCpuMaps();
    const AccessTimes& arm9 = *ds.arm9().access_times();
    t.Expect(arm9.dtcm_base == 0x02000000u && arm9.dtcm_size != 0u && ds.arm9().AccessCycles(0x02000000u, 4u, false, false) == 1u,
        "DS ARM9 access table follows the DTCM");
    t.Expect(arm9.cost[2][0][0][1] == ds.arm9().AccessCycles(0x02400000u, 4u, false, false) &&
            arm9.cost[2][0][0][1] == 20u,
        "uncached ARM9 main RAM data costs N32 with the 3-wait penalty, in ARM9 cycles");
}

void TestArmV5CoprocessorTransfers(TestContext& t) {
    using emugbds::arm::ArmArchitecture;
    ArmCpuHarness h(ArmArchitecture::V5TE);
    h.Arm({
        0xEE110F10u, // MRC p15, 0, r0, c1, c0, 0
        0xEE091F11u, // MCR p15, 0, r1, c9, c1, 0
        0xEE11FF10u, // MRC p15, 0, r15, c1, c0, 0: flags only
        0xEE110E10u, // MRC p14, ...: absent coprocessor
    });
    h.s().r[1] = 0x00ABCDEFu;
    h.cp15_read_value = 0xA0000000u;
    h.Run(1u);
    t.Expect(h.s().r[0] == 0xA0000001u, "ARMv5 MRC reads a coprocessor register through the host");
    h.Run(1u);
    t.Expect(h.cp15_written == 0x91ABCDEFu, "ARMv5 MCR writes a coprocessor register through the host");
    h.Run(1u);
    t.Expect((h.s().cpsr >> 28u) == 0xAu && h.s().r[15] == 12u, "ARMv5 MRC to r15 copies only NZCV");
    h.Run(1u);
    t.Expect(h.cpu.unsupported_arm_stats().generic == 1u, "ARMv5 MRC to an absent coprocessor is unsupported");
}

void TestScalarDispatchEquivalence(TestContext& t) {
    using namespace emugbds::arm;
    for (bool v5 : {false, true}) {
        const auto architecture = v5 ? ArmArchitecture::V5TE : ArmArchitecture::V4T;
        const auto check = [&](uint32_t instruction, uint32_t base, bool carry) {
            ArmCpuHarness reference(architecture), fast(architecture);
            for (auto* machine : {&reference, &fast}) {
                for (unsigned reg = 0; reg < 15; ++reg) machine->s().r[reg] = 0x9E3779B9u * (reg + 1u);
                machine->s().r[1] = base;
                machine->s().cpsr |= carry ? (1u << 29u) : 0u;
                machine->Arm({instruction});
                machine->bus.Write32(0x100u, 0xA55A00FFu);
                machine->bus.Write32(0x104u, 0x5AA5FF00u);
            }
            const bool ok = reference.cpu.StepFast();
            const int64_t expected = 1 - static_cast<int64_t>(reference.cpu.TakeCycles());
            int64_t remaining = 1;
            const bool actual = v5 ? fast.cpu.RunNoPrefetch<true>(remaining, [] {}, [](int64_t&) { return false; })
                : fast.cpu.RunNoPrefetch<false>(remaining, [] {}, [](int64_t&) { return false; });
            auto a = core::StateStream::Writer(), b = core::StateStream::Writer();
            reference.cpu.SyncState(a); fast.cpu.SyncState(b);
            t.Expect(ok == actual && remaining == expected && a.data() == b.data(), "scalar dispatch matches the reference instruction and its cycle cost");
        };
        for (unsigned op : {0u, 1u, 2u, 3u, 4u, 5u, 6u, 7u, 12u, 13u, 14u, 15u}) {
            for (unsigned shift : {0u, 1u, 31u}) for (unsigned type = 0; type < 4; ++type)
                for (unsigned rd : {0u, 1u, 15u}) for (bool carry : {false, true})
                    check(0xE0000002u | (op << 21u) | (1u << 16u) | (rd << 12u) | (type << 5u) | (shift << 7u), 0xFFFFFFFFu, carry);
        }
        for (unsigned bits = 0; bits < 32; ++bits) for (unsigned rd : {0u, 1u, 15u}) for (unsigned offset : {0u, 1u, 4u})
            check(0xE4000000u | (bits << 20u) | (1u << 16u) | (rd << 12u) | offset, 0x100u, true);
    }
}

void TestHighBiosInstructionPages(TestContext& t) {
    using namespace emugbds::arm;
    ArmCpuHarness host(ArmArchitecture::V5TE);
    const auto folder = MakeTempRoot() / "bios-code-pages";
    std::filesystem::create_directories(folder);
    const auto image = folder / "synthetic.bin";
    for (bool twl : {false, true}) {
        std::vector<uint8_t> bytes(twl ? 65536 : 4096);
        for (size_t i = 0; i < bytes.size(); i += 4) {
            const uint32_t ops[] = {0xE2800001u + static_cast<uint32_t>((i / 4096) % 7),
                0xE0211002u, 0xE0800003u, 0xE1A04004u}; // ADD immediate, EOR, ADD register, MOV
            const uint32_t add = ops[(i / 4) % 4];
            std::memcpy(bytes.data() + i, &add, 4);
        }
        std::ofstream(image, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        auto reference_bus = std::make_unique<inds::MemoryBus>(twl ? inds::ConsoleModel::Dsi : inds::ConsoleModel::Ds);
        auto fast_bus = std::make_unique<inds::MemoryBus>(twl ? inds::ConsoleModel::Dsi : inds::ConsoleModel::Ds);
        std::string error;
        for (auto* bus : {reference_bus.get(), fast_bus.get()}) {
            t.Expect(bus->LoadBios9(image, error), "synthetic BIOS loads");
            auto& cp15 = bus->cp15();
            cp15.Write(0, 6, 0, 0, 0xFFFF001Fu); // region 0: BIOS, 64 KiB
            cp15.Write(0, 2, 0, 1, 1);
            cp15.Write(0, 1, 0, 0, 1u | (1u << 12));
            bus->RefreshCpuMaps();
        }
        auto& slow_map = *const_cast<FastMemory*>(reference_bus->arm9().fast_memory());
        slow_map.high_bios = nullptr; ++slow_map.revision;
        ArmCpu reference(reference_bus->arm9(), host, ArmArchitecture::V5TE);
        ArmCpu fast(fast_bus->arm9(), host, ArmArchitecture::V5TE);
        const auto snapshot = [](ArmCpu& cpu, inds::MemoryBus& bus) {
            auto writer = core::StateStream::Writer(); cpu.SyncState(writer); bus.cp15().SyncState(writer); return writer.data();
        };
        for (uint32_t start : {0xFFFF0FF0u, 0xFFFF3FF0u, 0xFFFF7FF0u, 0xFFFFBFF0u}) {
            if (!twl && start >= 0xFFFF8000u) continue;
            for (bool cached : {false, true}) {
                for (auto* bus : {reference_bus.get(), fast_bus.get()}) {
                    bus->cp15().Write(0, 2, 0, 1, cached ? 1 : 0);
                    bus->RefreshCpuMaps();
                    bus->cp15().caches().code = {};
                }
                slow_map.high_bios = nullptr; ++slow_map.revision;
                for (auto* cpu : {&reference, &fast}) { cpu->Reset(); cpu->state().r[15] = start; }
                for (int budget : {1, 2, 3, 11, 32, 64, 127, 256}) {
                    int64_t a = budget, b = budget;
                    t.Expect(reference.RunNoPrefetch<true>(a, [] {}, [](int64_t&) { return false; }) &&
                        fast.RunNoPrefetch<true>(b, [] {}, [](int64_t&) { return false; }), "BIOS instruction slices execute");
                    t.Expect(a == b && snapshot(reference, *reference_bus) == snapshot(fast, *fast_bus),
                        "fast BIOS fetch preserves instructions, mirroring, cache tags and cycle counts across page boundaries");
                }
            }
        }
        if (twl) {
            // Lock out the upper 32 KiB after its page has been cached in the interpreter.
            const uint32_t revision = fast_bus->arm9().fast_memory()->revision;
            fast_bus->WriteDsiMemoryControl(1, 0x04004000u, 1, 1);
            t.Expect(fast_bus->arm9().fast_memory()->high_bios_size == 0x8000u &&
                fast_bus->arm9().fast_memory()->revision != revision, "DSi BIOS lockout invalidates fast instruction pages");
        }
        fast_bus->cp15().Write(0, 9, 1, 0, 0xFFFF000Au); // DTCM over the BIOS window
        fast_bus->cp15().Write(0, 1, 0, 0, fast_bus->cp15().control() | (1u << 16));
        fast_bus->RefreshCpuMaps();
        fast_bus->arm9().Write32(0xFFFF0000u, 0xE2800009u); // ADD r0,r0,#9 in DTCM
        fast.Reset(); fast.state().r[15] = 0xFFFF0000u;
        int64_t budget = 1;
        fast.RunNoPrefetch<true>(budget, [] {}, [](int64_t&) { return false; });
        t.Expect(!fast_bus->arm9().fast_memory()->high_bios && fast.state().r[0] == 9,
            "a high DTCM overlay retains priority over BIOS instruction pages");
    }
    std::filesystem::remove_all(folder);
}

} // namespace

std::vector<NamedTest> ArmTests() {
    return {
        {"arm_v5_clz_and_saturation", &TestArmV5ClzAndSaturation},
        {"arm_v5_halfword_multiplies", &TestArmV5HalfwordMultiplies},
        {"arm_v5_branches_and_interworking", &TestArmV5BranchesAndInterworking},
        {"arm_memory_additions", &TestArmMemoryAdditions},
        {"cpu_cycle_timing", &TestCpuCycleTiming},
        {"arm_v5_coprocessor_transfers", &TestArmV5CoprocessorTransfers},
        {"arm_v4_edge_cases_and_pipeline", &TestArmV4EdgeCasesAndPipeline},
        {"high_bios_instruction_pages", &TestHighBiosInstructionPages},
        {"scalar_dispatch_equivalence", &TestScalarDispatchEquivalence},
    };
}

} // namespace emugbds::tests
