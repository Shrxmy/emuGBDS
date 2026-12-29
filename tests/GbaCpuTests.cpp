#include "TestSupport.h"

namespace emugbds::tests {
namespace {

void TestIngbaCpuFiqBanking(TestContext& t) {
    const auto dir = MakeTempRoot() / "ingba-cpu-fiq-banking";
    std::filesystem::create_directories(dir);
    const auto gba_rom = dir / "fiq_banking.gba";

    constexpr uint32_t kSystemMode = 0x1Fu;
    constexpr uint32_t kFiqMode = 0x11u;
    constexpr uint32_t kLiteralBase = 0x60u;

    std::vector<uint8_t> rom = BuildSyntheticGbaRom();
    auto write_ldr = [&](uint32_t address, uint32_t rd, uint32_t literal_address) {
        WriteWordLe(rom, address, EncodeLdrLiteralAt(rd, address, literal_address));
    };

    write_ldr(0x00u, 0u, kLiteralBase + 0x00u);
    WriteWordLe(rom, 0x04u, EncodeMsrCpsrControl(0u));
    write_ldr(0x08u, 8u, kLiteralBase + 0x04u);
    write_ldr(0x0Cu, 9u, kLiteralBase + 0x08u);
    write_ldr(0x10u, 10u, kLiteralBase + 0x0Cu);
    write_ldr(0x14u, 11u, kLiteralBase + 0x10u);
    write_ldr(0x18u, 12u, kLiteralBase + 0x14u);
    write_ldr(0x1Cu, 13u, kLiteralBase + 0x18u);
    write_ldr(0x20u, 14u, kLiteralBase + 0x1Cu);
    write_ldr(0x24u, 0u, kLiteralBase + 0x20u);
    WriteWordLe(rom, 0x28u, EncodeMsrCpsrControl(0u));
    write_ldr(0x2Cu, 8u, kLiteralBase + 0x24u);
    write_ldr(0x30u, 9u, kLiteralBase + 0x28u);
    write_ldr(0x34u, 10u, kLiteralBase + 0x2Cu);
    write_ldr(0x38u, 11u, kLiteralBase + 0x30u);
    write_ldr(0x3Cu, 12u, kLiteralBase + 0x34u);
    write_ldr(0x40u, 13u, kLiteralBase + 0x38u);
    write_ldr(0x44u, 14u, kLiteralBase + 0x3Cu);
    write_ldr(0x48u, 0u, kLiteralBase + 0x40u);
    WriteWordLe(rom, 0x4Cu, EncodeMsrCpsrControl(0u));
    WriteWordLe(rom, 0x50u, EncodeBranchRelativeWords(-2));

    WriteWordLe(rom, kLiteralBase + 0x00u, kSystemMode);
    WriteWordLe(rom, kLiteralBase + 0x04u, 0x11111111u);
    WriteWordLe(rom, kLiteralBase + 0x08u, 0x22222222u);
    WriteWordLe(rom, kLiteralBase + 0x0Cu, 0x33333333u);
    WriteWordLe(rom, kLiteralBase + 0x10u, 0x44444444u);
    WriteWordLe(rom, kLiteralBase + 0x14u, 0x55555555u);
    WriteWordLe(rom, kLiteralBase + 0x18u, 0x02001000u);
    WriteWordLe(rom, kLiteralBase + 0x1Cu, 0x08000100u);
    WriteWordLe(rom, kLiteralBase + 0x20u, kFiqMode);
    WriteWordLe(rom, kLiteralBase + 0x24u, 0xAAAAAAAAu);
    WriteWordLe(rom, kLiteralBase + 0x28u, 0xBBBBBBBBu);
    WriteWordLe(rom, kLiteralBase + 0x2Cu, 0xCCCCCCCCu);
    WriteWordLe(rom, kLiteralBase + 0x30u, 0xDDDDDDDDu);
    WriteWordLe(rom, kLiteralBase + 0x34u, 0xEEEEEEEEu);
    WriteWordLe(rom, kLiteralBase + 0x38u, 0x02002000u);
    WriteWordLe(rom, kLiteralBase + 0x3Cu, 0x08000200u);
    WriteWordLe(rom, kLiteralBase + 0x40u, kSystemMode);
    WriteFile(gba_rom, rom);

    emugbds::ingba::Core core;
    std::string error;
    t.Expect(core.Initialize(error), "ingba FIQ banking core initializes");
    error.clear();
    t.Expect(core.LoadRom(gba_rom, error), "ingba FIQ banking core loads ROM");
    error.clear();
    t.Expect(core.RunFrame(error), "ingba FIQ banking core runs frame");

    t.Expect((core.cpu().cpsr & 0x1Fu) == kSystemMode, "FIQ banking program returns to System mode");
    t.Expect(core.cpu().r[8] == 0x11111111u, "FIQ preserves shared r8");
    t.Expect(core.cpu().r[9] == 0x22222222u, "FIQ preserves shared r9");
    t.Expect(core.cpu().r[10] == 0x33333333u, "FIQ preserves shared r10");
    t.Expect(core.cpu().r[11] == 0x44444444u, "FIQ preserves shared r11");
    t.Expect(core.cpu().r[12] == 0x55555555u, "FIQ preserves shared r12");
    t.Expect(core.cpu().r[13] == 0x02001000u, "FIQ preserves System SP");
    t.Expect(core.cpu().r[14] == 0x08000100u, "FIQ preserves System LR");
    t.Expect(core.cpu().banked_r8_r14_fiq[0] == 0xAAAAAAAAu, "FIQ keeps banked r8");
    t.Expect(core.cpu().banked_r8_r14_fiq[6] == 0x08000200u, "FIQ keeps banked LR");
}

void TestIngbaFiqUserBankTransfers(TestContext& t) {
    const auto dir = MakeTempRoot() / "ingba-fiq-user-transfers";
    std::filesystem::create_directories(dir);
    const auto gba_rom = dir / "fiq_user_transfers.gba";

    constexpr uint32_t kLiteralBase = 0x100u;
    constexpr uint32_t kUserValuesOffset = 0x10u;
    constexpr uint32_t kFiqValuesOffset = 0x2Cu;
    constexpr uint32_t kNewValuesOffset = 0x48u;
    constexpr uint32_t kUserRegisterList = 0x7F00u; // r8-r14
    constexpr uint32_t kLowRegisterList = 0x00FEu;  // r1-r7

    std::vector<uint8_t> rom = BuildSyntheticGbaRom();
    auto write_ldr = [&](uint32_t address, uint32_t rd, uint32_t literal_address) {
        WriteWordLe(rom, address, EncodeLdrLiteralAt(rd, address, literal_address));
    };

    write_ldr(0x00u, 1u, kLiteralBase + 0x00u);
    WriteWordLe(rom, 0x04u, EncodeMsrCpsrControl(1u));
    write_ldr(0x08u, 0u, kLiteralBase + 0x04u);
    write_ldr(0x0Cu, 8u, kLiteralBase + kUserValuesOffset + 0x00u);
    write_ldr(0x10u, 9u, kLiteralBase + kUserValuesOffset + 0x04u);
    write_ldr(0x14u, 10u, kLiteralBase + kUserValuesOffset + 0x08u);
    write_ldr(0x18u, 11u, kLiteralBase + kUserValuesOffset + 0x0Cu);
    write_ldr(0x1Cu, 12u, kLiteralBase + kUserValuesOffset + 0x10u);
    write_ldr(0x20u, 13u, kLiteralBase + kUserValuesOffset + 0x14u);
    write_ldr(0x24u, 14u, kLiteralBase + kUserValuesOffset + 0x18u);
    write_ldr(0x28u, 1u, kLiteralBase + 0x08u);
    WriteWordLe(rom, 0x2Cu, EncodeMsrCpsrControl(1u));
    write_ldr(0x30u, 8u, kLiteralBase + kFiqValuesOffset + 0x00u);
    write_ldr(0x34u, 9u, kLiteralBase + kFiqValuesOffset + 0x04u);
    write_ldr(0x38u, 10u, kLiteralBase + kFiqValuesOffset + 0x08u);
    write_ldr(0x3Cu, 11u, kLiteralBase + kFiqValuesOffset + 0x0Cu);
    write_ldr(0x40u, 12u, kLiteralBase + kFiqValuesOffset + 0x10u);
    write_ldr(0x44u, 13u, kLiteralBase + kFiqValuesOffset + 0x14u);
    write_ldr(0x48u, 14u, kLiteralBase + kFiqValuesOffset + 0x18u);
    WriteWordLe(rom, 0x4Cu, EncodeStmiaUser(0u, kUserRegisterList));
    WriteWordLe(rom, 0x50u, EncodeLdmiaNoWriteback(0u, kLowRegisterList));
    WriteWordLe(rom, 0x54u, EncodeStrReg(7u, 0u, 0x1Cu)); // Preserve STM^'s observed r14.
    write_ldr(0x58u, 1u, kLiteralBase + kNewValuesOffset + 0x00u);
    write_ldr(0x5Cu, 2u, kLiteralBase + kNewValuesOffset + 0x04u);
    write_ldr(0x60u, 3u, kLiteralBase + kNewValuesOffset + 0x08u);
    write_ldr(0x64u, 4u, kLiteralBase + kNewValuesOffset + 0x0Cu);
    write_ldr(0x68u, 5u, kLiteralBase + kNewValuesOffset + 0x10u);
    write_ldr(0x6Cu, 6u, kLiteralBase + kNewValuesOffset + 0x14u);
    write_ldr(0x70u, 7u, kLiteralBase + kNewValuesOffset + 0x18u);
    WriteWordLe(rom, 0x74u, EncodeStmiaNoWriteback(0u, kLowRegisterList));
    WriteWordLe(rom, 0x78u, EncodeLdmiaUser(0u, kUserRegisterList));
    write_ldr(0x7Cu, 1u, kLiteralBase + 0x00u);
    WriteWordLe(rom, 0x80u, EncodeMsrCpsrControl(1u));
    write_ldr(0x84u, 1u, kLiteralBase + 0x0Cu);
    WriteWordLe(rom, 0x88u, EncodeLdrReg(0u, 1u, 0u));
    WriteWordLe(rom, 0x8Cu, EncodeBranchRelativeWords(-2));

    WriteWordLe(rom, kLiteralBase + 0x00u, 0x0000001Fu); // System mode.
    WriteWordLe(rom, kLiteralBase + 0x04u, 0x02000020u); // Transfer base.
    WriteWordLe(rom, kLiteralBase + 0x08u, 0x00000011u); // FIQ mode.
    WriteWordLe(rom, kLiteralBase + 0x0Cu, 0x0200003Cu); // STM^ observation marker.
    WriteWordLe(rom, kLiteralBase + kUserValuesOffset + 0x00u, 0x11111111u);
    WriteWordLe(rom, kLiteralBase + kUserValuesOffset + 0x04u, 0x22222222u);
    WriteWordLe(rom, kLiteralBase + kUserValuesOffset + 0x08u, 0x33333333u);
    WriteWordLe(rom, kLiteralBase + kUserValuesOffset + 0x0Cu, 0x44444444u);
    WriteWordLe(rom, kLiteralBase + kUserValuesOffset + 0x10u, 0x55555555u);
    WriteWordLe(rom, kLiteralBase + kUserValuesOffset + 0x14u, 0x02001000u);
    WriteWordLe(rom, kLiteralBase + kUserValuesOffset + 0x18u, 0x08000100u);
    WriteWordLe(rom, kLiteralBase + kFiqValuesOffset + 0x00u, 0xAAAAAAAAu);
    WriteWordLe(rom, kLiteralBase + kFiqValuesOffset + 0x04u, 0xBBBBBBBBu);
    WriteWordLe(rom, kLiteralBase + kFiqValuesOffset + 0x08u, 0xCCCCCCCCu);
    WriteWordLe(rom, kLiteralBase + kFiqValuesOffset + 0x0Cu, 0xDDDDDDDDu);
    WriteWordLe(rom, kLiteralBase + kFiqValuesOffset + 0x10u, 0xEEEEEEEEu);
    WriteWordLe(rom, kLiteralBase + kFiqValuesOffset + 0x14u, 0x02002000u);
    WriteWordLe(rom, kLiteralBase + kFiqValuesOffset + 0x18u, 0x08000200u);
    WriteWordLe(rom, kLiteralBase + kNewValuesOffset + 0x00u, 0x12121212u);
    WriteWordLe(rom, kLiteralBase + kNewValuesOffset + 0x04u, 0x23232323u);
    WriteWordLe(rom, kLiteralBase + kNewValuesOffset + 0x08u, 0x34343434u);
    WriteWordLe(rom, kLiteralBase + kNewValuesOffset + 0x0Cu, 0x45454545u);
    WriteWordLe(rom, kLiteralBase + kNewValuesOffset + 0x10u, 0x56565656u);
    WriteWordLe(rom, kLiteralBase + kNewValuesOffset + 0x14u, 0x02003000u);
    WriteWordLe(rom, kLiteralBase + kNewValuesOffset + 0x18u, 0x08000300u);
    WriteFile(gba_rom, rom);

    emugbds::ingba::Core core;
    std::string error;
    t.Expect(core.Initialize(error), "ingba FIQ user-transfer core initializes");
    error.clear();
    t.Expect(core.LoadRom(gba_rom, error), "ingba FIQ user-transfer core loads ROM");
    error.clear();
    t.Expect(core.RunFrame(error), "ingba FIQ user-transfer core runs frame");

    t.Expect((core.cpu().cpsr & 0x1Fu) == 0x1Fu, "FIQ user-transfer program returns to System mode");
    t.Expect(core.cpu().r[0] == 0x08000100u, "STM^ reads the User-bank LR while in FIQ");
    t.Expect(core.cpu().r[8] == 0x12121212u, "LDM^ writes the shared/User r8");
    t.Expect(core.cpu().r[9] == 0x23232323u, "LDM^ writes the shared/User r9");
    t.Expect(core.cpu().r[10] == 0x34343434u, "LDM^ writes the shared/User r10");
    t.Expect(core.cpu().r[11] == 0x45454545u, "LDM^ writes the shared/User r11");
    t.Expect(core.cpu().r[12] == 0x56565656u, "LDM^ writes the shared/User r12");
    t.Expect(core.cpu().r[13] == 0x02003000u, "LDM^ writes the User-bank SP");
    t.Expect(core.cpu().r[14] == 0x08000300u, "LDM^ writes the User-bank LR");
    t.Expect(core.cpu().banked_r8_r14_fiq[0] == 0xAAAAAAAAu, "LDM^ leaves active FIQ r8 untouched");
}

void TestIngbaIrqReturnsToThumb(TestContext& t) {
    const auto dir = MakeTempRoot() / "ingba-irq-thumb-return";
    std::filesystem::create_directories(dir);
    const auto gba_rom = dir / "irq_thumb_return.gba";

    constexpr uint32_t kLiteralBase = 0xC0u;
    std::vector<uint8_t> rom = BuildSyntheticGbaRom();
    auto write_ldr = [&](uint32_t address, uint32_t rd, uint32_t literal_address) {
        WriteWordLe(rom, address, EncodeLdrLiteralAt(rd, address, literal_address));
    };

    write_ldr(0x00u, 0u, kLiteralBase + 0x00u);
    WriteWordLe(rom, 0x04u, EncodeMsrCpsrControl(0u));
    write_ldr(0x08u, 0u, kLiteralBase + 0x04u);
    write_ldr(0x0Cu, 1u, kLiteralBase + 0x08u);
    WriteWordLe(rom, 0x10u, EncodeStrReg(0u, 1u, 0u));
    write_ldr(0x14u, 1u, kLiteralBase + 0x0Cu);
    WriteWordLe(rom, 0x18u, EncodeMovImm(0u, 1u));
    WriteWordLe(rom, 0x1Cu, EncodeStrReg(0u, 1u, 0u));
    write_ldr(0x20u, 1u, kLiteralBase + 0x10u);
    WriteWordLe(rom, 0x24u, EncodeStrReg(0u, 1u, 0u));
    write_ldr(0x28u, 1u, kLiteralBase + 0x14u);
    WriteWordLe(rom, 0x2Cu, EncodeMovImm(0u, 8u));
    WriteWordLe(rom, 0x30u, EncodeStrReg(0u, 1u, 0u));
    write_ldr(0x34u, 0u, kLiteralBase + 0x1Cu);
    WriteWordLe(rom, 0x38u, EncodeArmBx(0u));

    write_ldr(0x40u, 1u, kLiteralBase + 0x18u);
    WriteWordLe(rom, 0x44u, EncodeLdrhImm(5u, 1u, 2u));
    WriteWordLe(rom, 0x48u, EncodeMovImm(0u, 1u));
    WriteWordLe(rom, 0x4Cu, EncodeStrhImm(0u, 1u, 2u));
    WriteWordLe(rom, 0x50u, EncodeMovImm(4u, 0x77u));
    WriteWordLe(rom, 0x54u, EncodeArmBx(14u));

    WriteLe16(rom, 0x80u, EncodeThumbSwi(0x02u));
    WriteLe16(rom, 0x82u, EncodeThumbBRelative(-2));

    WriteWordLe(rom, kLiteralBase + 0x00u, 0x0000001Fu); // System mode, IRQ enabled.
    WriteWordLe(rom, kLiteralBase + 0x04u, 0x08000040u); // ARM IRQ callback in ROM.
    WriteWordLe(rom, kLiteralBase + 0x08u, 0x03007FFCu); // IRQ callback slot.
    WriteWordLe(rom, kLiteralBase + 0x0Cu, 0x04000200u); // IE.
    WriteWordLe(rom, kLiteralBase + 0x10u, 0x04000208u); // IME.
    WriteWordLe(rom, kLiteralBase + 0x14u, 0x04000004u); // DISPSTAT.
    WriteWordLe(rom, kLiteralBase + 0x18u, 0x04000200u); // IE/IF base for handler.
    WriteWordLe(rom, kLiteralBase + 0x1Cu, 0x08000081u); // Thumb entry in ROM.
    WriteFile(gba_rom, rom);

    emugbds::ingba::Core core;
    std::string error;
    t.Expect(core.Initialize(error), "ingba Thumb IRQ return core initializes");
    error.clear();
    t.Expect(core.LoadRom(gba_rom, error), "ingba Thumb IRQ return core loads ROM");
    error.clear();
    t.Expect(core.RunFrame(error), "ingba Thumb IRQ return core runs frame");

    t.Expect(core.cpu().r[4] == 0x77u, "IRQ handler runs while interrupted code was Thumb");
    t.Expect(core.cpu().r[5] == 0x0001u, "Thumb-origin IRQ handler observes IF");
    t.Expect((core.cpu().cpsr & (1u << 5u)) != 0u, "IRQ return restores Thumb state");
    t.Expect(core.cpu().r[15] == 0x08000082u, "IRQ return preserves Thumb PC bit alignment");
    t.Expect(core.iflags() == 0u, "Thumb-origin IRQ is acknowledged by the handler");
}

void TestIngbaMultiplyInstruction(TestContext& t) {
    const auto dir = MakeTempRoot() / "ingba-multiply";
    std::filesystem::create_directories(dir);
    const auto gba_rom = dir / "mul.gba";

    std::vector<uint32_t> words = {
        EncodeMovImm(1, 6),
        EncodeMovImm(2, 7),
        EncodeMul(0, 1, 2),
        EncodeBranchRelativeWords(-2),
    };
    WriteFile(gba_rom, BuildProgramGbaRom(words));

    emugbds::ingba::Core core;
    std::string error;
    t.Expect(core.Initialize(error), "ingba multiply core initializes");
    error.clear();
    t.Expect(core.LoadRom(gba_rom, error), "ingba multiply core loads ROM");
    error.clear();
    t.Expect(core.RunFrame(error), "ingba multiply core runs frame");
    t.Expect(core.cpu().r[0] == 42u, "ingba multiply writes expected result");
    t.Expect(core.unsupported_arm_stats().multiply == 0u, "ingba multiply handled without unsupported multiply class");
}

// What the carry flag is after a long multiplication on a console, from mGBA's test suite.
void TestIngbaMultiplyCarry(TestContext& t) {
    struct Case {
        uint32_t rm, rs;
        bool is_signed, carry;
    };
    constexpr std::array<Case, 16> kCases = {{
        {0x80000001u, 0x7FFFFFFFu, false, true}, {0x80000000u, 0x80000001u, false, true}, {0x7FFFFFFFu, 0x80000001u, true, true},
        {0x80000000u, 0x7FFFFFFFu, true, true}, {0x7FFFFFFFu, 0x80000000u, true, true}, {0x00000000u, 0x80000001u, true, true},
        {0x00000001u, 0x80000000u, true, true}, {0x80000001u, 0x80000001u, false, true}, {0x00000000u, 0x80000000u, false, false},
        {0x00000001u, 0x7FFFFFFFu, false, false}, {0xFFFFFFFFu, 0x00000000u, true, false}, {0x7FFFFFFFu, 0x7FFFFFFFu, true, false},
        {0x00000000u, 0x00000000u, true, false}, {0x80000000u, 0xFFFFFFFFu, true, false}, {0xFFFFFFFFu, 0x00000001u, true, false},
        {0x00000000u, 0x7FFFFFFFu, false, false},
    }};
    std::vector<uint32_t> program;
    for (const Case& c : kCases) {
        program.insert(program.end(), {0xE59F1000u, 0xE59F2000u, 0xEA000001u, c.rm, c.rs}); // ldr r1 / ldr r2 / b over them
        program.push_back(0xE1500000u);                                                      // cmp r0,r0: carry set
        program.push_back((c.is_signed ? 0xE0D00090u : 0xE0900090u) | 4u << 16u | 3u << 12u | 2u << 8u | 1u); // xMULLS r3,r4,r1,r2
        program.push_back(0xE0A66006u);                                                      // adc r6,r6,r6: the flag goes in at the bottom
        program.push_back(0xE0277004u);                                                      // eor r7,r7,r4: the result's high half still counts
    }
    program.push_back(EncodeBranchRelativeWords(-2));
    for (size_t i = 0u; i < kCases.size(); ++i) { // where the literals are
        program[i * 9u] |= 4u;
        program[i * 9u + 1u] |= 4u;
    }
    const auto core = RunGbaProgram(t, "multiply-carry", BuildProgramGbaRom(program));
    uint32_t high = 0u;
    for (size_t i = 0u; i < kCases.size(); ++i) {
        const Case& c = kCases[i];
        t.Expect(((core->cpu().r[6] >> (kCases.size() - 1u - i)) & 1u) == (c.carry ? 1u : 0u), "the carry of multiplication " + std::to_string(i));
        const uint64_t product = c.is_signed ? static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(c.rm)) * static_cast<int32_t>(c.rs))
            : static_cast<uint64_t>(c.rm) * c.rs;
        high ^= static_cast<uint32_t>(product >> 32u);
    }
    t.Expect(core->cpu().r[7] == high, "the products are right");
}

void TestIngbaBlockTransferInstruction(TestContext& t) {
    const auto dir = MakeTempRoot() / "ingba-block-transfer";
    std::filesystem::create_directories(dir);
    const auto gba_rom = dir / "block.gba";

    std::vector<uint32_t> words = {
        EncodeLdrLiteral(4, 0x24),      // r4 = [pc + 0x24] -> 0x2C literal
        EncodeMovImm(0, 1),
        EncodeMovImm(1, 2),
        EncodeMovImm(2, 3),
        EncodeStmiaWriteback(4, 0x0007), // store r0-r2
        EncodeMovImm(0, 0),
        EncodeMovImm(1, 0),
        EncodeMovImm(2, 0),
        EncodeSubImm(4, 4, 12),
        EncodeLdmiaWriteback(4, 0x0007), // load r0-r2
        EncodeBranchRelativeWords(-2),
    };

    std::vector<uint8_t> rom = BuildProgramGbaRom(words);
    WriteWordLe(rom, 0x2Cu, 0x02000020u);
    WriteFile(gba_rom, rom);

    emugbds::ingba::Core core;
    std::string error;
    t.Expect(core.Initialize(error), "ingba block-transfer core initializes");
    error.clear();
    t.Expect(core.LoadRom(gba_rom, error), "ingba block-transfer core loads ROM");
    error.clear();
    t.Expect(core.RunFrame(error), "ingba block-transfer core runs frame");
    t.Expect(core.cpu().r[0] == 1u, "ingba LDM restores r0");
    t.Expect(core.cpu().r[1] == 2u, "ingba LDM restores r1");
    t.Expect(core.cpu().r[2] == 3u, "ingba LDM restores r2");
    t.Expect(core.unsupported_arm_stats().block_transfer == 0u, "ingba block transfer handled without unsupported class");
}

void TestIngbaArmHalfwordTransfer(TestContext& t) {
    const auto dir = MakeTempRoot() / "ingba-arm-halfword";
    std::filesystem::create_directories(dir);
    const auto gba_rom = dir / "arm_halfword.gba";

    std::vector<uint32_t> words = {
        EncodeLdrLiteral(4, 0x18), // 0x20: base pointer
        EncodeLdrLiteral(0, 0x18), // 0x24: value 0x1234
        EncodeStrhImm(0, 4, 0),
        EncodeLdrhImm(1, 4, 0),
        EncodeLdrsbImm(2, 4, 1),
        EncodeLdrshImm(3, 4, 0),
        EncodeBranchRelativeWords(-2),
    };

    std::vector<uint8_t> rom = BuildProgramGbaRom(words);
    WriteWordLe(rom, 0x20u, 0x02000020u);
    WriteWordLe(rom, 0x24u, 0x00001234u);
    WriteFile(gba_rom, rom);

    emugbds::ingba::Core core;
    std::string error;
    t.Expect(core.Initialize(error), "ingba halfword core initializes");
    error.clear();
    t.Expect(core.LoadRom(gba_rom, error), "ingba halfword core loads ROM");
    error.clear();
    t.Expect(core.RunFrame(error), "ingba halfword core runs frame");
    t.Expect(core.cpu().r[1] == 0x00001234u, "ingba LDRH loads expected halfword");
    t.Expect(core.cpu().r[2] == 0x00000012u, "ingba LDRSB sign-extends expected byte");
    t.Expect(core.cpu().r[3] == 0x00001234u, "ingba LDRSH sign-extends expected halfword");
}

void TestIngbaSwiCpuSetInstruction(TestContext& t) {
    const auto dir = MakeTempRoot() / "ingba-swi-cpuset";
    std::filesystem::create_directories(dir);
    const auto gba_rom = dir / "swi_cpuset.gba";

    std::vector<uint32_t> words = {
        EncodeLdrLiteral(0, 0x18), // src ptr at 0x20
        EncodeLdrLiteral(1, 0x18), // dst ptr at 0x24
        EncodeLdrLiteral(2, 0x18), // control at 0x28
        EncodeSwi(0x0B),           // CpuSet
        0xE5113004u,               // LDR r3, [r1, #-4]: like a BIOS, it leaves r1 behind the copied words
        EncodeBranchRelativeWords(-2),
    };

    std::vector<uint8_t> rom = BuildProgramGbaRom(words);
    WriteWordLe(rom, 0x20u, 0x08000040u); // source address (ROM)
    WriteWordLe(rom, 0x24u, 0x02000020u); // destination address (EWRAM)
    WriteWordLe(rom, 0x28u, 0x04000001u); // 32-bit copy count=1
    WriteWordLe(rom, 0x40u, 0x12345678u); // source word
    WriteFile(gba_rom, rom);

    emugbds::ingba::Core core;
    std::string error;
    t.Expect(core.Initialize(error), "ingba SWI core initializes");
    error.clear();
    t.Expect(core.LoadRom(gba_rom, error), "ingba SWI core loads ROM");
    error.clear();
    t.Expect(core.RunFrame(error), "ingba SWI core runs frame");
    t.Expect(core.cpu().r[3] == 0x12345678u, "ingba CpuSet SWI copied expected value");
    t.Expect(core.unsupported_arm_stats().software_interrupt == 0u, "ingba SWI class handled for CpuSet");

    // CpuFastSet counts words too, rounded up to 8: 9 words copy 16, not 72.
    WriteWordLe(rom, 0x0Cu, EncodeSwi(0x0C));
    WriteWordLe(rom, 0x28u, 9u);
    WriteFile(gba_rom, rom);
    emugbds::ingba::Core fast;
    t.Expect(fast.Initialize(error) && fast.LoadRom(gba_rom, error) && fast.RunFrame(error), "the CpuFastSet program runs");
    t.Expect(fast.bus().Read32(0x02000020u + 15u * 4u) == fast.bus().Read32(0x08000040u + 15u * 4u) &&
        fast.bus().Read32(0x02000020u + 15u * 4u) != 0u && fast.bus().Read32(0x02000020u + 16u * 4u) == 0u,
        "CpuFastSet copies its word count rounded up to 8 words");
}

void TestIngbaUnsupportedSwiClassCounter(TestContext& t) {
    const auto dir = MakeTempRoot() / "ingba-swi-unsupported";
    std::filesystem::create_directories(dir);
    const auto gba_rom = dir / "swi_bad.gba";

    std::vector<uint32_t> words = {
        EncodeSwi(0xFE),
        EncodeBranchRelativeWords(-3), // branch back to SWI instruction at 0x00
    };
    WriteFile(gba_rom, BuildProgramGbaRom(words));

    emugbds::ingba::Core core;
    std::string error;
    t.Expect(core.Initialize(error), "ingba unsupported SWI core initializes");
    error.clear();
    t.Expect(core.LoadRom(gba_rom, error), "ingba unsupported SWI core loads ROM");
    error.clear();
    t.Expect(core.RunFrame(error), "ingba unsupported SWI core still runs one frame below halt threshold");
    t.Expect(core.unsupported_arm_stats().software_interrupt > 0u, "ingba unsupported SWI increments software interrupt class counter");
    t.Expect(core.unsupported_arm_stats().generic == 0u, "ingba unsupported SWI does not pollute generic unsupported class");
}

void TestIngbaSwiLz77UnCompWram(TestContext& t) {
    const auto dir = MakeTempRoot() / "ingba-swi-lz77";
    std::filesystem::create_directories(dir);
    const auto gba_rom = dir / "swi_lz77.gba";

    std::vector<uint32_t> words = {
        EncodeLdrLiteral(0, 0x18), // src @0x20
        EncodeLdrLiteral(1, 0x18), // dst @0x24
        EncodeSwi(0x11),           // LZ77UnCompWram
        EncodeLdrReg(2, 1, 0),
        EncodeBranchRelativeWords(-2),
    };

    std::vector<uint8_t> rom = BuildProgramGbaRom(words);
    WriteWordLe(rom, 0x20u, 0x08000040u);
    WriteWordLe(rom, 0x24u, 0x02000020u);
    WriteWordLe(rom, 0x40u, 0x00000410u); // type=0x10, size=4
    rom[0x44u] = 0x00u;                   // 8 literal bytes flag
    rom[0x45u] = 0x12u;
    rom[0x46u] = 0x34u;
    rom[0x47u] = 0x56u;
    rom[0x48u] = 0x78u;
    WriteFile(gba_rom, rom);

    emugbds::ingba::Core core;
    std::string error;
    t.Expect(core.Initialize(error), "ingba lz77 SWI core initializes");
    error.clear();
    t.Expect(core.LoadRom(gba_rom, error), "ingba lz77 SWI core loads ROM");
    error.clear();
    t.Expect(core.RunFrame(error), "ingba lz77 SWI core runs frame");
    t.Expect(core.cpu().r[2] == 0x78563412u, "ingba LZ77UnCompWram SWI decompresses expected bytes");
}

void TestIngbaSwiRlUnCompWram(TestContext& t) {
    const auto dir = MakeTempRoot() / "ingba-swi-rl";
    std::filesystem::create_directories(dir);
    const auto gba_rom = dir / "swi_rl.gba";

    std::vector<uint32_t> words = {
        EncodeLdrLiteral(0, 0x18), // src @0x20
        EncodeLdrLiteral(1, 0x18), // dst @0x24
        EncodeSwi(0x14),           // RLUnCompWram
        EncodeLdrReg(2, 1, 0),
        EncodeBranchRelativeWords(-2),
    };

    std::vector<uint8_t> rom = BuildProgramGbaRom(words);
    WriteWordLe(rom, 0x20u, 0x08000040u);
    WriteWordLe(rom, 0x24u, 0x02000020u);
    WriteWordLe(rom, 0x40u, 0x00000430u); // type=0x30, size=4
    rom[0x44u] = 0x03u;                   // raw run, count=(3+1)=4
    rom[0x45u] = 0x9Au;
    rom[0x46u] = 0xBCu;
    rom[0x47u] = 0xDEu;
    rom[0x48u] = 0xF0u;
    WriteFile(gba_rom, rom);

    emugbds::ingba::Core core;
    std::string error;
    t.Expect(core.Initialize(error), "ingba rl SWI core initializes");
    error.clear();
    t.Expect(core.LoadRom(gba_rom, error), "ingba rl SWI core loads ROM");
    error.clear();
    t.Expect(core.RunFrame(error), "ingba rl SWI core runs frame");
    t.Expect(core.cpu().r[2] == 0xF0DEBC9Au, "ingba RLUnCompWram SWI decompresses expected bytes");
}

void TestIngbaSwiBgAffineSet(TestContext& t) {
    const auto dir = MakeTempRoot() / "ingba-swi-bgaffine";
    std::filesystem::create_directories(dir);
    const auto gba_rom = dir / "swi_bgaffine.gba";

    std::vector<uint32_t> words = {
        EncodeLdrLiteral(0, 0x18), // src @0x20
        EncodeLdrLiteral(1, 0x18), // dst @0x24
        EncodeMovImm(2, 1),        // count=1
        EncodeSwi(0x0E),           // BgAffineSet
        EncodeLdrReg(3, 1, 0),     // read pa/pb
        EncodeBranchRelativeWords(-2),
    };

    std::vector<uint8_t> rom = BuildProgramGbaRom(words);
    WriteWordLe(rom, 0x20u, 0x08000040u);
    WriteWordLe(rom, 0x24u, 0x02000020u);
    WriteWordLe(rom, 0x40u, 0x00000000u); // tex_x
    WriteWordLe(rom, 0x44u, 0x00000000u); // tex_y
    WriteLe16(rom, 0x48u, 0x0000u);       // disp_x
    WriteLe16(rom, 0x4Au, 0x0000u);       // disp_y
    WriteLe16(rom, 0x4Cu, 0x0100u);       // scale_x = 1.0
    WriteLe16(rom, 0x4Eu, 0x0100u);       // scale_y = 1.0
    WriteLe16(rom, 0x50u, 0x0000u);       // angle
    WriteLe16(rom, 0x52u, 0x0000u);       // padding
    WriteFile(gba_rom, rom);

    emugbds::ingba::Core core;
    std::string error;
    t.Expect(core.Initialize(error), "ingba BgAffineSet SWI core initializes");
    error.clear();
    t.Expect(core.LoadRom(gba_rom, error), "ingba BgAffineSet SWI core loads ROM");
    error.clear();
    t.Expect(core.RunFrame(error), "ingba BgAffineSet SWI core runs frame");
    t.Expect(core.cpu().r[3] == 0x00000100u, "ingba BgAffineSet writes identity matrix pa/pb");
}

// One SWI without a BIOS: r0-r3 in, `data` at 8000200h, a word of the result at 2000000h-200000Fh out.
void TestIngbaSwiResults(TestContext& t) {
    const auto call = [&](uint8_t swi, const std::array<uint32_t, 4u>& arguments, const std::vector<uint32_t>& data = {}) {
        std::vector<uint8_t> rom = BuildSyntheticGbaRom();
        for (uint32_t i = 0u; i < 4u; ++i) {
            WriteWordLe(rom, i * 4u, EncodeLdrLiteralAt(i, i * 4u, 0x40u + i * 4u));
            WriteWordLe(rom, 0x40u + i * 4u, arguments[i]);
        }
        WriteWordLe(rom, 0x10u, EncodeSwi(swi));
        WriteWordLe(rom, 0x14u, EncodeBranchRelativeWords(-2));
        for (size_t i = 0u; i < data.size(); ++i) {
            WriteWordLe(rom, 0x200u + i * 4u, data[i]);
        }
        auto core = RunGbaProgram(t, ("swi-" + std::to_string(swi)).c_str(), rom);
        t.Expect(core->unsupported_arm_stats().software_interrupt == 0u, "SWI " + std::to_string(swi) + " is supported");
        return core;
    };
    constexpr uint32_t kSource = 0x08000200u;
    constexpr uint32_t kOut = 0x02000000u;
    const auto r0 = [](const auto& core) { return core->cpu().r[0]; };
    const auto word = [](const auto& core, uint32_t address) { return core->bus().Read32(address); };

    // The answers below are the ones a GBA's own BIOS gives.
    t.Expect(r0(call(0x09u, {0x4000u, 0u, 0u, 0u})) == 0x2000u, "ArcTan of 1 is 45 degrees");
    t.Expect(r0(call(0x0Au, {0x1000u, 0x1000u, 0u, 0u})) == 0x2000u && r0(call(0x0Au, {0xFFFFF000u, 0u, 0u, 0u})) == 0x8000u &&
        r0(call(0x0Au, {0u, 0xFFFFF000u, 0u, 0u})) == 0xC000u, "ArcTan2 covers the whole circle");
    const auto wide = call(0x0Au, {0xC000u, 0x8000u, 0u, 0u});
    t.Expect(r0(wide) == 0x17F4u && wide->cpu().r[1] == 0xFFFFE390u && wide->cpu().r[3] == 0x170u,
        "ArcTan2 takes all 32 bits, and leaves what it worked with");
    const auto flat = call(0x09u, {0u, 5u, 0u, 5u});
    t.Expect(r0(flat) == 0u && flat->cpu().r[1] == 0u && flat->cpu().r[3] == 0xA2F9u, "ArcTan does as well");
    const auto by_zero = call(0x06u, {0xFFFFFFFFu, 0u, 0u, 0u});
    t.Expect(r0(by_zero) == 0xFFFFFFFFu && by_zero->cpu().r[3] == 1u, "-1 divided by 0");
    const auto object = call(0x0Fu, {kSource, kOut, 1u, 2u}, {0x01000100u, 0x00004000u}); // 90 degrees, unscaled
    t.Expect(word(object, kOut) == 0xFF000000u && word(object, kOut + 4u) == 0x00000100u, "ObjAffineSet turns by 90 degrees");
    t.Expect(word(call(0x10u, {kSource, kOut, kSource + 4u, 0u}, {0x000000B1u, 0x04010001u, 0u}), kOut) == 0x10110001u,
        "BitUnPack widens 1-bit pixels to 4 bits");
    t.Expect(word(call(0x10u, {kSource, kOut, kSource + 4u, 0u}, {0x000000B1u, 0x04010001u, 1u}), kOut) == 0x20220002u,
        "BitUnPack adds its offset to pixels that are not zero");
    t.Expect(word(call(0x13u, {kSource, kOut, 0u, 0u}, {0x00000424u, 0x0201C001u, 0x53000000u}), kOut) == 0x22112121u,
        "HuffUnComp follows its tree");
    t.Expect(word(call(0x16u, {kSource, kOut, 0u, 0u}, {0x00000481u, 0xFF010110u}), kOut) == 0x11121110u, "Diff8bitUnFilterWram sums up bytes");
    t.Expect(word(call(0x17u, {kSource, 0x06000000u, 0u, 0u}, {0x00000481u, 0xFF010110u}), 0x06000000u) == 0x11121110u,
        "Diff8bitUnFilterVram writes halfwords");
    t.Expect(word(call(0x18u, {kSource, kOut, 0u, 0u}, {0x00000482u, 0xFFFF0100u}), kOut) == 0x00FF0100u, "Diff16bitUnFilter sums up halfwords");
    t.Expect(r0(call(0x1Fu, {kSource, 168u, 0u, 0u}, {0u, 0x00800000u})) == 0x00400000u &&
        r0(call(0x1Fu, {kSource, 156u, 0u, 0u}, {0u, 0x00800000u})) == 0x00200000u, "MidiKey2Freq halves the frequency an octave down");
    t.Expect(r0(call(0x25u, {0u, 0u, 0u, 0u})) == 1u, "MultiBoot reports a failure: no other GBA is there");
    t.Expect((call(0x01u, {0x00u, 0u, 0u, 0u})->dispcnt() & 0x80u) != 0u, "RegisterRamReset blanks the screen");
    t.Expect(call(0x01u, {0x20u, 0u, 0u, 0u})->bus().Io16(0x04000134u) == 0x8000u, "RegisterRamReset leaves the serial port in general-purpose mode");
}

// The BIOS's sound driver. The numbers are what a BIOS file leaves in memory after the same calls.
void TestIngbaSoundDriver(TestContext& t) {
    constexpr uint32_t kArea = 0x03001000u;
    constexpr uint32_t kChannel = kArea + 0x50u;
    constexpr uint32_t kWave = 0x02001000u;
    constexpr uint32_t kCall = 0x03007000u; // where the program below takes its orders
    auto core = RunGbaProgram(t, "sound-driver", BuildProgramGbaRom({
        0xE3A08403u, // mov   r8,3000000h
        0xE2888A07u, // add   r8,r8,7000h
        0xE5989000u, // ldr   r9,[r8]       ; wait
        0xE3590000u, // cmp   r9,0
        0x0AFFFFFCu, // beq   wait
        0xE2885010u, // add   r5,r8,10h
        0xE895000Fu, // ldmia r5,{r0-r3}
        0xE1A0E00Fu, // mov   r14,r15
        0xE12FFF19u, // bx    r9
        0xE5880020u, // str   r0,[r8,20h]
        0xE3A09000u, // mov   r9,0
        0xE5889000u, // str   r9,[r8]
        0xEAFFFFF4u, // b     wait
    }));
    auto& bus = const_cast<emugbds::ingba::MemoryBus&>(core->bus());
    std::string error;
    const auto call = [&](uint32_t swi, uint32_t r0 = 0u, uint32_t r1 = 0u, uint32_t r2 = 0u) {
        bus.Write32(kCall + 0x40u, EncodeSwi(static_cast<uint8_t>(swi)));
        bus.Write32(kCall + 0x44u, 0xE12FFF1Eu);
        bus.Write32(kCall + 0x10u, r0);
        bus.Write32(kCall + 0x14u, r1);
        bus.Write32(kCall + 0x18u, r2);
        bus.Write32(kCall, kCall + 0x40u);
        for (int i = 0; i < 5 && bus.Read32(kCall) != 0u; ++i) {
            t.Expect(core->RunFrame(error), "a sound driver call runs: " + error);
        }
        return bus.Read32(kCall + 0x20u);
    };
    const auto frames = [&](int count) {
        for (int i = 0; i < count; ++i) {
            call(0x1Du);
            call(0x1Cu);
        }
    };
    const auto hash = [&](uint32_t address) { // FNV-1a of a sample buffer
        uint32_t value = 2166136261u;
        for (uint32_t i = 0u; i < 0x630u; ++i) {
            value = (value ^ bus.Read8(address + i)) * 16777619u;
        }
        return value;
    };
    const auto expect = [&](std::array<uint32_t, 6u> state, const char* message) {
        const std::array<uint32_t, 6u> now = {hash(kArea + 0x350u), hash(kArea + 0x980u), bus.Read32(kChannel), bus.Read32(kChannel + 8u),
            bus.Read32(kChannel + 0x18u), bus.Read8(kArea + 4u)};
        t.Expect(now == state, message);
    };

    constexpr uint32_t kSize = 400u;
    bus.Write32(kWave, 0x40000000u); // loops
    bus.Write32(kWave + 4u, 8192u * 1024u);
    bus.Write32(kWave + 8u, 37u);
    bus.Write32(kWave + 12u, kSize);
    for (uint32_t i = 0u; i <= kSize; ++i) {
        bus.Write8(kWave + 16u + i, static_cast<uint8_t>(i * 3u % 200u - 100u));
    }
    call(0x1Au, kArea);
    t.Expect(bus.Read32(0x03007FF0u) == kArea && bus.Read32(kArea) == 0x68736D53u && bus.Io16(0x04000100u) == 0xFB1Au &&
        bus.Io16(0x040000C6u) == 0xB600u && bus.Io32(0x040000C8u) == kArea + 0x980u, "SoundDriverInit starts both sound channels at 13379 Hz");
    bus.Write32(kChannel + 4u, 0x9680C828u); // attack 28h, decay C8h, sustain 80h, release 96h
    bus.Write32(kChannel + 0x20u, call(0x1Fu, kWave, 64u, 77u));
    bus.Write32(kChannel + 0x24u, kWave);
    bus.Write32(kChannel, 0x5AC80080u); // left 5Ah, right C8h, start
    frames(3);
    expect({0x113C2361u, 0x2CF7AA70u, 0x5AC80013u, 0x2A5D7800u, 0xEDu, 5u}, "a voice begins");
    frames(9);
    expect({0xFFB18197u, 0xA59970F2u, 0x5AC80011u, 0x2D648000u, 0x6Au, 3u}, "goes round its loop at the sustain level");
    call(0x1Bu, 0xA5u);
    bus.Write8(kChannel, static_cast<uint8_t>(bus.Read8(kChannel) | 0x40u));
    frames(3);
    expect({0xD7DE2277u, 0x3AECE105u, 0x5AC80051u, 0x08131900u, 0x130u, 7u}, "and fades out, with reverb");
    call(0x1Bu, 0x70000u);
    frames(3);
    expect({0xB5A40F9Bu, 0x3A3103BBu, 0x5AC80051u, 0x01030400u, 0x8Cu, 2u}, "the same at 21024 Hz");
    t.Expect(bus.Io16(0x04000100u) == 0xFCE2u, "for which the timer runs faster");
    call(0x1Eu);
    t.Expect(bus.Read8(kChannel) == 0u, "SoundChannelClear stops it");
    call(0x28u);
    t.Expect(bus.Io16(0x040000C6u) == 0u && bus.Read32(kArea + 0x350u) == 0u, "SoundDriverVSyncOff stops the DMA");
    call(0x29u);
    t.Expect(bus.Io16(0x040000C6u) == 0xB600u, "SoundDriverVSyncOn lets it go on");

    // The player on top of the driver is not emulated, and says so instead of staying silent.
    call(0x2Au, 0x02000000u);
    const uint32_t function = bus.Read32(0x0200008Cu);
    t.Expect(function != 0u && (function & 1u) != 0u, "SoundGetJumpList fills the list");
    t.Expect(core->unsupported_arm_stats().software_interrupt == 0u, "every call so far is supported");
    bus.Write32(kCall, function);
    core->RunFrame(error);
    t.Expect(core->unsupported_arm_stats().software_interrupt != 0u && core->last_unsupported_swi() == 0x20u, "a function from it is not");
}

// SWI 00h does not return: it goes to 8000000h, or 2000000h when 3007FFAh is set, with fresh stacks.
void TestIngbaSwiSoftReset(TestContext& t) {
    std::vector<uint8_t> rom = BuildSyntheticGbaRom();
    const std::vector<uint32_t> words = {
        EncodeLdrLiteralAt(4u, 0x00u, 0x40u), // 2000000h
        EncodeLdrLiteralAt(5u, 0x04u, 0x44u), // a branch to itself
        EncodeStrReg(5u, 4u, 0u),
        EncodeLdrLiteralAt(4u, 0x0Cu, 0x48u), // 3007FFAh
        EncodeMovImm(5u, 1u),
        EncodeStrhImm(5u, 4u, 0u),
        EncodeMovImm(13u, 0u),
        EncodeSwi(0x00u),
        EncodeMovImm(6u, 9u), // never reached
        EncodeBranchRelativeWords(-2),
    };
    for (size_t i = 0u; i < words.size(); ++i) {
        WriteWordLe(rom, i * 4u, words[i]);
    }
    WriteWordLe(rom, 0x40u, 0x02000000u);
    WriteWordLe(rom, 0x44u, EncodeBranchRelativeWords(-2));
    WriteWordLe(rom, 0x48u, 0x03007FFAu);
    const auto core = RunGbaProgram(t, "soft-reset", rom);
    t.Expect(core->cpu().r[15] == 0x02000000u && core->cpu().r[6] == 0u, "SoftReset goes to the address the flag picks");
    t.Expect(core->cpu().r[13] == 0x03007F00u && core->bus().Read16(0x03007FFAu) == 0u, "SoftReset sets the stack and clears the BIOS's RAM");
}

void TestIngbaThumbAluAndBranch(TestContext& t) {
    const auto dir = MakeTempRoot() / "ingba-thumb-alu";
    std::filesystem::create_directories(dir);
    const auto gba_rom = dir / "thumb_alu.gba";

    std::vector<uint8_t> rom = BuildSyntheticGbaRom();

    WriteWordLe(rom, 0x00u, EncodeLdrLiteral(0, 0x18)); // loads 0x08000041 from 0x20
    WriteWordLe(rom, 0x04u, EncodeArmBx(0));
    WriteWordLe(rom, 0x20u, 0x08000041u);

    WriteLe16(rom, 0x40u, EncodeThumbMovImm(1, 5));
    WriteLe16(rom, 0x42u, EncodeThumbMovImm(2, 7));
    WriteLe16(rom, 0x44u, EncodeThumbAddReg(0, 1, 2));
    WriteLe16(rom, 0x46u, EncodeThumbSubImm(0, 2));
    WriteLe16(rom, 0x48u, EncodeThumbCmpImm(0, 10));
    WriteLe16(rom, 0x4Au, EncodeThumbBRelative(-2)); // loop on the compare

    WriteFile(gba_rom, rom);

    emugbds::ingba::Core core;
    std::string error;
    t.Expect(core.Initialize(error), "ingba thumb ALU core initializes");
    error.clear();
    t.Expect(core.LoadRom(gba_rom, error), "ingba thumb ALU core loads ROM");
    error.clear();
    t.Expect(core.RunFrame(error), "ingba thumb ALU core runs frame");
    t.Expect(core.cpu().r[0] == 10u, "ingba thumb ALU program reaches expected value");
    t.Expect(core.unsupported_arm_stats().thumb == 0u, "ingba thumb ALU/branch path has no unsupported thumb class");
}

void TestIngbaThumbLoadStore(TestContext& t) {
    const auto dir = MakeTempRoot() / "ingba-thumb-loadstore";
    std::filesystem::create_directories(dir);
    const auto gba_rom = dir / "thumb_loadstore.gba";

    std::vector<uint8_t> rom = BuildSyntheticGbaRom();

    WriteWordLe(rom, 0x00u, EncodeLdrLiteral(0, 0x18)); // loads 0x08000041 from 0x20
    WriteWordLe(rom, 0x04u, EncodeArmBx(0));
    WriteWordLe(rom, 0x20u, 0x08000041u);

    WriteLe16(rom, 0x40u, EncodeThumbLdrLiteral(4, 0x0B)); // (0x44 + 0x0B*4)=0x70
    WriteLe16(rom, 0x42u, EncodeThumbMovImm(0, 0x5A));
    WriteLe16(rom, 0x44u, EncodeThumbStrbImm(0, 4, 0));
    WriteLe16(rom, 0x46u, EncodeThumbMovImm(0, 0));
    WriteLe16(rom, 0x48u, EncodeThumbLdrbImm(0, 4, 0));
    WriteLe16(rom, 0x4Au, EncodeThumbBRelative(-2)); // loop
    WriteWordLe(rom, 0x70u, 0x02000020u);

    WriteFile(gba_rom, rom);

    emugbds::ingba::Core core;
    std::string error;
    t.Expect(core.Initialize(error), "ingba thumb load/store core initializes");
    error.clear();
    t.Expect(core.LoadRom(gba_rom, error), "ingba thumb load/store core loads ROM");
    error.clear();
    t.Expect(core.RunFrame(error), "ingba thumb load/store core runs frame");
    t.Expect(core.cpu().r[0] == 0x5Au, "ingba thumb load/store program loads stored byte");
    t.Expect(core.unsupported_arm_stats().thumb == 0u, "ingba thumb load/store path has no unsupported thumb class");
}

void TestIngbaThumbBlInterworking(TestContext& t) {
    const auto dir = MakeTempRoot() / "ingba-thumb-bl";
    std::filesystem::create_directories(dir);
    const auto gba_rom = dir / "thumb_bl.gba";

    std::vector<uint8_t> rom = BuildSyntheticGbaRom();

    WriteWordLe(rom, 0x00u, EncodeLdrLiteral(0, 0x18)); // loads 0x08000041 from 0x20
    WriteWordLe(rom, 0x04u, EncodeArmBx(0));
    WriteWordLe(rom, 0x20u, 0x08000041u);

    WriteLe16(rom, 0x40u, EncodeThumbMovImm(0, 1));
    WriteLe16(rom, 0x42u, EncodeThumbBlPrefix(0x000u));
    WriteLe16(rom, 0x44u, EncodeThumbBlSuffix(0x003u)); // target = 0x4C
    WriteLe16(rom, 0x46u, EncodeThumbBRelative(-2));    // main loop
    WriteLe16(rom, 0x4Cu, EncodeThumbAddImm(0, 2));
    WriteLe16(rom, 0x4Eu, EncodeThumbBxReg(14));

    WriteFile(gba_rom, rom);

    emugbds::ingba::Core core;
    std::string error;
    t.Expect(core.Initialize(error), "ingba thumb BL core initializes");
    error.clear();
    t.Expect(core.LoadRom(gba_rom, error), "ingba thumb BL core loads ROM");
    error.clear();
    t.Expect(core.RunFrame(error), "ingba thumb BL core runs frame");
    t.Expect(core.cpu().r[0] == 3u, "ingba thumb BL/BX interworking returns expected result");
    t.Expect(core.unsupported_arm_stats().thumb == 0u, "ingba thumb BL path has no unsupported thumb class");
}

void TestIngbaThumbBlSuffixUsesLr(TestContext& t) {
    const auto dir = MakeTempRoot() / "ingba-thumb-bl-suffix";
    std::filesystem::create_directories(dir);
    const auto gba_rom = dir / "thumb_bl_suffix.gba";

    std::vector<uint8_t> rom = BuildSyntheticGbaRom();
    WriteWordLe(rom, 0x00u, EncodeLdrLiteralAt(0u, 0x00u, 0x20u));
    WriteWordLe(rom, 0x04u, EncodeLdrLiteralAt(14u, 0x04u, 0x24u)); // LR holds a BL prefix result.
    WriteWordLe(rom, 0x08u, EncodeArmBx(0u));
    WriteWordLe(rom, 0x20u, 0x08000041u);
    WriteWordLe(rom, 0x24u, 0x08000048u);

    WriteLe16(rom, 0x40u, EncodeThumbMovImm(0, 1));
    WriteLe16(rom, 0x42u, EncodeThumbBlSuffix(0x002u)); // target = LR + 4 = 0x4C
    WriteLe16(rom, 0x44u, EncodeThumbBRelative(-2));
    WriteLe16(rom, 0x4Cu, EncodeThumbAddImm(0, 2));
    WriteLe16(rom, 0x4Eu, EncodeThumbBxReg(14));
    WriteFile(gba_rom, rom);

    emugbds::ingba::Core core;
    std::string error;
    t.Expect(core.Initialize(error), "ingba thumb BL suffix core initializes");
    error.clear();
    t.Expect(core.LoadRom(gba_rom, error), "ingba thumb BL suffix core loads ROM");
    error.clear();
    t.Expect(core.RunFrame(error), "ingba thumb BL suffix core runs frame");
    t.Expect(core.cpu().r[0] == 3u, "ingba thumb BL suffix branches relative to LR");
    t.Expect(core.cpu().r[14] == 0x08000045u, "ingba thumb BL suffix sets LR to the Thumb return address");
    t.Expect(core.unsupported_arm_stats().thumb == 0u, "ingba thumb BL suffix alone is supported");
}

void TestIngbaThumbRegisterShiftByZero(TestContext& t) {
    const auto dir = MakeTempRoot() / "ingba-thumb-shift-zero";
    std::filesystem::create_directories(dir);
    const auto gba_rom = dir / "thumb_shift_zero.gba";

    std::vector<uint8_t> rom = BuildSyntheticGbaRom();
    WriteWordLe(rom, 0x00u, EncodeLdrLiteralAt(0u, 0x00u, 0x20u));
    WriteWordLe(rom, 0x04u, EncodeArmBx(0u));
    WriteWordLe(rom, 0x20u, 0x08000041u);

    WriteLe16(rom, 0x40u, EncodeThumbMovImm(0, 0x80));
    WriteLe16(rom, 0x42u, EncodeThumbMovImm(1, 0));
    WriteLe16(rom, 0x44u, EncodeThumbMovImm(2, 0x40));
    WriteLe16(rom, 0x46u, 0x40C8u); // LSR r0, r1
    WriteLe16(rom, 0x48u, 0x410Au); // ASR r2, r1
    WriteLe16(rom, 0x4Au, EncodeThumbBRelative(-2));
    WriteFile(gba_rom, rom);

    emugbds::ingba::Core core;
    std::string error;
    t.Expect(core.Initialize(error), "ingba thumb shift-by-zero core initializes");
    error.clear();
    t.Expect(core.LoadRom(gba_rom, error), "ingba thumb shift-by-zero core loads ROM");
    error.clear();
    t.Expect(core.RunFrame(error), "ingba thumb shift-by-zero core runs frame");
    t.Expect(core.cpu().r[0] == 0x80u, "ingba Thumb LSR by a zero register leaves the value unchanged");
    t.Expect(core.cpu().r[2] == 0x40u, "ingba Thumb ASR by a zero register leaves the value unchanged");
}

void TestIngbaLoadRotationAndLdmBase(TestContext& t) {
    const auto dir = MakeTempRoot() / "ingba-load-rotation";
    std::filesystem::create_directories(dir);
    const auto gba_rom = dir / "load_rotation.gba";

    constexpr uint32_t kLiteralBase = 0x40u;
    std::vector<uint8_t> rom = BuildSyntheticGbaRom();
    auto write_ldr = [&](uint32_t address, uint32_t rd, uint32_t literal_address) {
        WriteWordLe(rom, address, EncodeLdrLiteralAt(rd, address, literal_address));
    };

    write_ldr(0x00u, 1u, kLiteralBase + 0x00u);
    write_ldr(0x04u, 2u, kLiteralBase + 0x04u);
    WriteWordLe(rom, 0x08u, EncodeStrReg(2u, 1u, 0u));
    write_ldr(0x0Cu, 2u, kLiteralBase + 0x08u);
    WriteWordLe(rom, 0x10u, EncodeStrReg(2u, 1u, 4u));
    WriteWordLe(rom, 0x14u, EncodeLdrReg(3u, 1u, 1u));            // Misaligned LDR.
    write_ldr(0x18u, 5u, kLiteralBase + 0x00u);
    WriteWordLe(rom, 0x1Cu, EncodeLdmiaWriteback(1u, 0x0003u));   // LDMIA r1!, {r0, r1}
    write_ldr(0x20u, 7u, kLiteralBase + 0x0Cu);
    WriteWordLe(rom, 0x24u, EncodeArmBx(7u));

    WriteWordLe(rom, kLiteralBase + 0x00u, 0x03000000u);
    WriteWordLe(rom, kLiteralBase + 0x04u, 0x11223344u);
    WriteWordLe(rom, kLiteralBase + 0x08u, 0x0BADF00Du);
    WriteWordLe(rom, kLiteralBase + 0x0Cu, 0x08000081u);

    WriteLe16(rom, 0x80u, 0xCD60u); // Thumb LDMIA r5!, {r5, r6}
    WriteLe16(rom, 0x82u, EncodeThumbBRelative(-2));
    WriteFile(gba_rom, rom);

    emugbds::ingba::Core core;
    std::string error;
    t.Expect(core.Initialize(error), "ingba load rotation core initializes");
    error.clear();
    t.Expect(core.LoadRom(gba_rom, error), "ingba load rotation core loads ROM");
    error.clear();
    t.Expect(core.RunFrame(error), "ingba load rotation core runs frame");
    t.Expect(core.cpu().r[3] == 0x44112233u, "ingba misaligned LDR rotates the loaded word");
    t.Expect(core.cpu().r[0] == 0x11223344u, "ingba LDM loads the first register");
    t.Expect(core.cpu().r[1] == 0x0BADF00Du, "ingba LDM keeps a loaded base instead of writeback");
    t.Expect(core.cpu().r[5] == 0x11223344u, "ingba Thumb LDMIA keeps a loaded base instead of writeback");
    t.Expect(core.cpu().r[6] == 0x0BADF00Du, "ingba Thumb LDMIA loads the following register");
}

// How long `code` takes from the end of a store to timer 0 to a load of it, at `address`, with this WAITCNT and display mode.
uint32_t CodeCycles(TestContext& t, uint32_t address, uint16_t waitcnt, const std::vector<uint32_t>& code, uint16_t dispcnt = 0x0080u) {
    std::vector<uint8_t> rom = BuildSyntheticGbaRom();
    rom.resize(0x2000u, 0u);
    const std::pair<uint32_t, uint32_t> setup[] = {
        {8u, 0x04000100u}, {9u, 0x00800000u}, {11u, 0x04000204u}, {6u, waitcnt}, {10u, 0x04000000u}, {7u, dispcnt}, {1u, 0x06000000u}, {3u, address},
        {0u, 0x08001000u}, {5u, address}, {2u, 0x200u}};
    uint32_t pc = 0u;
    for (const auto& [rd, value] : setup) {
        WriteWordLe(rom, 0x100u + rd * 4u, value);
        WriteWordLe(rom, pc, EncodeLdrLiteralAt(rd, pc, 0x100u + rd * 4u));
        pc += 4u;
    }
    for (const uint32_t instruction : {0xE490C004u, 0xE485C004u, 0xE2522004u, 0x1AFFFFFBu, // copy the code to its place
             EncodeStrhImm(6u, 11u, 0u), EncodeStrhImm(7u, 10u, 0u), EncodeArmBx(3u)}) {
        WriteWordLe(rom, pc, instruction);
        pc += 4u;
    }
    std::vector<uint32_t> body{EncodeStrReg(9u, 8u, 0u)};
    body.insert(body.end(), code.begin(), code.end());
    body.push_back(EncodeLdrhImm(4u, 8u, 0u));
    body.push_back(EncodeBranchRelativeWords(-2));

    for (size_t i = 0; i < body.size(); ++i) {
        WriteWordLe(rom, 0x1000u + static_cast<uint32_t>(i) * 4u, body[i]);
    }
    return RunGbaProgram(t, "code-timing", rom)->cpu().r[4];
}

// The numbers are what the same snippets give in mGBA. Only its LDR PC differs in ROM (28 and 52): there it is GBATEK's 2S+2N+1I,
// which without prefetch adds up to 8+6+1 (STR), 8+1+1 (LDR), 8+6 (refill), 6, 6 and 1, less the 2 that every row here lacks.
void TestIngbaCodeTiming(TestContext& t) {
    constexpr uint32_t nop = 0xE1A00000u;
    constexpr uint32_t b_next = 0xEAFFFFFFu;
    constexpr uint32_t bl_next = 0xEBFFFFFFu;
    constexpr uint32_t sub_pc = 0xE24FF004u; // to the next instruction
    const struct {
        const char* name;
        std::vector<uint32_t> code;
        std::array<uint32_t, 4u> cycles; // ROM 3/1 with prefetch, ROM 4/2 without, IWRAM, EWRAM
    } snippets[] = {
        {"8 nop", std::vector<uint32_t>(8u, nop), {34u, 55u, 8u, 53u}},
        {"b", {b_next}, {16u, 27u, 3u, 23u}},
        {"4 b", std::vector<uint32_t>(4u, b_next), {58u, 87u, 12u, 77u}},
        {"8 b", std::vector<uint32_t>(8u, b_next), {114u, 167u, 24u, 149u}},
        {"4 bl", std::vector<uint32_t>(4u, bl_next), {58u, 87u, 12u, 77u}},
        {"4 sub pc", std::vector<uint32_t>(4u, sub_pc), {58u, 87u, 12u, 77u}},
        {"mov pc", {0xE1A0C00Fu, nop, 0xE28FC000u, 0xE1A0F00Cu, nop}, {32u, 51u, 7u, 47u}},
        {"ldr pc", {0xE28FC004u, 0xE52DC004u, 0xE49DF004u, nop}, {30u, 50u, 9u, 44u}},
        {"a loop of 20", {0xE3A00014u, 0xE2500001u, 0x1AFFFFFDu}, {356u, 519u, 79u, 479u}},
        {"4 bne not taken", {0xE3A00001u, 0xE3500000u, 0x0A000004u, 0x0A000004u, 0x0A000004u, 0x0A000004u}, {26u, 43u, 6u, 41u}},
        {"b over one", {0xEA000000u, nop}, {16u, 27u, 3u, 23u}},
        {"nop and b", {nop, b_next, nop, b_next}, {38u, 59u, 8u, 53u}},
    };
    const std::pair<uint32_t, uint16_t> places[] = {
        {0x08001000u, uint16_t{0x4317u}}, {0x08001000u, uint16_t{0u}}, {0x03001000u, uint16_t{0x4317u}}, {0x02001000u, uint16_t{0x4317u}}};
    for (const auto& snippet : snippets) {
        for (size_t i = 0; i < snippet.cycles.size(); ++i) {
            const uint32_t cycles = CodeCycles(t, places[i].first, places[i].second, snippet.code);
            t.Expect(cycles == snippet.cycles[i], std::string("ingba ") + snippet.name + " at place " + std::to_string(i) + " takes " +
                std::to_string(snippet.cycles[i]) + " cycles, not " + std::to_string(cycles));
        }
    }

    // While the picture is drawn, a mode 3 background leaves the CPU few of VRAM's cycles.
    const std::vector<uint32_t> stores(64u, EncodeStrhImm(0u, 1u, 0u));
    const uint32_t blank = CodeCycles(t, 0x03001000u, 0x4317u, stores);
    const uint32_t drawing = CodeCycles(t, 0x03001000u, 0x4317u, stores, 0x0403u);
    t.Expect(blank == 64u * 2u, "ingba VRAM stores do not wait in forced blank: " + std::to_string(blank));
    t.Expect(drawing > blank, "ingba VRAM stores wait for the picture: " + std::to_string(drawing));
}

// The CPU sees a request 3 cycles after its flag, and also one that was withdrawn meanwhile.
void TestIngbaInterruptDelay(TestContext& t) {
    emugbds::ingba::MemoryBus bus;
    bus.Write16(0x04000200u, 0x0008u);
    bus.Write16(0x04000208u, 1u);
    bus.Elapse(16u);
    bus.SetInterruptRequest(0x0008u);
    bus.Elapse(2u);
    t.Expect(!bus.interrupt_line(), "ingba an interrupt takes 3 cycles to reach the CPU");
    bus.Elapse(1u);
    t.Expect(bus.interrupt_line(), "ingba an interrupt reaches the CPU after 3 cycles");
    bus.Write16(0x04000202u, 0x0008u);
    bus.Elapse(4u); // the write takes one of them
    t.Expect(!bus.interrupt_line(), "ingba acknowledging takes it back");

    bus.SetInterruptRequest(0x0008u);
    bus.Elapse(1u);
    bus.Write16(0x04000202u, 0x0008u);
    bus.Elapse(2u);
    t.Expect(bus.interrupt_line(), "ingba a request withdrawn after 1 cycle still arrives");
    bus.Elapse(2u);
    t.Expect(!bus.interrupt_line(), "ingba and is gone 2 cycles later");
}

// A cartridge gets one address per transfer and counts on by itself (nba-emu hw-test dma/burst-into-tears).
void TestIngbaCartridgeDma(TestContext& t) {
    std::vector<uint8_t> rom = BuildSyntheticGbaRom();
    rom.resize(0x2000u, 0u);
    WriteWordLe(rom, 0x1000u, 0x22221111u);
    WriteWordLe(rom, 0x1004u, 0x44443333u);
    const auto path = MakeTempRoot() / "ingba-programs" / "cartridge-dma.gba";
    WriteFile(path, rom);
    emugbds::ingba::MemoryBus bus;
    std::string error;
    t.Expect(bus.LoadRom(path, error), "ingba cartridge DMA ROM loads");
    bus.Write16(0x04000204u, 0u);
    bus.Write32(0x040000D4u, 0x08001000u);
    bus.Write32(0x040000D8u, 0x02000000u);
    bus.Write16(0x040000DCu, 4u);
    bus.Write16(0x040000DEu, 0x8100u); // from a fixed address, as far as the DMA circuit knows
    bus.Elapse(3u);
    const uint64_t before = bus.now();
    bus.RunDma();
    t.Expect(bus.Read32(0x02000000u) == 0x22221111u && bus.Read32(0x02000004u) == 0x44443333u, "ingba a cartridge DMA reads on");
    // 1 N (5) + 3 S (3), 4 EWRAM halfwords (3), and 2 to give the bus back
    const uint64_t cycles = bus.now() - before;
    t.Expect(cycles == 5u + 3u * 3u + 4u * 3u + 2u, "ingba a cartridge DMA takes its accesses' time: " + std::to_string(cycles));
}

} // namespace

std::vector<NamedTest> GbaCpuTests() {
    return {
        {"ingba_cpu_fiq_banking", &TestIngbaCpuFiqBanking},
        {"ingba_fiq_user_bank_transfers", &TestIngbaFiqUserBankTransfers},
        {"ingba_irq_returns_to_thumb", &TestIngbaIrqReturnsToThumb},
        {"ingba_multiply_instruction", &TestIngbaMultiplyInstruction},
        {"ingba_multiply_carry", &TestIngbaMultiplyCarry},
        {"ingba_block_transfer_instruction", &TestIngbaBlockTransferInstruction},
        {"ingba_arm_halfword_transfer", &TestIngbaArmHalfwordTransfer},
        {"ingba_swi_cpuset_instruction", &TestIngbaSwiCpuSetInstruction},
        {"ingba_unsupported_swi_class_counter", &TestIngbaUnsupportedSwiClassCounter},
        {"ingba_swi_lz77_uncomp_wram", &TestIngbaSwiLz77UnCompWram},
        {"ingba_swi_rl_uncomp_wram", &TestIngbaSwiRlUnCompWram},
        {"ingba_swi_results", &TestIngbaSwiResults},
        {"ingba_sound_driver", &TestIngbaSoundDriver},
        {"ingba_swi_soft_reset", &TestIngbaSwiSoftReset},
        {"ingba_swi_bgaffineset", &TestIngbaSwiBgAffineSet},
        {"ingba_thumb_alu_and_branch", &TestIngbaThumbAluAndBranch},
        {"ingba_thumb_load_store", &TestIngbaThumbLoadStore},
        {"ingba_thumb_bl_interworking", &TestIngbaThumbBlInterworking},
        {"ingba_thumb_bl_suffix_uses_lr", &TestIngbaThumbBlSuffixUsesLr},
        {"ingba_load_rotation_and_ldm_base", &TestIngbaLoadRotationAndLdmBase},
        {"ingba_thumb_register_shift_by_zero", &TestIngbaThumbRegisterShiftByZero},
        {"ingba_code_timing", &TestIngbaCodeTiming},
        {"ingba_interrupt_delay", &TestIngbaInterruptDelay},
        {"ingba_cartridge_dma", &TestIngbaCartridgeDma},
    };
}

} // namespace emugbds::tests
