#pragma once

// What the unit tests share: the check counter, synthetic ROMs, and small instruction encoders.
// Each *Tests.cpp lists its own tests at the end; TestMain.cpp runs the lists.

#include "emugbds/arm/ArmCpu.h"
#include "emugbds/core/StateStream.h"
#include "emugbds/core/Types.h"
#include "emugbds/cores/InHouseDsCoreAdapter.h"
#include "emugbds/cores/InHouseGbaCoreAdapter.h"
#include "emugbds/frontend/InputScript.h"
#include "emugbds/frontend/SaveSlots.h"
#include "emugbds/frontend/Settings.h"
#include "emugbds/input/GbaKeys.h"
#include "emugbds/core/SaveFile.h"
#include "emugbds/inds/Backup.h"
#include "emugbds/inds/Core.h"
#include "emugbds/inds/DefaultFirmware.h"
#include "emugbds/inds/GameCard.h"
#include "emugbds/inds/Gpu3d.h"
#include "emugbds/inds/Key1.h"
#include "emugbds/inds/MemoryBus.h"
#include "emugbds/inds/Wifi.h"
#include "emugbds/ingba/Core.h"
#include "emugbds/ingba/MemoryBus.h"
#include "emugbds/runtime/RuntimeKernel.h"
#include "emugbds/runtime/Types.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace emugbds::tests {

constexpr uint32_t kGbaRomBase = 0x08000000u;
constexpr uint32_t kDsArm9BiosBase = 0xFFFF0000u;
constexpr uint32_t kDsMainRamBase = 0x02000000u;
constexpr uint32_t kDsSharedWramBase = 0x03000000u;
constexpr uint32_t kDsSlot2Base = 0x08000000u;
constexpr std::size_t kGbaBiosSize = 0x4000u;
constexpr std::size_t kGbaHeaderSize = 0xC0u;
constexpr std::size_t kNdsHeaderReadSize = 0x200u;

struct TestContext {
    int failures = 0;

    void Expect(bool condition, std::string_view message) {
        if (!condition) {
            ++failures;
            std::cerr << "  FAIL: " << message << "\n";
        }
    }
};

inline void WriteFile(const std::filesystem::path& path, const std::vector<uint8_t>& bytes) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

inline void WriteLe32(std::vector<uint8_t>& bytes, std::size_t offset, uint32_t value) {
    bytes[offset + 0] = static_cast<uint8_t>(value & 0xFFu);
    bytes[offset + 1] = static_cast<uint8_t>((value >> 8) & 0xFFu);
    bytes[offset + 2] = static_cast<uint8_t>((value >> 16) & 0xFFu);
    bytes[offset + 3] = static_cast<uint8_t>((value >> 24) & 0xFFu);
}

inline void WriteLe16(std::vector<uint8_t>& bytes, std::size_t offset, uint16_t value) {
    bytes[offset + 0] = static_cast<uint8_t>(value & 0xFFu);
    bytes[offset + 1] = static_cast<uint8_t>((value >> 8) & 0xFFu);
}

inline uint8_t ComputeGbaComplement(const std::vector<uint8_t>& rom) {
    unsigned sum = 0;
    for (std::size_t i = 0xA0; i <= 0xBC; ++i) {
        sum = (sum + rom[i]) & 0xFFu;
    }
    return static_cast<uint8_t>((0xE7u - sum) & 0xFFu);
}

inline std::vector<uint8_t> BuildSyntheticGbaRom() {
    std::vector<uint8_t> rom(0x10000u, 0);
    for (std::size_t i = 0; i + 3 < rom.size(); i += 4) {
        rom[i + 0] = 0x00;
        rom[i + 1] = 0x00;
        rom[i + 2] = 0xA0;
        rom[i + 3] = 0xE1;
    }

    const std::string title = "TESTGBADEMO ";
    const std::string game_code = "EGBD";
    const std::string maker = "01";
    std::copy(title.begin(), title.end(), rom.begin() + 0xA0);
    std::copy(game_code.begin(), game_code.end(), rom.begin() + 0xAC);
    std::copy(maker.begin(), maker.end(), rom.begin() + 0xB0);
    rom[0xB2] = 0x96;
    rom[0xB3] = 0x00;
    rom[0xB4] = 0x00;
    rom[0xBC] = 0x00;
    rom[0xBD] = ComputeGbaComplement(rom);
    return rom;
}

inline std::vector<uint8_t> BuildSyntheticNdsRom() {
    std::vector<uint8_t> rom(0x400u, 0);

    const std::string title = "EMUGBDS NDS ";
    const std::string game_code = "NGBD";
    const std::string maker = "01";
    std::copy(title.begin(), title.end(), rom.begin() + 0x00);
    std::copy(game_code.begin(), game_code.end(), rom.begin() + 0x0C);
    std::copy(maker.begin(), maker.end(), rom.begin() + 0x10);

    rom[0x12] = 0x00;
    rom[0x13] = 0x00;
    rom[0x14] = 0x07;
    rom[0x1E] = 0x00;
    rom[0x1F] = 0x00;

    WriteLe32(rom, 0x20, 0x00000200u);
    WriteLe32(rom, 0x24, 0x02000000u);
    WriteLe32(rom, 0x28, 0x02000000u);
    WriteLe32(rom, 0x2C, 0x00000004u);

    WriteLe32(rom, 0x30, 0x00000204u);
    WriteLe32(rom, 0x34, 0x02380000u);
    WriteLe32(rom, 0x38, 0x02380000u);
    WriteLe32(rom, 0x3C, 0x00000004u);

    rom[0x200] = 0x00;
    rom[0x201] = 0x00;
    rom[0x202] = 0xA0;
    rom[0x203] = 0xE1;
    rom[0x204] = 0x00;
    rom[0x205] = 0x00;
    rom[0x206] = 0xA0;
    rom[0x207] = 0xE1;
    return rom;
}

inline std::vector<uint8_t> BuildSyntheticGbaBios() {
    std::vector<uint8_t> bios(kGbaBiosSize, 0);
    for (std::size_t i = 0; i < bios.size(); ++i) {
        bios[i] = static_cast<uint8_t>(i & 0xFFu);
    }
    return bios;
}

inline void WriteWordLe(std::vector<uint8_t>& bytes, std::size_t offset, uint32_t value) {
    WriteLe32(bytes, offset, value);
}

inline uint32_t EncodeMovImm(uint32_t rd, uint32_t imm8) {
    return 0xE3A00000u | ((rd & 0xFu) << 12u) | (imm8 & 0xFFu);
}

inline uint32_t EncodeMul(uint32_t rd, uint32_t rm, uint32_t rs, bool accumulate = false, uint32_t rn = 0, bool set_flags = false) {
    return 0xE0000090u |
        (accumulate ? (1u << 21) : 0u) |
        (set_flags ? (1u << 20) : 0u) |
        ((rd & 0xFu) << 16u) |
        ((rn & 0xFu) << 12u) |
        ((rs & 0xFu) << 8u) |
        (rm & 0xFu);
}

inline uint32_t EncodeLdrLiteral(uint32_t rd, uint32_t imm12) {
    return 0xE59F0000u | ((rd & 0xFu) << 12u) | (imm12 & 0xFFFu);
}

inline uint32_t EncodeLdrLiteralAt(uint32_t rd, uint32_t instruction_address, uint32_t literal_address) {
    return EncodeLdrLiteral(rd, literal_address - (instruction_address + 8u));
}

inline uint32_t EncodeMsrCpsrControl(uint32_t rm) {
    return 0xE121F000u | (rm & 0xFu);
}

inline uint32_t EncodeSubImmSetFlags(uint32_t rd, uint32_t rn, uint32_t imm12) {
    return 0xE2500000u |
        ((rn & 0xFu) << 16u) |
        ((rd & 0xFu) << 12u) |
        (imm12 & 0xFFFu);
}

inline uint32_t EncodeLdrReg(uint32_t rd, uint32_t rn, uint32_t imm12) {
    return 0xE5900000u | ((rn & 0xFu) << 16u) | ((rd & 0xFu) << 12u) | (imm12 & 0xFFFu);
}

inline uint32_t EncodeStrReg(uint32_t rd, uint32_t rn, uint32_t imm12) {
    return 0xE5800000u | ((rn & 0xFu) << 16u) | ((rd & 0xFu) << 12u) | (imm12 & 0xFFFu);
}

inline uint32_t EncodeAddImm(uint32_t rd, uint32_t rn, uint32_t imm8) {
    return 0xE2800000u | (rn << 16u) | (rd << 12u) | (imm8 & 0xFFu);
}

inline uint32_t EncodeSubImm(uint32_t rd, uint32_t rn, uint32_t imm12) {
    return 0xE2400000u | ((rn & 0xFu) << 16u) | ((rd & 0xFu) << 12u) | (imm12 & 0xFFFu);
}

inline uint32_t EncodeStrhImm(uint32_t rd, uint32_t rn, uint32_t offset) {
    return 0xE1C000B0u |
        ((rn & 0xFu) << 16u) |
        ((rd & 0xFu) << 12u) |
        (((offset >> 4u) & 0xFu) << 8u) |
        (offset & 0xFu);
}

inline uint32_t EncodeLdrhImm(uint32_t rd, uint32_t rn, uint32_t offset) {
    return 0xE1D000B0u |
        ((rn & 0xFu) << 16u) |
        ((rd & 0xFu) << 12u) |
        (((offset >> 4u) & 0xFu) << 8u) |
        (offset & 0xFu);
}

inline uint32_t EncodeLdrsbImm(uint32_t rd, uint32_t rn, uint32_t offset) {
    return 0xE1D000D0u |
        ((rn & 0xFu) << 16u) |
        ((rd & 0xFu) << 12u) |
        (((offset >> 4u) & 0xFu) << 8u) |
        (offset & 0xFu);
}

inline uint32_t EncodeLdrshImm(uint32_t rd, uint32_t rn, uint32_t offset) {
    return 0xE1D000F0u |
        ((rn & 0xFu) << 16u) |
        ((rd & 0xFu) << 12u) |
        (((offset >> 4u) & 0xFu) << 8u) |
        (offset & 0xFu);
}

inline uint32_t EncodeStmiaWriteback(uint32_t rn, uint32_t reg_list) {
    return 0xE8A00000u | ((rn & 0xFu) << 16u) | (reg_list & 0xFFFFu);
}

inline uint32_t EncodeLdmiaWriteback(uint32_t rn, uint32_t reg_list) {
    return 0xE8B00000u | ((rn & 0xFu) << 16u) | (reg_list & 0xFFFFu);
}

inline uint32_t EncodeStmiaNoWriteback(uint32_t rn, uint32_t reg_list) {
    return 0xE8800000u | ((rn & 0xFu) << 16u) | (reg_list & 0xFFFFu);
}

inline uint32_t EncodeStmiaUser(uint32_t rn, uint32_t reg_list) {
    return 0xE8C00000u | ((rn & 0xFu) << 16u) | (reg_list & 0xFFFFu);
}

inline uint32_t EncodeLdmiaNoWriteback(uint32_t rn, uint32_t reg_list) {
    return 0xE8900000u | ((rn & 0xFu) << 16u) | (reg_list & 0xFFFFu);
}

inline uint32_t EncodeLdmiaUser(uint32_t rn, uint32_t reg_list) {
    return 0xE8D00000u | ((rn & 0xFu) << 16u) | (reg_list & 0xFFFFu);
}

inline uint32_t EncodeSwi(uint8_t imm8) {
    return 0xEF000000u | (static_cast<uint32_t>(imm8) << 16u);
}

inline uint32_t EncodeBranchRelativeWords(int32_t relative_words) {
    return 0xEA000000u | (static_cast<uint32_t>(relative_words) & 0x00FFFFFFu);
}

inline uint32_t EncodeArmBx(uint32_t rn) {
    return 0xE12FFF10u | (rn & 0xFu);
}

inline uint16_t EncodeThumbMovImm(uint32_t rd, uint32_t imm8) {
    return static_cast<uint16_t>(0x2000u | ((rd & 0x7u) << 8u) | (imm8 & 0xFFu));
}

inline uint16_t EncodeThumbSwi(uint8_t imm8) {
    return static_cast<uint16_t>(0xDF00u | imm8);
}

inline uint16_t EncodeThumbAddReg(uint32_t rd, uint32_t rs, uint32_t rn) {
    return static_cast<uint16_t>(0x1800u | ((rn & 0x7u) << 6u) | ((rs & 0x7u) << 3u) | (rd & 0x7u));
}

inline uint16_t EncodeThumbSubImm(uint32_t rd, uint32_t imm8) {
    return static_cast<uint16_t>(0x3800u | ((rd & 0x7u) << 8u) | (imm8 & 0xFFu));
}

inline uint16_t EncodeThumbAddImm(uint32_t rd, uint32_t imm8) {
    return static_cast<uint16_t>(0x3000u | ((rd & 0x7u) << 8u) | (imm8 & 0xFFu));
}

inline uint16_t EncodeThumbCmpImm(uint32_t rd, uint32_t imm8) {
    return static_cast<uint16_t>(0x2800u | ((rd & 0x7u) << 8u) | (imm8 & 0xFFu));
}

inline uint16_t EncodeThumbLdrLiteral(uint32_t rd, uint32_t imm8) {
    return static_cast<uint16_t>(0x4800u | ((rd & 0x7u) << 8u) | (imm8 & 0xFFu));
}

inline uint16_t EncodeThumbStrbImm(uint32_t rd, uint32_t rn, uint32_t imm5) {
    return static_cast<uint16_t>(0x7000u | ((imm5 & 0x1Fu) << 6u) | ((rn & 0x7u) << 3u) | (rd & 0x7u));
}

inline uint16_t EncodeThumbLdrbImm(uint32_t rd, uint32_t rn, uint32_t imm5) {
    return static_cast<uint16_t>(0x7800u | ((imm5 & 0x1Fu) << 6u) | ((rn & 0x7u) << 3u) | (rd & 0x7u));
}

inline uint16_t EncodeThumbBRelative(int32_t relative_words) {
    return static_cast<uint16_t>(0xE000u | (static_cast<uint32_t>(relative_words) & 0x07FFu));
}

inline uint16_t EncodeThumbBxReg(uint32_t rs) {
    return static_cast<uint16_t>(0x4700u | ((rs & 0xFu) << 3u));
}

inline uint16_t EncodeThumbBlPrefix(uint32_t imm11) {
    return static_cast<uint16_t>(0xF000u | (imm11 & 0x07FFu));
}

inline uint16_t EncodeThumbBlSuffix(uint32_t imm11) {
    return static_cast<uint16_t>(0xF800u | (imm11 & 0x07FFu));
}

inline std::vector<uint8_t> BuildProgramGbaRom(const std::vector<uint32_t>& words) {
    std::vector<uint8_t> rom = BuildSyntheticGbaRom();
    for (std::size_t i = 0; i < words.size(); ++i) {
        WriteWordLe(rom, i * 4u, words[i]);
    }
    return rom;
}

inline std::vector<uint8_t> BuildBytes(std::size_t size, uint8_t seed) {
    std::vector<uint8_t> bytes(size, 0);
    for (std::size_t i = 0; i < size; ++i) {
        bytes[i] = static_cast<uint8_t>(seed + static_cast<uint8_t>(i & 0x3Fu));
    }
    return bytes;
}

inline std::filesystem::path MakeTempRoot() {
    static const auto id = std::chrono::steady_clock::now().time_since_epoch().count(); // suites run side by side
    const auto root = std::filesystem::temp_directory_path() / ("emugbds-tests-" + std::to_string(id));
    std::filesystem::create_directories(root);
    return root;
}

inline std::vector<uint8_t> BuildDualCpuNdsRom(const std::vector<uint32_t>& arm9, const std::vector<uint32_t>& arm7);

// Counts in R0, painting the count over a mode 3 screen and keeping its bits 12-19 in SRAM.
inline std::vector<uint8_t> BuildPaintingGbaRom() {
    std::vector<uint8_t> rom = BuildSyntheticGbaRom();
    const std::array<uint32_t, 14> program = {
        0xE3A01404u, // MOV  R1, #04000000h
        0xE3A02B01u, // MOV  R2, #400h
        0xE3822003u, // ORR  R2, R2, #3
        0xE1C120B0u, // STRH R2, [R1]        ; mode 3, BG2 on
        0xE3A03406u, // MOV  R3, #06000000h
        0xE3A0640Eu, // MOV  R6, #0E000000h
        0xE3A00000u, // MOV  R0, #0
        0xE2800001u, // ADD  R0, R0, #1      ; the loop
        0xE1A05880u, // MOV  R5, R0, LSL #17
        0xE08347A5u, // ADD  R4, R3, R5, LSR #15
        0xE5840000u, // STR  R0, [R4]
        0xE1A07620u, // MOV  R7, R0, LSR #12
        0xE5C67000u, // STRB R7, [R6]
        0xEAFFFFF8u, // B    the ADD
    };
    for (size_t i = 0; i < program.size(); ++i) {
        WriteLe32(rom, i * 4u, program[i]);
    }
    const std::string save_type = "SRAM_V113";
    std::copy(save_type.begin(), save_type.end(), rom.begin() + 0x400);
    return rom;
}

inline std::vector<uint8_t> BuildSyntheticGbRom(bool color = false, bool battery = false) {
    std::vector<uint8_t> rom(0x8000, 0);
    rom[0x100] = 0x18; rom[0x101] = 0xFE; // JR to itself, clear of the header
    const std::string title = "TESTGB";
    std::copy(title.begin(), title.end(), rom.begin() + 0x134);
    rom[0x143] = color ? 0x80 : 0;
    rom[0x147] = battery ? 0x10 : 0; // MBC3 with RAM, battery and RTC
    rom[0x149] = battery ? 2 : 0;
    uint8_t checksum = 0;
    for (size_t i = 0x134; i <= 0x14C; ++i) checksum = static_cast<uint8_t>(checksum - rom[i] - 1);
    rom[0x14D] = checksum;
    return rom;
}

inline void EmitFixtures(const std::filesystem::path& dir) {
    std::filesystem::create_directories(dir);
    WriteFile(dir / "test.gb", BuildSyntheticGbRom());
    WriteFile(dir / "test.gba", BuildSyntheticGbaRom());
    WriteFile(dir / "test.nds", BuildSyntheticNdsRom());
    WriteFile(dir / "ui.gba", BuildPaintingGbaRom());
    WriteFile(dir / "ui.nds", BuildDualCpuNdsRom({0xEAFFFFFEu}, {0xEAFFFFFEu})); // both CPUs: B to itself
    WriteFile(dir / "gba_bios.bin", BuildSyntheticGbaBios());
    WriteFile(dir / "nds7.bin", BuildBytes(0x100u, 0x70));
    WriteFile(dir / "nds9.bin", BuildBytes(0x1000u, 0x90));
    WriteFile(dir / "firmware.bin", BuildBytes(0x20000u, 0xF0));
}

// Runs `words` from 8000000h without a BIOS for some frames.
inline std::unique_ptr<emugbds::ingba::Core> RunGbaProgram(
    TestContext& t, const char* name, const std::vector<uint8_t>& rom, int frames = 1) {
    const auto path = MakeTempRoot() / "ingba-programs" / (std::string(name) + ".gba");
    WriteFile(path, rom);
    auto core = std::make_unique<emugbds::ingba::Core>();
    std::string error;
    t.Expect(core->Initialize(error) && core->LoadRom(path, error), std::string(name) + ": the ROM loads");
    for (int frame = 0; frame < frames; ++frame) {
        t.Expect(core->RunFrame(error), std::string(name) + ": the frame runs");
    }
    return core;
}

// Builds a direct-boot ROM: ARM9 code at ROM 400h -> 02000000h, ARM7 code at ROM 800h -> 02380000h.
inline std::vector<uint8_t> BuildDualCpuNdsRom(const std::vector<uint32_t>& arm9, const std::vector<uint32_t>& arm7) {
    std::vector<uint8_t> rom = BuildSyntheticNdsRom();
    rom.resize(0x1000u, 0u);
    WriteLe32(rom, 0x20, 0x00000400u);
    WriteLe32(rom, 0x2C, 0x00000200u);
    WriteLe32(rom, 0x30, 0x00000800u);
    WriteLe32(rom, 0x3C, 0x00000200u);
    for (size_t i = 0; i < arm9.size(); ++i) {
        WriteLe32(rom, 0x400u + i * 4u, arm9[i]);
    }
    for (size_t i = 0; i < arm7.size(); ++i) {
        WriteLe32(rom, 0x800u + i * 4u, arm7[i]);
    }
    return rom;
}

inline bool BootSyntheticDs(TestContext& t, emugbds::inds::Core& core, const std::filesystem::path& rom_path) {
    std::string error;
    const bool ok = core.Configure(std::nullopt, std::nullopt, std::nullopt, emugbds::core::DsBootMode::Direct, false, error) &&
        core.Initialize(error) && core.LoadPrimaryRom(rom_path, error);
    t.Expect(ok, "synthetic DS ROM direct-boots");
    return ok;
}

struct NamedTest {
    const char* name;
    void (*fn)(TestContext&);
};

std::vector<NamedTest> ArmTests();
std::vector<NamedTest> GbaCpuTests();
std::vector<NamedTest> GbCpuTests();
std::vector<NamedTest> GbTests();
std::vector<NamedTest> GbaTests();
std::vector<NamedTest> GbaVideoTests();
std::vector<NamedTest> DsTests();
std::vector<NamedTest> DsiTests();
std::vector<NamedTest> DsVideoTests();
std::vector<NamedTest> DsDevicesTests();
std::vector<NamedTest> RuntimeTests();
std::vector<NamedTest> FrontendTests();

} // namespace emugbds::tests
