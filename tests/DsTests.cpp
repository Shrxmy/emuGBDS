#include "TestSupport.h"
#include "emugbds/nds/NdsCartridgeHeader.h"

namespace emugbds::tests {
namespace {

void TestIndsMemoryBus(TestContext& t) {
    const auto dir = MakeTempRoot() / "inds-memory-bus";
    std::filesystem::create_directories(dir);

    const auto bios7 = dir / "nds7.bin";
    const auto bios9 = dir / "nds9.bin";
    const auto slot2 = dir / "test.gba";
    const auto bios7_bytes = BuildBytes(0x100u, 0x10);
    const auto bios9_bytes = BuildBytes(0x200u, 0x20);
    const auto slot2_bytes = BuildSyntheticGbaRom();
    WriteFile(bios7, bios7_bytes);
    WriteFile(bios9, bios9_bytes);
    WriteFile(slot2, slot2_bytes);

    emugbds::inds::MemoryBus bus;
    std::string error;
    t.Expect(bus.LoadBios7(bios7, error), "inds bus loads ARM7 BIOS");
    error.clear();
    t.Expect(bus.LoadBios9(bios9, error), "inds bus loads ARM9 BIOS");
    error.clear();
    t.Expect(bus.LoadSlot2Rom(slot2, error), "inds bus loads Slot-2 ROM");

    auto& arm9 = bus.arm9();
    auto& arm7 = bus.arm7();
    t.Expect(arm7.Read8(0x00000000u) == bios7_bytes[0], "inds ARM7 BIOS mapping works");
    t.Expect(arm9.Read8(0x00000000u) == 0u, "inds ARM9 does not see the ARM7 BIOS");
    t.Expect(arm9.Read8(kDsArm9BiosBase) == bios9_bytes[0], "inds ARM9 BIOS mapping works");
    t.Expect(arm9.Read8(kDsArm9BiosBase + 0x8000u) == 0u, "inds ARM9 BIOS is not mirrored past its 32 KiB region");
    t.Expect(arm9.Read8(kDsSlot2Base) == slot2_bytes[0] && arm7.Read8(kDsSlot2Base) == slot2_bytes[0], "inds Slot-2 mapping works");
    t.Expect(
        arm9.Read8(kDsSlot2Base + static_cast<uint32_t>(slot2_bytes.size()) + 7u) == slot2_bytes[7],
        "inds Slot-2 wrap mapping works");

    arm9.Write8(kDsMainRamBase + 0x24u, 0xA5);
    t.Expect(arm7.Read8(kDsMainRamBase + 0x24u) == 0xA5, "inds main RAM is shared by both CPUs");
    t.Expect(arm9.Read8(kDsMainRamBase + 0x00400024u) == 0xA5, "inds main RAM mirrors every 4 MiB");
    arm7.Write8(kDsSharedWramBase + 0x42u, 0x5A);
    t.Expect(arm7.Read8(kDsSharedWramBase + 0x42u) == 0x5A, "inds shared WRAM read/write works");
    arm7.Write32(0x03800010u, 0x12345678u);
    t.Expect(arm7.Read32(0x0380FFF0u + 0x20u) == 0x12345678u, "inds ARM7 WRAM mirrors every 64 KiB");

    t.Expect(arm9.Read32(0x04000700u) == 0u, "inds unemulated I/O reads as zero");
    t.Expect(bus.arm9_unmapped().reads.count(0x04000700u) == 1u, "inds logs unemulated I/O reads");
    arm9.Write16(0x0B000000u, 0x7FFFu);
    t.Expect(bus.arm9_unmapped().writes.count(0x0B000000u) == 1u, "inds logs writes to unemulated memory by block");
    const size_t logged = bus.arm9_unmapped().reads.size();
    const uint8_t* const peeked = bus.DebugPeek(true, kDsMainRamBase + 0x24u);
    t.Expect(peeked != nullptr && *peeked == 0xA5u && bus.DebugPeek(false, 0x03800010u) != nullptr, "inds debug peek sees plain memory");
    t.Expect(bus.DebugPeek(true, 0x06000000u) == nullptr && bus.DebugPeek(true, 0x04000208u) == nullptr && bus.DebugPeek(false, 0x04000208u) == nullptr &&
        bus.arm9_unmapped().reads.size() == logged && bus.arm7_unmapped().reads.empty(), "and neither touches I/O nor logs what is not mapped");

    bus.ClearSlot2Rom();
    t.Expect(arm9.Read8(kDsSlot2Base) == 0x00, "inds clear slot2 ROM removes mapping");
}

void TestIndsCp15AndTcm(TestContext& t) {
    emugbds::inds::MemoryBus bus;
    auto& cp15 = bus.cp15();
    auto& arm9 = bus.arm9();
    uint32_t value = 0u;
    t.Expect(cp15.Read(0u, 0u, 0u, 0u, value) && value == 0x41059461u, "CP15 main ID is the ARM946 rev 1");
    t.Expect(cp15.Read(0u, 0u, 0u, 2u, value) && value == 0x00140180u, "CP15 reports 32K ITCM and 16K DTCM");
    t.Expect(cp15.exception_base() == 0xFFFF0000u, "CP15 resets with high exception vectors");
    t.Expect(!cp15.Write(1u, 1u, 0u, 0u, 0u), "CP15 rejects opcode1 != 0");

    cp15.Write(0u, 1u, 0u, 0u, 0xFFFFFFFFu);
    cp15.Read(0u, 1u, 0u, 0u, value);
    t.Expect(value == 0x000FF0FDu, "CP15 control keeps only the DS-writable bits");
    cp15.Write(0u, 1u, 0u, 0u, 0x00000000u);
    cp15.Read(0u, 1u, 0u, 0u, value);
    t.Expect(value == 0x00000078u && cp15.exception_base() == 0u, "CP15 control bits 3-6 stay set");

    arm9.Write32(0x00000010u, 0xAAAAAAAAu);
    t.Expect(arm9.Read32(0x00000010u) == 0u, "ITCM is not mapped while disabled");
    cp15.Write(0u, 9u, 1u, 1u, 0x0000000Eu); // ITCM virtual size 64 KiB from 0
    cp15.Write(0u, 9u, 1u, 0u, 0x0080000Au); // DTCM 16 KiB at 00800000h, outside the ITCM window
    cp15.Write(0u, 1u, 0u, 0u, (1u << 16) | (1u << 18));
    arm9.Write32(0x00000010u, 0x11223344u);
    t.Expect(arm9.Read32(0x00008010u) == 0x11223344u, "ITCM mirrors its 32 KiB across the virtual size");
    t.Expect(arm9.Read32(0x00010010u) == 0u, "ITCM ends at its virtual size");
    arm9.Write32(0x00800020u, 0x55667788u);
    t.Expect(arm9.Read32(0x00800020u) == 0x55667788u && arm9.Read32(0x00000020u) == 0u, "DTCM maps at its programmed base");
    t.Expect(arm9.Read32(0x00804020u) == 0u, "DTCM ends at its virtual size");
    t.Expect(bus.arm7().Read32(0x00800020u) == 0u, "the ARM7 has no TCM");

    cp15.Write(0u, 9u, 1u, 0u, 0x0000000Au); // Move DTCM under ITCM: ITCM wins.
    t.Expect(arm9.Read32(0x00000010u) == 0x11223344u, "ITCM has priority over an overlapping DTCM");

    // Load mode: writes land in the TCM, reads see the memory underneath.
    cp15.Write(0u, 9u, 1u, 0u, 0x0200000Au); // DTCM 16 KiB over main RAM
    arm9.Write32(0x02000040u, 0x0000AAAAu);
    cp15.Write(0u, 1u, 0u, 0u, (1u << 16) | (1u << 17) | (1u << 18));
    arm9.Write32(0x02000040u, 0x0000BBBBu);
    t.Expect(arm9.Read32(0x02000040u) == 0u, "DTCM load mode reads the memory underneath");
    cp15.Write(0u, 1u, 0u, 0u, (1u << 16) | (1u << 18));
    t.Expect(arm9.Read32(0x02000040u) == 0xBBBBu, "DTCM load mode still writes into the DTCM");

    cp15.Write(0u, 9u, 1u, 1u, 0x0000002Eu); // N=23: ITCM covers the whole 4 GiB
    arm9.Write32(0x00007FFCu, 0xCD000000u);
    t.Expect(arm9.Read8(0xFFFFFFFFu) == 0xCDu, "a 4 GiB ITCM window includes the last byte");

    t.Expect(!cp15.ConsumeHaltRequest(), "CP15 has no pending halt");
    cp15.Write(0u, 7u, 0u, 4u, 0u);
    t.Expect(cp15.ConsumeHaltRequest() && !cp15.ConsumeHaltRequest(), "CP15 wait-for-interrupt requests one halt");
}

void TestIndsWramcnt(TestContext& t) {
    emugbds::inds::MemoryBus bus;
    auto& arm9 = bus.arm9();
    auto& arm7 = bus.arm7();
    t.Expect(arm7.Read8(0x04000241u) == 3u, "WRAMSTAT starts with all shared WRAM on the ARM7");
    arm7.Write32(0x03000000u, 0x0000AAAAu); // First 16K
    arm7.Write32(0x03004000u, 0x0000BBBBu); // Second 16K
    arm7.Write32(0x03800000u, 0x0000CCCCu); // ARM7 WRAM
    t.Expect(arm9.Read32(0x03000000u) == 0u, "WRAMCNT 3: the ARM9 has no shared WRAM");

    arm9.Write8(0x04000247u, 0u);
    t.Expect(arm9.Read32(0x03004000u) == 0xBBBBu && arm9.Read8(0x04000247u) == 0u, "WRAMCNT 0: the ARM9 sees all 32K");
    t.Expect(arm7.Read32(0x03000000u) == 0xCCCCu, "WRAMCNT 0: the ARM7 sees its own WRAM there");
    arm9.Write8(0x04000247u, 1u);
    t.Expect(arm9.Read32(0x03000000u) == 0xBBBBu && arm7.Read32(0x03000000u) == 0xAAAAu, "WRAMCNT 1: ARM9 2nd 16K, ARM7 1st 16K");
    arm9.Write8(0x04000247u, 2u);
    t.Expect(arm9.Read32(0x03000000u) == 0xAAAAu && arm7.Read32(0x03000000u) == 0xBBBBu, "WRAMCNT 2: ARM9 1st 16K, ARM7 2nd 16K");
    t.Expect(arm7.Read8(0x04000241u) == 2u, "WRAMSTAT reports the ARM9's WRAMCNT");
    t.Expect(arm9.Read32(0x04000244u) == 0x02000000u, "a wide I/O read keeps the implemented byte lanes");
    t.Expect(arm7.Read32(0x04000240u) == 0x00000200u, "WRAMSTAT keeps its lane in a wide ARM7 read");
}

void TestIndsTimers(TestContext& t) {
    emugbds::inds::Timers timers;
    timers.Reset();
    timers.WriteWord(0x0u, 0x00C0FFFEu, 0xFFFFFFFFu); // TM0: reload FFFEh, IRQ, start, F/1
    t.Expect((timers.ReadWord(0x0u) & 0xFFFFu) == 0xFFFEu, "DS timer start loads the reload value");
    t.Expect(timers.Advance(1u) == 0u && (timers.ReadWord(0x0u) & 0xFFFFu) == 0xFFFFu, "DS timer counts at F/1");
    t.Expect(timers.Advance(1u) == (1u << 3), "DS timer overflow requests IRQ 3");
    timers.WriteWord(0x4u, 0x00C4FFFFu, 0xFFFFFFFFu); // TM1: count-up, IRQ, start, reload FFFFh
    t.Expect(timers.Advance(2u) == ((1u << 3) | (1u << 4)), "DS count-up timer ticks on the lower timer's overflow");
    timers.WriteWord(0x8u, 0x00810000u, 0xFFFFFFFFu); // TM2: F/64, no IRQ
    timers.Advance(63u);
    t.Expect((timers.ReadWord(0x8u) & 0xFFFFu) == 0u, "DS F/64 timer waits for 64 cycles");
    timers.Advance(1u);
    t.Expect((timers.ReadWord(0x8u) & 0xFFFFu) == 1u, "DS F/64 timer ticks after 64 cycles");
    timers.Reset();
    timers.WriteWord(0x0u, 0x0083FFFFu, 0xFFFFFFFFu); // F/1024, one tick from overflow
    timers.Advance(1000u);
    t.Expect(timers.CyclesUntilOverflow() == 24u, "the distance to an overflow counts the part of a tick already gone");
    timers.WriteWord(0x0u, 0x00800000u, 0xFFFF0000u); // F/1 while running
    t.Expect(timers.CyclesUntilOverflow() == 0u, "a faster prescaler never puts the overflow further away");
}

void TestIndsIpc(TestContext& t) {
    emugbds::inds::Ipc ipc;
    ipc.Reset();
    ipc.WriteSync(0, 0x0500u, 0xFFFFu);
    t.Expect((ipc.ReadSync(1) & 0xFu) == 5u && (ipc.ReadSync(0) & 0xF00u) == 0x500u, "IPCSYNC output reaches the other CPU");
    ipc.WriteSync(0, 0x2000u, 0xFFFFu);
    t.Expect(ipc.TakeIrqs(1) == 0u, "IPCSYNC IRQ needs the receiver's enable bit");
    ipc.WriteSync(1, 0x4000u, 0xFFFFu);
    ipc.WriteSync(0, 0x2000u, 0xFFFFu);
    t.Expect(ipc.TakeIrqs(1) == emugbds::inds::Ipc::kSyncIrq, "IPCSYNC bit 13 raises the remote IRQ");

    ipc.WriteFifoControl(0, 0x8000u, 0xFFFFu);          // ARM9: enable
    ipc.WriteFifoControl(1, 0x8000u | 0x0400u, 0xFFFFu); // ARM7: enable + recv-not-empty IRQ
    t.Expect((ipc.ReadFifoControl(1) & 0x0100u) != 0u, "ARM7 receive FIFO starts empty");
    ipc.Send(0, 0x11111111u);
    ipc.Send(0, 0x22222222u);
    t.Expect(ipc.TakeIrqs(1) == emugbds::inds::Ipc::kRecvNotEmptyIrq, "receive-not-empty IRQ fires once on the edge");
    t.Expect(ipc.Receive(1) == 0x11111111u && ipc.Receive(1) == 0x22222222u, "IPC FIFO is first in, first out");
    t.Expect(ipc.Receive(1) == 0x22222222u && (ipc.ReadFifoControl(1) & 0x4000u) != 0u, "empty FIFO read repeats the last word and flags an error");
    for (int i = 0; i < 17; ++i) {
        ipc.Send(0, static_cast<uint32_t>(i));
    }
    t.Expect((ipc.ReadFifoControl(0) & 0x4002u) == 0x4002u, "sending to a full FIFO flags an error");
    ipc.WriteFifoControl(0, 0x8008u | 0x4000u, 0xFFFFu); // clear send FIFO, acknowledge error
    t.Expect((ipc.ReadFifoControl(0) & 0x4001u) == 0x0001u, "FIFO clear empties it and the error acknowledges");
}

void TestIndsIoInterruptsAndDma(TestContext& t) {
    emugbds::inds::MemoryBus bus;
    auto& arm9 = bus.arm9();
    auto& io = bus.io();
    arm9.Write32(0x04000210u, 0x00000005u); // IE: VBlank + VCount
    arm9.Write16(0x04000004u, 0x0A28u);     // DISPSTAT: VBlank + VCount IRQ, LYC 10
    arm9.Write32(0x04000208u, 1u);          // IME
    io.StartLine(10u);
    t.Expect((arm9.Read16(0x04000004u) & 0x4u) != 0u && arm9.Read16(0x04000006u) == 10u, "VCOUNT match sets the flag");
    t.Expect(arm9.Read32(0x04000214u) == 0x4u && io.IrqAsserted(0), "VCOUNT match requests its IRQ");
    io.StartLine(192u);
    t.Expect((arm9.Read16(0x04000004u) & 0x1u) != 0u && arm9.Read32(0x04000214u) == 0x5u, "line 192 starts V-Blank with its IRQ");
    arm9.Write32(0x04000214u, 0x4u);
    t.Expect(arm9.Read32(0x04000214u) == 0x1u, "IF is acknowledged by writing 1");
    t.Expect(!io.IrqAsserted(1), "the ARM7 has its own interrupt controller");

    // Immediate DMA copies main RAM; DMA never sees the DTCM.
    arm9.Write32(0x02000100u, 0xCAFEF00Du);
    bus.cp15().Write(0u, 9u, 1u, 0u, 0x0200000Au); // DTCM over 02000000h
    bus.cp15().Write(0u, 1u, 0u, 0u, 1u << 16);
    arm9.Write32(0x02000100u, 0x0BADBEEFu);       // Lands in DTCM only
    arm9.Write32(0x040000D4u, 0x02000100u);       // DMA3 SAD
    arm9.Write32(0x040000D8u, 0x02100000u);       // DMA3 DAD
    arm9.Write32(0x040000DCu, 0x84000001u);       // enable, 32-bit, immediate, 1 word
    t.Expect(arm9.Read32(0x02100000u) == 0xCAFEF00Du, "ARM9 DMA reads main RAM underneath the DTCM");
    t.Expect((arm9.Read32(0x040000DCu) & 0x80000000u) == 0u, "immediate DMA clears its enable bit");

    arm9.Write32(0x040000C8u, 0x02100000u);       // DMA2 SAD
    arm9.Write32(0x040000CCu, 0x02100010u);       // DMA2 DAD
    arm9.Write32(0x040000D0u, 0x8C000001u);       // enable, 32-bit, V-Blank start (mode 1)
    t.Expect(arm9.Read32(0x02100010u) == 0u, "V-Blank DMA waits for V-Blank");
    io.StartLine(192u);
    t.Expect(arm9.Read32(0x02100010u) == 0xCAFEF00Du, "V-Blank DMA runs at line 192");

    arm9.Write16(0x04000004u, 0xC008u);           // LYC = 192, V-Blank IRQ enable
    arm9.Write32(0x040000BCu, 0x04000004u);       // DMA1 SAD: DISPSTAT
    arm9.Write32(0x040000C0u, 0x02100020u);       // DMA1 DAD
    arm9.Write32(0x040000C4u, 0x88000001u);       // enable, 16-bit, V-Blank start, 1 unit
    io.StartLine(191u);
    io.StartLine(192u);
    t.Expect((arm9.Read16(0x02100020u) & 0x4u) != 0u, "V-Blank DMA sees the VCOUNT match of line 192");

    // Start mode 3, by the GBA's video capture: a row of VCOUNT per line, from line 2 to 193.
    arm9.Write32(0x040000B0u, 0x04000006u);       // DMA0 SAD: VCOUNT
    arm9.Write32(0x040000B4u, 0x02100100u);       // DMA0 DAD
    arm9.Write32(0x040000B8u, 0x9B000001u);       // enable, 16-bit, start of display, repeat, source fixed, 1 unit
    for (uint16_t line = 0u; line < 194u; ++line) {
        io.StartLine(line);
    }
    t.Expect(arm9.Read16(0x02100100u) == 2u && arm9.Read16(0x02100100u + 191u * 2u) == 193u && (arm9.Read32(0x040000B8u) >> 31u) == 1u,
        "start of display DMA runs once a line");
    io.StartLine(194u);
    t.Expect(arm9.Read16(0x02100100u + 192u * 2u) == 0u && (arm9.Read32(0x040000B8u) >> 31u) == 0u, "and turns itself off after the last line");

    // Divider and square root (GBATEK "DS Maths"): how long they are busy.
    arm9.Write32(0x04000290u, 100u);
    arm9.Write32(0x04000298u, 7u);
    arm9.Write32(0x040002B8u, 81u);
    t.Expect((arm9.Read16(0x04000280u) & 0x8000u) != 0u && (arm9.Read16(0x040002B0u) & 0x8000u) != 0u, "they are busy at first");
    io.AdvanceTimers(13u);
    t.Expect((arm9.Read16(0x04000280u) & 0x8000u) != 0u && (arm9.Read16(0x040002B0u) & 0x8000u) == 0u && arm9.Read32(0x040002B4u) == 9u, "13 cycles for a root");
    io.AdvanceTimers(5u);
    t.Expect((arm9.Read16(0x04000280u) & 0x8000u) == 0u && arm9.Read32(0x040002A0u) == 14u, "18 for 32 bits by 32");
}

void TestIndsIrqWakesHaltedArm9(TestContext& t) {
    const auto dir = MakeTempRoot() / "inds-irq";
    std::filesystem::create_directories(dir);
    const auto nds = dir / "irq.nds";
    const uint32_t spin = EncodeBranchRelativeWords(-2);
    // Handler (copied to ITCM 18h): acknowledge V-Blank, mark r6, return.
    std::vector<uint32_t> arm9(0x60u, 0u);
    auto at = [&](uint32_t offset, uint32_t word) { arm9[offset / 4u] = word; };
    at(0x00u, EncodeLdrLiteralAt(0u, 0x00u, 0x100u));  // r0 = handler source
    at(0x04u, EncodeMovImm(1u, 0x18u));                // r1 = IRQ vector (low vectors)
    at(0x08u, EncodeLdmiaWriteback(0u, 0x003Cu));      // copy 8 words: r2-r5 twice
    at(0x0Cu, EncodeStmiaWriteback(1u, 0x003Cu));
    at(0x10u, EncodeLdmiaWriteback(0u, 0x003Cu));
    at(0x14u, EncodeStmiaWriteback(1u, 0x003Cu));
    at(0x18u, 0xEE112F10u);                            // MRC p15, 0, r2, c1, c0, 0
    at(0x1Cu, 0xE3C22A02u);                            // BIC r2, r2, #2000h (low vectors)
    at(0x20u, 0xEE012F10u);                            // MCR p15, 0, r2, c1, c0, 0
    at(0x24u, EncodeLdrLiteralAt(0u, 0x24u, 0x104u));  // r0 = DISPSTAT
    at(0x28u, EncodeMovImm(1u, 8u));
    at(0x2Cu, EncodeStrhImm(1u, 0u, 0u));              // V-Blank IRQ enable
    at(0x30u, EncodeLdrLiteralAt(0u, 0x30u, 0x108u));  // r0 = IME
    at(0x34u, EncodeMovImm(1u, 1u));
    at(0x38u, EncodeStrReg(1u, 0u, 0u));               // IME = 1
    at(0x3Cu, EncodeStrReg(1u, 0u, 8u));               // IE = V-Blank
    at(0x40u, 0xE321F01Fu);                            // MSR CPSR_c, #1Fh: IRQs on
    at(0x44u, 0xEE070F90u);                            // MCR p15, 0, r0, c7, c0, 4: wait for interrupt
    at(0x48u, EncodeMovImm(7u, 0x55u));                // runs after the IRQ returns
    at(0x4Cu, spin);
    // Handler words at 100h-ish source; literals after them.
    at(0x80u, EncodeLdrLiteralAt(0u, 0x00u, 0x14u));   // (relative to 18h) r0 = IF
    at(0x84u, EncodeMovImm(1u, 1u));
    at(0x88u, EncodeStrReg(1u, 0u, 0u));               // acknowledge V-Blank
    at(0x8Cu, EncodeMovImm(6u, 0x99u));
    at(0x90u, EncodeSubImmSetFlags(15u, 14u, 4u));     // SUBS pc, lr, #4
    at(0x94u, 0x04000214u);
    at(0x100u, 0x02000080u);
    at(0x104u, 0x04000004u);
    at(0x108u, 0x04000208u);
    arm9.resize(0x110u / 4u);
    WriteFile(nds, BuildDualCpuNdsRom(arm9, {spin}));

    emugbds::inds::Core core;
    if (!BootSyntheticDs(t, core, nds)) {
        return;
    }
    std::string error;
    t.Expect(core.RunFrame(error), "inds IRQ core runs a frame");
    t.Expect(core.arm9().r[6] == 0x99u, "V-Blank IRQ enters the ARM9 handler through the vector");
    t.Expect(core.arm9().r[7] == 0x55u && !core.arm9_halted(), "the IRQ wakes the halted ARM9 and returns to its code");
    t.Expect((core.arm9().cpsr & 0x1Fu) == 0x1Fu, "the handler returns to System mode");
}

// The LCD's interrupts come on the cycle, not at the end of some slice of the emulation: a program that waits for H-Blank
// sees every line take the same time.
void TestIndsInterruptTiming(TestContext& t) {
    const auto dir = MakeTempRoot() / "inds-irq-timing";
    std::filesystem::create_directories(dir);
    const uint32_t spin = EncodeBranchRelativeWords(-2);
    WriteFile(dir / "x.nds", BuildDualCpuNdsRom({
        0xE3A00301u, // mov r0, #4000000h
        0xE3A01010u, // mov r1, #10h
        0xE1C010B4u, // strh r1, [r0, #4]: H-Blank IRQ on
        0xE2802C02u, // add r2, r0, #200h
        0xE3A01001u, // mov r1, #1
        0xE5821008u, // str r1, [r2, #8]: IME (the CPSR keeps interrupts off, so they only end the wait)
        0xE3A01002u, // mov r1, #2
        0xE5821010u, // str r1, [r2, #10h]: IE
        0xE2803C01u, // add r3, r0, #100h
        0xE3A04502u, // mov r4, #800000h
        0xE5834000u, // str r4, [r3]: timer 0 counts every cycle
        0xE3A05621u, // mov r5, #2100000h
        0xEE070F90u, // wait for interrupt
        0xE1D360B0u, // ldrh r6, [r3]
        0xE5821014u, // str r1, [r2, #14h]: acknowledge
        0xE0C560B2u, // strh r6, [r5], #2
        0xEAFFFFFAu, // b to the wait
    }, {spin}));
    emugbds::inds::Core core;
    std::string error;
    if (!BootSyntheticDs(t, core, dir / "x.nds") || !core.RunFrame(error)) {
        return;
    }
    auto& arm9 = const_cast<emugbds::inds::MemoryBus&>(core.memory()).arm9();
    uint32_t steady = 0u;
    for (uint32_t line = 1u; line < 263u; ++line) {
        const uint16_t before = arm9.Read16(0x02100000u + line * 2u - 2u);
        const uint16_t after = arm9.Read16(0x02100000u + line * 2u);
        steady += static_cast<uint16_t>(after - before) == 2130u ? 1u : 0u;
    }
    t.Expect(steady == 262u, "355 dots of 6 cycles from every H-Blank to the next: " + std::to_string(steady) + " of 262");
}

void TestIndsCaches(TestContext& t) {
    using emugbds::arm::CacheModel;
    emugbds::arm::CacheTags<32u> tags;
    t.Expect(!tags.Touch(0x02000000u) && tags.Touch(0x0200001Fu) && !tags.Touch(0x02000020u), "a cache line is 32 bytes");
    for (uint32_t way = 1u; way < 4u; ++way) {
        tags.Touch(0x02000000u + way * 1024u);
    }
    t.Expect(tags.Touch(0x02000000u), "four lines of one set fit");
    tags.Touch(0x02000000u + 4u * 1024u);
    t.Expect(!tags.Touch(0x02000000u), "the fifth replaces the oldest");

    emugbds::inds::MemoryBus bus;
    auto& cp15 = bus.cp15();
    const auto cacheable = [&](uint32_t address) {
        cp15.RefreshCacheable();
        return cp15.caches().cacheable[(address >> 12u) & 0xFFFu];
    };
    cp15.Write(0u, 6u, 1u, 0u, 0x0200002Bu);  // region 1: 4 MiB from 02000000h
    cp15.Write(0u, 6u, 2u, 0u, 0x02100017u);  // region 2: 4 KiB at 02100000h, on top
    cp15.Write(0u, 2u, 0u, 0u, 0x02u);        // data: region 1
    cp15.Write(0u, 2u, 0u, 1u, 0x02u);        // code: region 1
    cp15.Write(0u, 1u, 0u, 0u, (1u << 2) | (1u << 12));
    t.Expect(cacheable(0x02000000u) == 0u, "nothing is cached without the protection unit");
    cp15.Write(0u, 1u, 0u, 0u, 1u | (1u << 2) | (1u << 12));
    t.Expect(cacheable(0x02000000u) == (CacheModel::kCacheData | CacheModel::kCacheCode), "a cacheable region is cached");
    t.Expect(cacheable(0x02100000u) == 0u && cacheable(0x02101000u) != 0u, "the higher region decides where two overlap");
    t.Expect(cacheable(0x02400000u) == 0u, "memory outside every region is not cached");
    cp15.Write(0u, 1u, 0u, 0u, 1u | (1u << 2));
    t.Expect(cacheable(0x02000000u) == CacheModel::kCacheData, "the caches are enabled one by one");
    cp15.caches().data.Touch(0x02000040u);
    cp15.caches().code.Touch(0x02000040u);
    cp15.Write(0u, 7u, 6u, 1u, 0x02000040u);
    t.Expect(!cp15.caches().data.Touch(0x02000040u) && cp15.caches().code.Touch(0x02000040u), "invalidating a data line leaves the code cache alone");
    cp15.Write(0u, 7u, 5u, 0u, 0u);
    t.Expect(!cp15.caches().code.Touch(0x02000040u), "invalidating the whole code cache empties it");

    // Two passes over 768 bytes of main RAM with LDM in a loop, timed by the ARM9: only the second cached pass is fast.
    const auto time_reads = [&](bool cached, const char* name) {
        std::vector<uint32_t> code(0x60u, 0u);
        uint32_t at = 0u;
        const auto emit = [&](uint32_t word) { code[at++] = word; };
        const auto literal = [&](uint32_t rd, uint32_t slot) { emit(EncodeLdrLiteralAt(rd, at * 4u, 0x140u + slot * 4u)); };
        literal(0u, 0u);
        emit(0xEE060F11u);                    // MCR p15,0,r0,c6,c1,0
        emit(EncodeMovImm(0u, 2u));
        emit(0xEE020F10u);                    // MCR p15,0,r0,c2,c0,0
        emit(0xEE020F30u);                    // MCR p15,0,r0,c2,c0,1
        emit(0xEE110F10u);                    // MRC p15,0,r0,c1,c0,0
        emit(0xE3C00001u);                    // BIC r0,r0,#1
        emit(0xE3C00004u);                    // BIC r0,r0,#4
        emit(0xE3C00A01u);                    // BIC r0,r0,#1000h
        if (cached) {
            emit(0xE3800005u);                // ORR r0,r0,#5 (protection unit, data cache)
            emit(0xE3800A01u);                // ORR r0,r0,#1000h (code cache)
        }
        emit(0xEE010F10u);                    // MCR p15,0,r0,c1,c0,0
        literal(8u, 1u);                      // timer 0
        literal(1u, 2u);
        emit(EncodeStrReg(1u, 8u, 0u));       // start, F/1
        for (uint32_t pass = 0u; pass < 2u; ++pass) {
            literal(2u, 3u);                  // buffer
            emit(EncodeMovImm(3u, 32u));
            emit(EncodeLdrhImm(4u + pass * 2u, 8u, 0u));
            emit(0xE8B25E01u);                // LDMIA r2!,{r0,r9-r12,r14}
            emit(EncodeSubImmSetFlags(3u, 3u, 1u));
            emit((EncodeBranchRelativeWords(-4) & 0x0FFFFFFFu) | 0x10000000u);
            emit(EncodeLdrhImm(5u + pass * 2u, 8u, 0u));
        }
        emit(EncodeBranchRelativeWords(-2));
        code[0x50u] = 0x0200002Bu;
        code[0x51u] = 0x04000100u;
        code[0x52u] = 0x00800000u;
        code[0x53u] = 0x02200000u;
        const auto path = MakeTempRoot() / "inds-caches" / (std::string(name) + ".nds");
        WriteFile(path, BuildDualCpuNdsRom(code, {EncodeBranchRelativeWords(-2)}));
        emugbds::inds::Core core;
        std::string error;
        std::array<uint32_t, 2> passes{};
        if (BootSyntheticDs(t, core, path) && core.RunFrame(error)) {
            passes = {core.arm9().r[5] - core.arm9().r[4], core.arm9().r[7] - core.arm9().r[6]};
        }
        return passes;
    };
    const auto uncached = time_reads(false, "uncached");
    const auto cached = time_reads(true, "cached");
    t.Expect(uncached[0] != 0u && uncached[1] - uncached[0] + 1u <= 2u, "uncached reads always take the same time");
    t.Expect(cached[0] >= cached[1] + 24u * 20u, "the first pass over cached memory loads its lines");
    t.Expect(cached[1] >= 32u * 4u && cached[1] < 32u * 8u, "the second pass, its LDMs and taken branches included, hits the caches");
}

void TestKeypadInterrupts(TestContext& t) {
    constexpr uint32_t kKeypad = 1u << 12;
    emugbds::inds::MemoryBus ds;
    auto& arm7 = ds.arm7();
    const auto ds_irq = [&] {
        const bool raised = (arm7.Read32(0x04000214u) & kKeypad) != 0u;
        arm7.Write32(0x04000214u, kKeypad);
        return raised;
    };
    arm7.Write16(0x04000132u, 0x4003u); // A or B
    ds.io().SetKeys(0u);
    t.Expect(!ds_irq(), "no keypad IRQ without a button");
    ds.io().SetKeys(1u);
    t.Expect(ds_irq(), "DS keypad IRQ when any selected button goes down");
    ds.io().SetKeys(1u);
    ds.io().SetKeys(3u);
    t.Expect(!ds_irq(), "DS keypad IRQ does not repeat while the condition stays met");
    ds.io().SetKeys(0u);
    arm7.Write16(0x04000132u, 0xC003u); // A and B
    ds.io().SetKeys(1u);
    t.Expect(!ds_irq(), "the AND condition needs every selected button");
    ds.io().SetKeys(3u);
    t.Expect(ds_irq(), "DS keypad IRQ once all selected buttons are down");
    t.Expect((ds.arm9().Read32(0x04000214u) & kKeypad) == 0u, "each DS CPU has its own keypad IRQ");

    emugbds::ingba::MemoryBus gba;
    const auto gba_irq = [&] {
        const bool raised = (gba.Read16(0x04000202u) & kKeypad) != 0u;
        gba.Write16(0x04000202u, kKeypad);
        return raised;
    };
    gba.ApplyKeyInputMasks(0u, 0x3FFu);
    gba.Write16(0x04000132u, 0x4008u); // Start
    gba.ApplyKeyInputMasks(0x001u, 0u);
    t.Expect(!gba_irq(), "a GBA button that is not selected raises nothing");
    gba.ApplyKeyInputMasks(0x008u, 0u);
    t.Expect(gba_irq(), "GBA keypad IRQ when the selected button goes down");
    gba.ApplyKeyInputMasks(0x008u, 0u);
    t.Expect(!gba_irq(), "GBA keypad IRQ does not repeat while the button is held");
    gba.Write16(0x04000132u, 0xC00Au); // B and Start: B is up
    t.Expect(!gba_irq(), "selecting a combination that is not held raises nothing");
    gba.Write16(0x04000132u, 0xC009u); // A and Start: both held
    t.Expect(gba_irq(), "selecting a combination that is already held raises the IRQ");
}

void TestIndsLidAndSleep(TestContext& t) {
    // The ARM7 enables the hinge IRQ, sleeps through HALTCNT, then counts; the ARM9 counts all the time.
    const std::vector<uint32_t> arm9 = {EncodeAddImm(5u, 5u, 1u), EncodeBranchRelativeWords(-3)};
    std::vector<uint32_t> arm7 = {
        EncodeLdrLiteralAt(0u, 0x00u, 0x40u), EncodeLdrLiteralAt(1u, 0x04u, 0x44u), EncodeStrReg(1u, 0u, 0u), // IE = hinge
        EncodeLdrLiteralAt(0u, 0x0Cu, 0x48u), EncodeMovImm(1u, 0xC0u), 0xE5C01000u,                            // STRB HALTCNT
        EncodeAddImm(5u, 5u, 1u), EncodeBranchRelativeWords(-3)};
    arm7.resize(0x13u, 0u);
    arm7[0x10u] = 0x04000210u;
    arm7[0x11u] = 1u << 22;
    arm7[0x12u] = 0x04000301u;
    const auto path = MakeTempRoot() / "inds-sleep" / "sleep.nds";
    WriteFile(path, BuildDualCpuNdsRom(arm9, arm7));
    emugbds::inds::Core core;
    std::string error;
    if (!BootSyntheticDs(t, core, path)) {
        return;
    }
    core.SetLidClosed(true);
    t.Expect(core.RunFrame(error) && core.sleeping(), "HALTCNT mode 3 puts the console to sleep");
    t.Expect((core.memory().DebugRead8(false, 0x04000136u) & 0x80u) != 0u, "EXTKEYIN bit 7 shows the lid shut");
    const uint32_t frozen = core.arm9().r[5];
    t.Expect(core.RunFrame(error) && core.arm9().r[5] == frozen && core.arm7().r[5] == 0u, "both CPUs stop while the console sleeps");
    t.Expect(core.frame_pixels()[0] == 0xFF000000u && core.audio_samples().empty(), "the screens and sound are off");
    std::vector<uint8_t> asleep;
    t.Expect(core.SaveState(asleep, error), "a sleeping console can be saved");

    core.SetLidClosed(false);
    t.Expect(core.RunFrame(error) && !core.sleeping(), "opening the lid wakes the console");
    t.Expect(core.arm7().r[5] != 0u && core.arm9().r[5] != frozen, "both CPUs run again");
    t.Expect(core.LoadState(asleep, error) && core.sleeping() && core.RunFrame(error) && !core.sleeping(),
        "a state saved with the lid shut wakes when it is loaded with the lid open");
}

void TestIndsTimerWithinSlice(TestContext& t) {
    // Two reads of a running F/1 timer a few instructions apart: the difference is their distance, not a slice.
    const std::vector<uint32_t> arm9 = {EncodeBranchRelativeWords(-2)};
    std::vector<uint32_t> arm7 = {
        EncodeLdrLiteralAt(0u, 0x00u, 0x40u), EncodeLdrLiteralAt(1u, 0x04u, 0x44u), EncodeStrReg(1u, 0u, 0u),
        EncodeLdrhImm(2u, 0u, 0u), EncodeLdrhImm(3u, 0u, 0u), EncodeLdrhImm(4u, 0u, 0u), EncodeLdrhImm(5u, 0u, 0u),
        EncodeBranchRelativeWords(-2)};
    arm7.resize(0x12u, 0u);
    arm7[0x10u] = 0x04000100u;
    arm7[0x11u] = 0x00800000u;
    const auto path = MakeTempRoot() / "inds-slice" / "timer.nds";
    WriteFile(path, BuildDualCpuNdsRom(arm9, arm7));
    emugbds::inds::Core core;
    std::string error;
    if (BootSyntheticDs(t, core, path) && core.RunFrame(error)) {
        const auto& r = core.arm7().r;
        t.Expect(r[3] > r[2] && r[3] - r[2] < 32u && r[4] - r[3] == r[3] - r[2] && r[5] - r[4] == r[3] - r[2],
            "timer reads are exact within a CPU slice");
    }
}

void TestIndsHleBiosSwis(TestContext& t) {
    const auto dir = MakeTempRoot() / "inds-hle-bios-swis";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const auto nds = dir / "hle_swis.nds";
    const uint32_t spin = EncodeBranchRelativeWords(-2);
    const auto encode_nds_swi = [](uint8_t imm) { return 0xEF000000u | (static_cast<uint32_t>(imm) << 16u); };

    // ARM9: exercises Div, Sqrt, CpuSet, CpuFastSet, LZ77 (normal + callback), GetCRC16, IsDebugger.
    std::vector<uint32_t> arm9(0x80u, 0u);
    auto a9 = [&](uint32_t offset, uint32_t word) { arm9[offset / 4u] = word; };
    const uint32_t kArm9Base = 0x02000000u;
    const uint32_t kOut = 0x02010000u;

    // Pool layout inside ARM9 binary (offsets 0x100..0x17F):
    // 0x100: out base (0x02010000)
    // 0x104: -1234 (0xFFFFFB2E)
    // 0x108: 0x80000000 (2 << 30 for Sqrt)
    // 0x10C: src for CpuSet / CpuFastSet = kArm9Base + 0x140
    // 0x110: CpuSet 32-bit copy 2 words control = (1<<26) | 2
    // 0x114: CpuSet 16-bit fill 2 halfwords control = (1<<24) | 2
    // 0x118: LZ77 compressed data address = kArm9Base + 0x154
    // 0x11C: LZ77 callback struct address = kArm9Base + 0x160
    // 0x120: CRC16 input data address = kArm9Base + 0x174
    // 0x124: CRC16 initial value (0xFFFF)
    // 0x128: src for 16-bit fill halfword = kArm9Base + 0x150
    // 0x130: open_cb: LDR r0, [r0]; BX lr
    // 0x138: get8_cb: LDRB r0, [r0]; BX lr
    // 0x140..0x14B: 3 words for CpuSet / CpuFastSet: {0x11223344, 0x55667788, 0x99AABBCC}
    // 0x150: fill halfword 0x0000ABCD
    // 0x154..0x15F: LZ77("ABABABAB", size=8): header 0x00000810, flags 0x20 (0b00100000), 'A','B', hi=0x30 (len=6), lo=0x01 (disp=2)
    // 0x160..0x173: callback struct {open_cb, 0, get8_cb, 0, 0}
    // 0x174: CRC16 bytes {0x12, 0x34, 0x56, 0x78}
    uint32_t pc = 0u;
    const auto emit9 = [&](uint32_t w) { a9(pc, w); pc += 4u; };
    emit9(EncodeLdrLiteralAt(4u, pc, 0x100u));    // r4 = kOut (0x02010000)
    // Div(-1234, 10) -> r0=-123, r1=-4, r3=+123
    emit9(EncodeLdrLiteralAt(0u, pc, 0x104u));
    emit9(EncodeMovImm(1u, 10u));
    emit9(encode_nds_swi(0x09u));
    emit9(EncodeStrReg(0u, 4u, 0x00u));
    emit9(EncodeStrReg(1u, 4u, 0x04u));
    emit9(EncodeStrReg(3u, 4u, 0x08u));
    // Sqrt(2 << 30) -> 46340 (0xB504)
    emit9(EncodeLdrLiteralAt(0u, pc, 0x108u));
    emit9(encode_nds_swi(0x0Du));
    emit9(EncodeStrReg(0u, 4u, 0x0Cu));
    // CpuSet 32-bit copy (2 words -> kOut + 0x10)
    emit9(EncodeLdrLiteralAt(0u, pc, 0x10Cu));
    emit9(0xE2841010u);                           // ADD r1, r4, #0x10
    emit9(EncodeLdrLiteralAt(2u, pc, 0x110u));
    emit9(encode_nds_swi(0x0Bu));
    // CpuSet 16-bit fill (2 halfwords of 0xABCD -> kOut + 0x18)
    emit9(EncodeLdrLiteralAt(0u, pc, 0x128u));
    emit9(0xE2841018u);                           // ADD r1, r4, #0x18
    emit9(EncodeLdrLiteralAt(2u, pc, 0x114u));
    emit9(encode_nds_swi(0x0Bu));
    // CpuFastSet 3-word copy (non-multiple of 8 on NDS -> kOut + 0x20)
    emit9(EncodeLdrLiteralAt(0u, pc, 0x10Cu));
    emit9(0xE2841020u);                           // ADD r1, r4, #0x20
    emit9(EncodeMovImm(2u, 3u));
    emit9(encode_nds_swi(0x0Cu));
    // LZ77UnCompReadNormalWrite8bit -> kOut + 0x30
    emit9(EncodeLdrLiteralAt(0u, pc, 0x118u));
    emit9(0xE2841030u);                           // ADD r1, r4, #0x30
    emit9(encode_nds_swi(0x11u));
    // LZ77UnCompReadByCallbackWrite16bit -> kOut + 0x40, length in r0 -> kOut + 0x48
    emit9(EncodeLdrLiteralAt(0u, pc, 0x118u));
    emit9(0xE2841040u);                           // ADD r1, r4, #0x40
    emit9(EncodeMovImm(2u, 0u));
    emit9(EncodeLdrLiteralAt(3u, pc, 0x11Cu));
    emit9(encode_nds_swi(0x12u));
    emit9(EncodeStrReg(0u, 4u, 0x48u));
    // GetCRC16(0xFFFF, data, 4) -> r0 -> kOut + 0x50, r3 -> kOut + 0x54
    emit9(EncodeLdrLiteralAt(0u, pc, 0x124u));
    emit9(EncodeLdrLiteralAt(1u, pc, 0x120u));
    emit9(EncodeMovImm(2u, 4u));
    emit9(encode_nds_swi(0x0Eu));
    emit9(EncodeStrReg(0u, 4u, 0x50u));
    emit9(EncodeStrReg(3u, 4u, 0x54u));
    // IsDebugger -> r0 -> kOut + 0x58
    emit9(encode_nds_swi(0x0Fu));
    emit9(EncodeStrReg(0u, 4u, 0x58u));
    // Done marker -> kOut + 0x5C
    emit9(EncodeMovImm(0u, 0xA5u));
    emit9(EncodeStrReg(0u, 4u, 0x5Cu));
    emit9(spin);

    a9(0x100u, kOut);
    a9(0x104u, static_cast<uint32_t>(-1234));
    a9(0x108u, 0x80000000u);
    a9(0x10Cu, kArm9Base + 0x140u);
    a9(0x110u, (1u << 26u) | 2u);
    a9(0x114u, (1u << 24u) | 2u);
    a9(0x118u, kArm9Base + 0x154u);
    a9(0x11Cu, kArm9Base + 0x160u);
    a9(0x120u, kArm9Base + 0x174u);
    a9(0x124u, 0x0000FFFFu);
    a9(0x128u, kArm9Base + 0x150u);
    // Callbacks:
    a9(0x130u, EncodeLdrReg(0u, 0u, 0u));         // LDR r0, [r0]
    a9(0x134u, EncodeArmBx(14u));                 // BX lr
    a9(0x138u, 0xE5D00000u);                      // LDRB r0, [r0]
    a9(0x13Cu, EncodeArmBx(14u));                 // BX lr
    // Data:
    a9(0x140u, 0x11223344u);
    a9(0x144u, 0x55667788u);
    a9(0x148u, 0x99AABBCCu);
    a9(0x150u, 0x0000ABCDu);
    a9(0x154u, 0x00000810u);                      // LZ77 header: type=1, size=8
    a9(0x158u, 0x30424120u);                      // flags=0x20, 'A', 'B', hi=0x30 (len=3+3=6)
    a9(0x15Cu, 0x00000001u);                      // lo=0x01 (disp=1+1=2)
    a9(0x160u, kArm9Base + 0x130u);               // open_cb
    a9(0x164u, 0u);                               // close_cb = none
    a9(0x168u, kArm9Base + 0x138u);               // get8_cb
    a9(0x16Cu, 0u);
    a9(0x170u, 0u);
    a9(0x174u, 0x78563412u);                      // {0x12, 0x34, 0x56, 0x78}

    // ARM7: exercises GetSineTable, GetPitchTable, GetVolumeTable, SoundBias, and an unsupported SWI.
    std::vector<uint32_t> arm7(0x40u, 0u);
    auto a7 = [&](uint32_t offset, uint32_t word) { arm7[offset / 4u] = word; };
    uint32_t pc7 = 0u;
    const auto emit7 = [&](uint32_t w) { a7(pc7, w); pc7 += 4u; };
    emit7(EncodeLdrLiteralAt(4u, pc7, 0x80u));    // r4 = 0x02010100
    emit7(EncodeLdrLiteralAt(5u, pc7, 0x84u));    // r5 = 0x04000504 (SOUNDBIAS)
    emit7(EncodeMovImm(0u, 0x3Fu));
    emit7(encode_nds_swi(0x1Au));                 // GetSineTable(0x3F) -> 0x7FF5
    emit7(EncodeStrReg(0u, 4u, 0x00u));
    emit7(EncodeLdrLiteralAt(0u, pc7, 0x88u));    // r0 = 0x2FF
    emit7(encode_nds_swi(0x1Bu));                 // GetPitchTable(0x2FF) -> 0xFF8A
    emit7(EncodeStrReg(0u, 4u, 0x04u));
    emit7(EncodeLdrLiteralAt(0u, pc7, 0x8Cu));    // r0 = 0x2D3
    emit7(encode_nds_swi(0x1Cu));                 // GetVolumeTable(0x2D3) -> 0x7F
    emit7(EncodeStrReg(0u, 4u, 0x08u));
    emit7(EncodeLdrLiteralAt(0u, pc7, 0x90u));    // r0 = 482: the last entry for the /16 divider
    emit7(encode_nds_swi(0x1Cu));
    emit7(EncodeStrReg(0u, 4u, 0x14u));
    emit7(EncodeLdrLiteralAt(0u, pc7, 0x94u));    // r0 = 483: the first for /4
    emit7(encode_nds_swi(0x1Cu));
    emit7(EncodeStrReg(0u, 4u, 0x18u));
    emit7(EncodeMovImm(0u, 0u));
    emit7(encode_nds_swi(0x08u));                 // SoundBias(0) -> 0x000
    emit7(EncodeLdrhImm(0u, 5u, 0u));
    emit7(EncodeStrReg(0u, 4u, 0x0Cu));
    emit7(EncodeMovImm(0u, 1u));
    emit7(encode_nds_swi(0x08u));                 // SoundBias(1) -> 0x200
    emit7(EncodeLdrhImm(0u, 5u, 0u));
    emit7(EncodeStrReg(0u, 4u, 0x10u));
    emit7(encode_nds_swi(0x01u));                 // Invalid NDS7 SWI: must count as unsupported
    emit7(spin);

    a7(0x80u, 0x02010100u);
    a7(0x84u, 0x04000504u);
    a7(0x88u, 0x000002FFu);
    a7(0x8Cu, 0x000002D3u);
    a7(0x90u, 482u);
    a7(0x94u, 483u);

    WriteFile(nds, BuildDualCpuNdsRom(arm9, arm7));
    emugbds::inds::Core core;
    if (!BootSyntheticDs(t, core, nds)) {
        return;
    }
    std::string error;
    t.Expect(core.RunFrame(error), "HLE BIOS SWI synthetic ROM runs a frame");

    auto read32 = [&](uint32_t addr) {
        return static_cast<uint32_t>(core.memory().DebugRead8(true, addr)) |
            (static_cast<uint32_t>(core.memory().DebugRead8(true, addr + 1u)) << 8u) |
            (static_cast<uint32_t>(core.memory().DebugRead8(true, addr + 2u)) << 16u) |
            (static_cast<uint32_t>(core.memory().DebugRead8(true, addr + 3u)) << 24u);
    };

    t.Expect(read32(kOut + 0x5Cu) == 0xA5u, "ARM9 completed all HLE BIOS SWIs");
    t.Expect(static_cast<int32_t>(read32(kOut + 0x00u)) == -123 &&
             static_cast<int32_t>(read32(kOut + 0x04u)) == -4 &&
             read32(kOut + 0x08u) == 123u,
             "ARM9 SWI 09h Div matches GBATEK (-1234 / 10 -> -123, -4, +123)");
    t.Expect(read32(kOut + 0x0Cu) == 0xB504u, "ARM9 SWI 0Dh Sqrt(2<<30) == 46340");
    t.Expect(read32(kOut + 0x10u) == 0x11223344u && read32(kOut + 0x14u) == 0x55667788u,
             "ARM9 SWI 0Bh CpuSet 32-bit copy works");
    t.Expect(read32(kOut + 0x18u) == 0xABCDABCDu, "ARM9 SWI 0Bh CpuSet 16-bit fill works");
    t.Expect(read32(kOut + 0x20u) == 0x11223344u && read32(kOut + 0x24u) == 0x55667788u && read32(kOut + 0x28u) == 0x99AABBCCu,
             "ARM9 SWI 0Ch CpuFastSet copies exact NDS wordcount");
    t.Expect(read32(kOut + 0x30u) == 0x42414241u && read32(kOut + 0x34u) == 0x42414241u,
             "ARM9 SWI 11h LZ77 8-bit decompresses ABABABAB");
    t.Expect(read32(kOut + 0x40u) == 0x42414241u && read32(kOut + 0x44u) == 0x42414241u && read32(kOut + 0x48u) == 8u,
             "ARM9 SWI 12h LZ77 callback 16-bit decompresses ABABABAB and returns length 8");
    // Expected CRC16-MODBUS of {0x12, 0x34, 0x56, 0x78} with init 0xFFFF.
    uint16_t expected_crc = 0xFFFFu;
    for (uint8_t b : {uint8_t{0x12}, uint8_t{0x34}, uint8_t{0x56}, uint8_t{0x78}}) {
        expected_crc ^= b;
        for (int bit = 0; bit < 8; ++bit) {
            expected_crc = (expected_crc & 1u) != 0u ? static_cast<uint16_t>((expected_crc >> 1u) ^ 0xA001u)
                                                     : static_cast<uint16_t>(expected_crc >> 1u);
        }
    }
    t.Expect(read32(kOut + 0x50u) == expected_crc && read32(kOut + 0x54u) == 0x7856u,
             "ARM9 SWI 0Eh GetCRC16 returns CRC in r0 and last halfword in r3");
    t.Expect(read32(kOut + 0x58u) == 0u, "ARM9 SWI 0Fh IsDebugger reports retail 4 MiB");
    t.Expect(core.arm9_cpu().unsupported_arm_stats().software_interrupt == 0u, "ARM9 had zero unsupported SWIs");

    t.Expect(read32(0x02010100u) == 0x7FF5u, "ARM7 SWI 1Ah GetSineTable(3Fh) == 7FF5h");
    t.Expect(read32(0x02010104u) == 0xFF8Au, "ARM7 SWI 1Bh GetPitchTable(2FFh) == FF8Ah");
    t.Expect(read32(0x02010108u) == 0x7Fu, "ARM7 SWI 1Ch GetVolumeTable(2D3h) == 7Fh");
    t.Expect(read32(0x02010114u) == 127u && read32(0x02010118u) == 32u,
             "GetVolumeTable is scaled for the volume divider that goes with each range");
    t.Expect(read32(0x0201010Cu) == 0x000u && read32(0x02010110u) == 0x200u,
             "ARM7 SWI 08h SoundBias updates SOUNDBIAS");
    t.Expect(core.arm7_cpu().unsupported_arm_stats().software_interrupt == 1u,
             "unimplemented SWI still takes the unsupported path");
    std::filesystem::remove_all(dir);
}

void TestIndsHleBiosIrqAndIntrWait(TestContext& t) {
    const auto dir = MakeTempRoot() / "inds-hle-bios-irq";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const auto nds = dir / "hle_irq.nds";
    const uint32_t spin = EncodeBranchRelativeWords(-2);
    const auto encode_nds_swi = [](uint8_t imm) { return 0xEF000000u | (static_cast<uint32_t>(imm) << 16u); };

    // ARM9: uses default high vectors (FFFF0018h), installs handler at [DTCM+3FFCh] (027C3FFCh),
    // receives a normal VBlank IRQ returning to interrupted code, then tests VBlankIntrWait (SWI 05h)
    // and IntrWait(0, mask) (SWI 04h) clearing [DTCM+3FF8h].
    std::vector<uint32_t> arm9(0x80u, 0u);
    auto a9 = [&](uint32_t offset, uint32_t word) { arm9[offset / 4u] = word; };
    uint32_t pc9 = 0u;
    const auto emit9 = [&](uint32_t w) { a9(pc9, w); pc9 += 4u; };
    emit9(EncodeLdrLiteralAt(4u, pc9, 0x100u));   // r4 = 0x027C3FF8 (DTCM + 3FF8h)
    emit9(EncodeLdrLiteralAt(5u, pc9, 0x104u));   // r5 = 0x02020000 (results base)
    emit9(EncodeLdrLiteralAt(0u, pc9, 0x108u));   // r0 = handler addr (0x020000B0)
    emit9(EncodeStrReg(0u, 4u, 4u));              // [DTCM+3FFCh] = handler
    emit9(EncodeLdrLiteralAt(6u, pc9, 0x10Cu));   // r6 = 0x04000000 (I/O base)
    emit9(EncodeMovImm(0u, 8u));
    emit9(EncodeStrhImm(0u, 6u, 4u));             // DISPSTAT VBlank IRQ enable
    emit9(EncodeMovImm(0u, 1u));
    emit9(EncodeStrReg(0u, 6u, 0x208u));          // IME = 1
    emit9(EncodeStrReg(0u, 6u, 0x210u));          // IE = VBlank (bit 0)
    emit9(0xE321F01Fu);                           // MSR CPSR_c, #1Fh (System, IRQs on)
    // Wait in normal code for the first VBlank IRQ to hit the handler and return here:
    const uint32_t wait_first9 = pc9;
    emit9(EncodeLdrReg(0u, 5u, 0u));              // r0 = counter
    emit9(0xE3500000u);                           // CMP r0, #0
    emit9(0x0A000000u | (static_cast<uint32_t>((static_cast<int32_t>(wait_first9) - static_cast<int32_t>(pc9 + 8u)) / 4) & 0x00FFFFFFu)); // BEQ wait_first9
    // Now [DTCM+3FF8h] already has bit 0 set: VBlankIntrWait must discard it, wait for a 2nd VBlank, and clear it!
    emit9(encode_nds_swi(0x05u));                 // VBlankIntrWait
    emit9(EncodeLdrReg(0u, 4u, 0u));              // r0 = [DTCM+3FF8h] after VBlankIntrWait
    emit9(EncodeStrReg(0u, 5u, 4u));              // store check bits (expect 0)
    emit9(EncodeLdrReg(0u, 5u, 0u));              // r0 = counter (expect >= 2)
    emit9(EncodeStrReg(0u, 5u, 8u));
    // Test IntrWait(0, 0x10) with bit 4 pre-set in [DTCM+3FF8h]: the NDS9 BIOS still waits for one IRQ of
    // any kind (GBATEK "IntrWait", "NDS9: BUG"), then returns and clears bit 4.
    emit9(EncodeMovImm(1u, 0x10u));
    emit9(EncodeStrReg(1u, 4u, 0u));              // [DTCM+3FF8h] = 0x10
    emit9(EncodeMovImm(0u, 0u));                  // r0 = 0 (no discard)
    emit9(encode_nds_swi(0x04u));                 // IntrWait(0, 0x10)
    emit9(EncodeLdrReg(0u, 4u, 0u));              // r0 = [DTCM+3FF8h] (expect bit 4 clear)
    emit9(EncodeStrReg(0u, 5u, 0x0Cu));
    emit9(EncodeLdrReg(0u, 5u, 0u));              // r0 = counter: one more than before
    emit9(EncodeStrReg(0u, 5u, 0x14u));
    emit9(EncodeMovImm(0u, 0x99u));
    emit9(EncodeStrReg(0u, 5u, 0x10u));           // done marker
    emit9(spin);

    // ARM9 IRQ handler at 0x020000B0. It loads its own I/O base: the console's ARM9 BIOS leaves another value in r0.
    uint32_t h9 = 0xB0u;
    const auto emit_h9 = [&](uint32_t w) { a9(h9, w); h9 += 4u; };
    emit_h9(EncodeLdrLiteralAt(0u, h9, 0x10Cu));  // r0 = 0x04000000 (I/O base)
    emit_h9(EncodeLdrReg(1u, 0u, 0x214u));        // r1 = IF
    emit_h9(EncodeStrReg(1u, 0u, 0x214u));        // acknowledge IF
    emit_h9(EncodeLdrLiteralAt(2u, h9, 0x100u));  // r2 = DTCM + 3FF8h
    emit_h9(EncodeLdrReg(3u, 2u, 0u));            // r3 = [DTCM+3FF8h]
    emit_h9(0xE1833001u);                         // ORR r3, r3, r1
    emit_h9(EncodeStrReg(3u, 2u, 0u));            // [DTCM+3FF8h] |= IF
    emit_h9(EncodeLdrLiteralAt(2u, h9, 0x104u));  // r2 = 0x02020000
    emit_h9(EncodeLdrReg(3u, 2u, 0u));
    emit_h9(0xE2833001u);                         // ADD r3, r3, #1
    emit_h9(EncodeStrReg(3u, 2u, 0u));
    emit_h9(EncodeArmBx(14u));                    // BX lr

    a9(0x100u, 0x027C3FF8u);
    a9(0x104u, 0x02020000u);
    a9(0x108u, 0x020000B0u);
    a9(0x10Cu, 0x04000000u);

    // ARM7: uses vector 00000018h, installs handler at [0380FFFCh], verifies IRQ return and VBlankIntrWait.
    std::vector<uint32_t> arm7(0x80u, 0u);
    auto a7 = [&](uint32_t offset, uint32_t word) { arm7[offset / 4u] = word; };
    uint32_t pc7 = 0u;
    const auto emit7 = [&](uint32_t w) { a7(pc7, w); pc7 += 4u; };
    emit7(EncodeLdrLiteralAt(4u, pc7, 0x100u));   // r4 = 0x0380FFF8
    emit7(EncodeLdrLiteralAt(5u, pc7, 0x104u));   // r5 = 0x02020100 (results base)
    emit7(EncodeLdrLiteralAt(0u, pc7, 0x108u));   // r0 = handler addr (0x023800B0)
    emit7(EncodeStrReg(0u, 4u, 4u));              // [0380FFFCh] = handler
    emit7(EncodeLdrLiteralAt(6u, pc7, 0x10Cu));   // r6 = 0x04000000
    emit7(EncodeMovImm(0u, 8u));
    emit7(EncodeStrhImm(0u, 6u, 4u));             // DISPSTAT VBlank IRQ enable
    emit7(EncodeMovImm(0u, 1u));
    emit7(EncodeStrReg(0u, 6u, 0x208u));          // IME = 1
    emit7(EncodeStrReg(0u, 6u, 0x210u));          // IE = VBlank
    emit7(0xE321F01Fu);                           // MSR CPSR_c, #1Fh (System, IRQs on)
    const uint32_t wait_first7 = pc7;
    emit7(EncodeLdrReg(0u, 5u, 0u));
    emit7(0xE3500000u);
    emit7(0x0A000000u | (static_cast<uint32_t>((static_cast<int32_t>(wait_first7) - static_cast<int32_t>(pc7 + 8u)) / 4) & 0x00FFFFFFu));
    emit7(encode_nds_swi(0x05u));                 // VBlankIntrWait
    emit7(EncodeLdrReg(0u, 4u, 0u));              // [0380FFF8h] after VBlankIntrWait (expect 0)
    emit7(EncodeStrReg(0u, 5u, 4u));
    emit7(EncodeLdrReg(0u, 5u, 0u));              // counter (expect >= 2)
    emit7(EncodeStrReg(0u, 5u, 8u));
    emit7(EncodeMovImm(0u, 0x77u));
    emit7(EncodeStrReg(0u, 5u, 0x0Cu));           // done marker
    emit7(spin);

    // ARM7 IRQ handler at 0x023800B0:
    uint32_t h7 = 0xB0u;
    const auto emit_h7 = [&](uint32_t w) { a7(h7, w); h7 += 4u; };
    emit_h7(EncodeLdrReg(1u, 0u, 0x214u));
    emit_h7(EncodeStrReg(1u, 0u, 0x214u));
    emit_h7(EncodeLdrLiteralAt(2u, h7, 0x100u));  // r2 = 0x0380FFF8
    emit_h7(EncodeLdrReg(3u, 2u, 0u));
    emit_h7(0xE1833001u);                         // ORR r3, r3, r1
    emit_h7(EncodeStrReg(3u, 2u, 0u));
    emit_h7(EncodeLdrLiteralAt(2u, h7, 0x104u));  // r2 = 0x02020100
    emit_h7(EncodeLdrReg(3u, 2u, 0u));
    emit_h7(0xE2833001u);                         // ADD r3, r3, #1
    emit_h7(EncodeStrReg(3u, 2u, 0u));
    emit_h7(EncodeArmBx(14u));                    // BX lr

    a7(0x100u, 0x0380FFF8u);
    a7(0x104u, 0x02020100u);
    a7(0x108u, 0x023800B0u);
    a7(0x10Cu, 0x04000000u);

    WriteFile(nds, BuildDualCpuNdsRom(arm9, arm7));
    emugbds::inds::Core core;
    if (!BootSyntheticDs(t, core, nds)) {
        return;
    }
    std::string error;
    for (int i = 0; i < 4; ++i) {
        t.Expect(core.RunFrame(error), "HLE BIOS IRQ/IntrWait ROM runs frame");
    }

    auto read32 = [&](uint32_t addr) {
        return static_cast<uint32_t>(core.memory().DebugRead8(true, addr)) |
            (static_cast<uint32_t>(core.memory().DebugRead8(true, addr + 1u)) << 8u) |
            (static_cast<uint32_t>(core.memory().DebugRead8(true, addr + 2u)) << 16u) |
            (static_cast<uint32_t>(core.memory().DebugRead8(true, addr + 3u)) << 24u);
    };

    t.Expect(read32(0x02020010u) == 0x99u, "ARM9 completed IRQ + VBlankIntrWait + IntrWait without BIOS files");
    t.Expect(read32(0x02020004u) == 0u, "ARM9 VBlankIntrWait cleared [DTCM+3FF8h] check bit");
    t.Expect(read32(0x02020008u) >= 2u, "ARM9 VBlankIntrWait discarded old flag and waited for a new VBlank");
    t.Expect((read32(0x0202000Cu) & 0x10u) == 0u, "ARM9 IntrWait(0, mask) cleared the pre-set check bit");
    t.Expect(read32(0x02020014u) == read32(0x02020008u) + 1u, "but waited for one IRQ first, as the NDS9 BIOS does");

    t.Expect(read32(0x0202010Cu) == 0x77u, "ARM7 completed IRQ + VBlankIntrWait without BIOS files");
    t.Expect(read32(0x02020104u) == 0u, "ARM7 VBlankIntrWait cleared [0380FFF8h] check bit");
    t.Expect(read32(0x02020108u) >= 2u, "ARM7 VBlankIntrWait discarded old flag and waited for a new VBlank");
    std::filesystem::remove_all(dir);
}

// The H-Blank flag is 0 for 1606 cycles (1613 on the ARM7), 70 more than the 256 visible dots take (GBATEK
// "DISPSTAT/VCOUNT"). Timer 0 counts them from one falling edge to the next rising one.
void TestIndsHBlankFlagLength(TestContext& t) {
    const auto dir = MakeTempRoot() / "inds-hblank";
    const auto nds = dir / "hblank.nds";
    const auto wait = [](uint32_t cond) { // LDRH r1, [r0, #4] / TST r1, #2 / B<cond> to the LDRH
        return std::array<uint32_t, 3>{0xE1D010B4u, 0xE3110002u, (EncodeBranchRelativeWords(-4) & 0x0FFFFFFFu) | cond << 28u};
    };
    std::vector<uint32_t> arm7{0xE3A00301u, 0xE3A02502u, 0xE2803C01u}; // r0 = I/O, r2 = 800000h (timer on), r3 = timers
    for (uint32_t cond : {0x0u, 0x1u}) { // until 1 (EQ loops), then until 0 (NE loops)
        for (uint32_t word : wait(cond)) {
            arm7.push_back(word);
        }
    }
    arm7.push_back(EncodeStrReg(2u, 3u, 0u));
    for (uint32_t word : wait(0x0u)) {
        arm7.push_back(word);
    }
    arm7.push_back(0xE1D310B0u);              // LDRH r1, [r3]
    arm7.push_back(EncodeBranchRelativeWords(-2));
    WriteFile(nds, BuildDualCpuNdsRom({EncodeBranchRelativeWords(-2)}, arm7));
    emugbds::inds::Core core;
    if (!BootSyntheticDs(t, core, nds)) {
        return;
    }
    std::string error;
    t.Expect(core.RunFrame(error), "H-Blank ROM runs a frame");
    const int cycles = static_cast<int>(core.arm7().r[1]);
    t.Expect(cycles > 1570 && cycles < 1660, "the H-Blank flag stays 0 for about 1606 cycles, got " + std::to_string(cycles));
    std::filesystem::remove_all(dir);
}

void TestIndsHaltcntGbaModeTransition(TestContext& t) {
    const auto dir = MakeTempRoot() / "inds-gba-mode";
    std::filesystem::create_directories(dir);
    const auto nds = dir / "gba_mode.nds";
    const uint32_t spin = EncodeBranchRelativeWords(-2);
    WriteFile(nds, BuildDualCpuNdsRom({spin}, {
        EncodeLdrLiteralAt(0u, 0x00u, 0x20u),  // r0 = POSTFLG/HALTCNT
        EncodeLdrLiteralAt(1u, 0x04u, 0x24u),  // r1 = HALTCNT mode 1 in the upper byte
        EncodeStrhImm(1u, 0u, 0u),
        EncodeMovImm(5u, 0x77u), // Must not run: the DS stops at the GBA-mode request.
        spin, 0u, 0u, 0u,
        0x04000300u, 0x00004000u,
    }));

    emugbds::inds::Core core;
    if (!BootSyntheticDs(t, core, nds)) {
        return;
    }
    std::string error;
    t.Expect(core.RunFrame(error), "inds GBA-mode core runs a frame");
    const auto transition = core.PollTransition();
    t.Expect(transition.has_value() && transition->to_mode == emugbds::core::EmuMode::GBA,
        "ARM7 HALTCNT GBA mode requests the DS -> GBA transition");
    t.Expect(transition.has_value() && transition->reason.find("HALTCNT") != std::string::npos,
        "the transition names its HALTCNT cause");
    t.Expect(core.arm7().r[5] == 0u, "the ARM7 stops at the instruction that requested GBA mode");
}

void TestIndsDirectBootRunsBothCpus(TestContext& t) {
    const auto dir = MakeTempRoot() / "inds-dual-cpu";
    std::filesystem::create_directories(dir);
    const auto nds = dir / "dual.nds";

    std::vector<uint8_t> rom = BuildSyntheticNdsRom();
    rom.resize(0x1000u, 0u);
    WriteLe32(rom, 0x20, 0x00000400u); // ARM9 binary at ROM 400h -> 02000000h
    WriteLe32(rom, 0x2C, 0x00000100u);
    WriteLe32(rom, 0x30, 0x00000800u); // ARM7 binary at ROM 800h -> 02380000h
    WriteLe32(rom, 0x3C, 0x00000100u);
    auto arm9_word = [&](uint32_t offset, uint32_t word) { WriteLe32(rom, 0x400u + offset, word); };
    auto arm7_word = [&](uint32_t offset, uint32_t word) { WriteLe32(rom, 0x800u + offset, word); };
    auto bne = [](int32_t relative_words) { return (EncodeBranchRelativeWords(relative_words) & 0x0FFFFFFFu) | 0x10000000u; };

    // ARM9: read CP15's ID and the header copy, then wait for the ARM7's word in main RAM.
    arm9_word(0x00u, 0xEE103F10u);                          // MRC p15, 0, r3, c0, c0, 0
    arm9_word(0x04u, EncodeLdrLiteralAt(4u, 0x04u, 0x40u)); // r4 = 027FFE0Ch
    arm9_word(0x08u, EncodeLdrReg(4u, 4u, 0u));             // r4 = game code
    arm9_word(0x0Cu, EncodeLdrLiteralAt(1u, 0x0Cu, 0x44u)); // r1 = 02100000h
    arm9_word(0x10u, EncodeLdrReg(2u, 1u, 0u));             // loop: r2 = [r1]
    arm9_word(0x14u, EncodeSubImmSetFlags(5u, 2u, 0u));
    arm9_word(0x18u, (bne(-4) & 0x0FFFFFFFu) | 0x00000000u); // BEQ loop
    arm9_word(0x1Cu, EncodeBranchRelativeWords(-2));
    arm9_word(0x40u, 0x027FFE0Cu);
    arm9_word(0x44u, 0x02100000u);
    // ARM7: publish a value for the ARM9.
    arm7_word(0x00u, EncodeMovImm(0u, 0x22u));
    arm7_word(0x04u, EncodeLdrLiteralAt(1u, 0x04u, 0x40u));
    arm7_word(0x08u, EncodeStrReg(0u, 1u, 0u));
    arm7_word(0x0Cu, EncodeBranchRelativeWords(-2));
    arm7_word(0x40u, 0x02100000u);
    WriteFile(nds, rom);

    emugbds::inds::Core core;
    std::string error;
    t.Expect(core.Configure(std::nullopt, std::nullopt, std::nullopt, emugbds::core::DsBootMode::Direct, false, error),
        "inds dual-CPU core configures");
    t.Expect(core.Initialize(error) && core.LoadPrimaryRom(nds, error), "inds dual-CPU core direct-boots the ROM");
    t.Expect((core.arm9().cpsr & 0x1Fu) == 0x1Fu && core.arm9().r[13] != 0u, "inds direct boot enters System mode with a stack");
    const auto& cp15 = core.memory().cp15();
    const uint32_t sp = core.arm9().r[13];
    t.Expect(sp - cp15.dtcm_base() < cp15.dtcm_size() && sp >= cp15.itcm_size(),
        "inds direct boot puts the ARM9 stack in DTCM, outside the ITCM window");
    t.Expect(core.RunFrame(error), "inds dual-CPU core runs a frame");
    t.Expect(core.arm9().r[3] == 0x41059461u, "inds ARM9 reads CP15 through MRC");
    t.Expect(core.arm9().r[4] == 0x4442474Eu, "inds direct boot copies the header to 027FFE00h");
    t.Expect(core.arm7().r[0] == 0x22u, "inds ARM7 runs its own binary");

    emugbds::inds::Core menu;
    menu.set_menu_boot(true);
    std::string menu_error;
    const bool menu_booted =
        menu.Configure(std::nullopt, std::nullopt, std::nullopt, emugbds::core::DsBootMode::DsFirmware, false, menu_error) &&
        menu.Initialize(menu_error) && menu.LoadPrimaryRom(nds, menu_error);
    t.Expect(!menu_booted && !menu_error.empty(), "the DS menu without BIOS or firmware is an error, not a direct boot");
    t.Expect(core.arm9().r[2] == 0x22u, "inds ARM9 sees the ARM7's main RAM write");
    t.Expect(core.arm9_cpu().unknown_arm_instruction_count() == 0u && core.arm7_cpu().unknown_arm_instruction_count() == 0u,
        "inds dual-CPU programs use only supported instructions");
}

void TestIndsCoreFirmwareSlot2Transition(TestContext& t) {
    const auto dir = MakeTempRoot() / "inds-core-slot2";
    std::filesystem::create_directories(dir);
    const auto slot2 = dir / "test.gba";
    WriteFile(slot2, BuildSyntheticGbaRom());

    emugbds::inds::Core core;
    std::string error;
    t.Expect(
        core.Configure(
            std::nullopt,
            std::nullopt,
            std::nullopt,
            emugbds::core::DsBootMode::DsFirmware,
            false,
            error),
        "inds core configures for DS firmware boot");

    error.clear();
    t.Expect(core.Initialize(error), "inds core initializes");
    error.clear();
    t.Expect(core.LoadSlot2Rom(slot2, error), "inds core loads Slot-2 ROM");
    error.clear();
    t.Expect(core.LoadPrimaryRom({}, error), "inds core allows firmware boot with no NDS ROM");

    error.clear();
    t.Expect(core.RunFrame(error), "inds core runs frame 1");
    t.Expect(!core.PollTransition().has_value(), "inds core has no transition on first frame");

    error.clear();
    t.Expect(core.RunFrame(error), "inds core runs frame 2");
    const auto transition = core.PollTransition();
    t.Expect(transition.has_value(), "inds core emits DS->GBA transition");
    if (transition.has_value()) {
        t.Expect(transition->from_mode == emugbds::core::EmuMode::DS, "inds transition origin mode is DS");
        t.Expect(transition->to_mode == emugbds::core::EmuMode::GBA, "inds transition destination mode is GBA");
    }
}

// With both BIOS images and a firmware image, ds-firmware runs the BIOS from reset instead of
// simulating the Slot-2 pick; the ARM7 BIOS here writes HALTCNT GBA mode (or just loops).
void TestIndsCoreRealFirmwareBoot(TestContext& t) {
    const auto dir = MakeTempRoot() / "inds-core-real-firmware";
    std::filesystem::create_directories(dir);
    const auto slot2 = dir / "test.gba";
    WriteFile(slot2, BuildSyntheticGbaRom());
    std::vector<uint8_t> bios9(0x1000u, 0u);
    WriteWordLe(bios9, 0x0u, EncodeBranchRelativeWords(-2)); // FFFF0000h: B .
    WriteFile(dir / "bios9.bin", bios9);
    std::vector<uint8_t> loop7(0x4000u, 0u);
    WriteWordLe(loop7, 0x0u, EncodeBranchRelativeWords(-2));
    WriteFile(dir / "loop7.bin", loop7);
    std::vector<uint8_t> gba7(0x4000u, 0u);
    WriteWordLe(gba7, 0x00u, 0xE3A00404u); // MOV r0, #04000000h
    WriteWordLe(gba7, 0x04u, 0xE2800C03u); // ADD r0, r0, #300h
    WriteWordLe(gba7, 0x08u, 0xE3A01040u); // MOV r1, #40h (GBA mode)
    WriteWordLe(gba7, 0x0Cu, 0xE5C01001u); // STRB r1, [r0, #1] -> HALTCNT
    WriteWordLe(gba7, 0x10u, EncodeBranchRelativeWords(-2));
    WriteFile(dir / "gba7.bin", gba7);
    WriteFile(dir / "firmware.bin", BuildBytes(0x40000u, 0xF0));

    for (const char* bios7 : {"loop7.bin", "gba7.bin"}) {
        emugbds::inds::Core core;
        std::string error;
        const bool setup = core.Configure(dir / bios7, dir / "bios9.bin", dir / "firmware.bin",
                               emugbds::core::DsBootMode::DsFirmware, false, error) &&
            core.Initialize(error) && core.LoadSlot2Rom(slot2, error) && core.LoadPrimaryRom({}, error);
        t.Expect(setup, "inds core sets up a real firmware boot");
        std::optional<emugbds::core::TransitionEvent> transition;
        for (int frame = 0; frame < 3 && setup && !transition.has_value(); ++frame) {
            t.Expect(core.RunFrame(error), "inds firmware boot runs a frame");
            transition = core.PollTransition();
        }
        if (std::string(bios7) == "loop7.bin") {
            t.Expect(!transition.has_value(), "a real firmware boot never fakes the Slot-2 pick");
            t.Expect(core.arm9().r[15] - 0xFFFF0000u < 0x10u, "the ARM9 starts at its BIOS reset vector");
        } else {
            t.Expect(transition.has_value() && transition->reason.find("HALTCNT") != std::string::npos,
                "the BIOS writing HALTCNT GBA mode hands over to the GBA core");
        }
    }
}

void TestIndsKeysAndTouch(TestContext& t) {
    const auto dir = MakeTempRoot() / "inds-touch";
    std::filesystem::create_directories(dir);
    std::vector<uint8_t> image(0x40000u, 0u);
    // Newer user settings copy (update counter 1 at 3FF70h vs 0): ADC (100,200)-(3100,2200) at pixels (10,10)-(210,110).
    const size_t user = 0x3FF00u;
    image[0x3FE70u] = 0u;
    image[user + 0x70u] = 1u;
    const uint8_t cal[12] = {100, 0, 200, 0, 10, 10, 0x1C, 0x0C, 0x98, 0x08, 210, 110};
    std::copy(std::begin(cal), std::end(cal), image.begin() + static_cast<std::ptrdiff_t>(user + 0x58u));
    WriteFile(dir / "firmware.bin", image);

    emugbds::inds::Core core;
    std::string error;
    t.Expect(core.Configure(std::nullopt, std::nullopt, dir / "firmware.bin", emugbds::core::DsBootMode::Direct, false, error) &&
            core.Initialize(error),
        "inds core loads a firmware image for touch calibration");
    auto& arm7 = const_cast<emugbds::inds::MemoryBus&>(core.memory()).arm7();
    using emugbds::input::GbaKey;
    using emugbds::input::GbaKeyMask;
    core.SetKeys(GbaKeyMask(GbaKey::A) | GbaKeyMask(GbaKey::X));
    t.Expect(arm7.Read16(0x04000130u) == (0x03FFu & ~1u), "KEYINPUT shows A pressed (0 = pressed)");
    t.Expect((arm7.Read16(0x04000136u) & 0x43u) == 0x42u, "EXTKEYIN shows X pressed, Y released, pen up");

    core.SetTouch(true, 110u, 60u); // midway between the calibration points
    t.Expect((arm7.Read16(0x04000136u) & 0x40u) == 0u, "EXTKEYIN shows the pen down");
    auto convert = [&](uint8_t control) {
        auto exchange = [&](uint16_t spicnt, uint8_t out) {
            arm7.Write16(0x040001C0u, spicnt);
            arm7.Write16(0x040001C2u, out);
            return static_cast<uint8_t>(arm7.Read16(0x040001C2u));
        };
        constexpr uint16_t kTouchHold = 0x8000u | 0x0200u | 0x0800u;
        exchange(kTouchHold, control);
        const uint8_t high = exchange(kTouchHold, 0u);
        const uint8_t low = exchange(0x8000u | 0x0200u, 0u);
        return static_cast<uint16_t>((high << 5u) | (low >> 3u));
    };
    t.Expect(convert(0xD1u) == 1600u, "touchscreen X conversion inverts the firmware calibration");
    t.Expect(convert(0x91u) == 1200u, "touchscreen Y conversion inverts the firmware calibration");
    core.SetTouch(false, 0u, 0u);
    t.Expect((arm7.Read16(0x04000136u) & 0x40u) != 0u && convert(0xD1u) == 0u && convert(0x91u) == 0xFFFu,
        "lifting the pen reads as up, X 000h and Y FFFh");
}

void TestIndsCoreDirectNdsBoot(TestContext& t) {
    const auto dir = MakeTempRoot() / "inds-core-nds";
    std::filesystem::create_directories(dir);
    const auto nds = dir / "test.nds";
    WriteFile(nds, BuildSyntheticNdsRom());

    emugbds::inds::Core core;
    std::string error;
    t.Expect(
        core.Configure(
            std::nullopt,
            std::nullopt,
            std::nullopt,
            emugbds::core::DsBootMode::Direct,
            false,
            error),
        "inds core configures for direct boot");
    error.clear();
    t.Expect(core.Initialize(error), "inds core initializes in direct mode");
    error.clear();
    t.Expect(core.LoadPrimaryRom(nds, error), "inds core loads NDS ROM");
    t.Expect(core.nds_header().has_value(), "inds core exposes parsed NDS header");
    t.Expect(core.arm9().r[15] == 0x02000000u, "inds ARM9 PC starts at NDS header entry");
    t.Expect(core.arm7().r[15] == 0x02380000u, "inds ARM7 PC starts at NDS header entry");
    auto& memory = const_cast<emugbds::inds::MemoryBus&>(core.memory());
    t.Expect(memory.arm9().Read32(0x027FF800u) == memory.io().card().ChipId() &&
            memory.arm9().Read16(0x027FFC40u) == 1u,
        "direct boot leaves the chip ID and boot indicator where the BIOS would");
    t.Expect(memory.arm9().Read8(0x04000300u) == 1u && memory.arm7().Read8(0x04000300u) == 1u,
        "direct boot sets POSTFLG on both CPUs, as the BIOS/firmware boot does");

    error.clear();
    t.Expect(core.RunFrame(error), "inds core runs with NDS ROM");
    t.Expect(!core.PollTransition().has_value(), "inds direct NDS boot does not emit slot2 transition");
}

void TestNdsBannerIcon(TestContext& t) {
    const auto dir = MakeTempRoot() / "nds-banner";
    const auto path = dir / "banner.nds";
    std::array<uint32_t, 32 * 32> icon{};
    constexpr uint32_t kBanner = 0x400u;
    std::vector<uint8_t> rom = BuildSyntheticNdsRom();
    rom.resize(kBanner + 0x240u);
    WriteLe32(rom, 0x68u, kBanner);
    WriteLe16(rom, kBanner, 1u);
    rom[kBanner + 0x20u] = 0x21u;                     // tile 0: pixel (0, 0) colour 1, (1, 0) colour 2
    rom[kBanner + 0x20u + 32u + 4u] = 0x30u;          // tile 1, its second row: (9, 1) colour 3
    rom[kBanner + 0x20u + 15u * 32u + 31u] = 0xF0u;   // tile 15, its last pixel: (31, 31) colour 15
    WriteLe16(rom, kBanner + 0x220u, 0x7FFFu);        // colour 0 is transparent whatever it says
    WriteLe16(rom, kBanner + 0x222u, 0x001Fu);
    WriteLe16(rom, kBanner + 0x224u, 0x03E0u);
    WriteLe16(rom, kBanner + 0x226u, 0x7C00u);
    WriteLe16(rom, kBanner + 0x23Eu, 0x4210u);
    WriteFile(path, rom);
    t.Expect(nds::ReadNdsBannerIcon(path, icon), "a banner icon is read");
    t.Expect(icon[0] == 0xFF0000FFu && icon[1] == 0xFF00FF00u && icon[32u + 9u] == 0xFFFF0000u && icon[31u * 32u + 31u] == 0xFF848484u,
        "its tiles, nibbles and BGR555 colours are where they belong");
    t.Expect(icon[2] == 0u && std::count(icon.begin(), icon.end(), 0u) == 1020, "colour 0 is transparent");

    const auto refused = [&](const std::vector<uint8_t>& bytes, std::string_view what) {
        WriteFile(path, bytes);
        t.Expect(!nds::ReadNdsBannerIcon(path, icon) && std::count(icon.begin(), icon.end(), 0u) == 1024, what);
    };
    auto broken = rom;
    broken.pop_back();
    refused(broken, "a banner cut off by the end of the file is refused");
    broken = rom;
    WriteLe32(broken, 0x68u, 0u);
    refused(broken, "a ROM without a banner has no icon");
    WriteLe32(broken, 0x68u, 0xFFFFFFF0u);
    refused(broken, "a banner far outside the file is refused");
    broken = rom;
    WriteLe16(broken, kBanner, 0xFFFFu);
    refused(broken, "erased data is no banner");
    broken = rom;
    std::fill_n(broken.begin() + kBanner + 0x20u, 0x200u, uint8_t{0u});
    refused(broken, "an empty icon is as good as none");
    refused(std::vector<uint8_t>(0x20u), "a file shorter than a header has no icon");
    std::filesystem::remove_all(dir);
    t.Expect(!nds::ReadNdsBannerIcon(path, icon), "a missing file has no icon");
}

} // namespace

std::vector<NamedTest> DsTests() {
    return {
        {"inds_memory_bus", &TestIndsMemoryBus},
        {"nds_banner_icon", &TestNdsBannerIcon},
        {"inds_cp15_and_tcm", &TestIndsCp15AndTcm},
        {"inds_wramcnt", &TestIndsWramcnt},
        {"inds_direct_boot_runs_both_cpus", &TestIndsDirectBootRunsBothCpus},
        {"inds_timers", &TestIndsTimers},
        {"inds_ipc", &TestIndsIpc},
        {"inds_io_interrupts_and_dma", &TestIndsIoInterruptsAndDma},
        {"inds_interrupt_timing", &TestIndsInterruptTiming},
        {"inds_irq_wakes_halted_arm9", &TestIndsIrqWakesHaltedArm9},
        {"inds_hle_bios_swis", &TestIndsHleBiosSwis},
        {"inds_hle_bios_irq_and_intrwait", &TestIndsHleBiosIrqAndIntrWait},
        {"inds_caches", &TestIndsCaches},
        {"keypad_interrupts", &TestKeypadInterrupts},
        {"inds_lid_and_sleep", &TestIndsLidAndSleep},
        {"inds_timer_within_slice", &TestIndsTimerWithinSlice},
        {"inds_hblank_flag_length", &TestIndsHBlankFlagLength},
        {"inds_haltcnt_gba_mode_transition", &TestIndsHaltcntGbaModeTransition},
        {"inds_core_firmware_slot2_transition", &TestIndsCoreFirmwareSlot2Transition},
        {"inds_core_real_firmware_boot", &TestIndsCoreRealFirmwareBoot},
        {"inds_keys_and_touch", &TestIndsKeysAndTouch},
        {"inds_core_direct_nds_boot", &TestIndsCoreDirectNdsBoot},
    };
}

} // namespace emugbds::tests
