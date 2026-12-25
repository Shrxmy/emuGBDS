#include "emugbds/arm/ArmCpu.h"
#include "emugbds/core/StateStream.h"
#include "emugbds/core/Types.h"
#include "emugbds/cores/InHouseDsCoreAdapter.h"
#include "emugbds/cores/InHouseGbaCoreAdapter.h"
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
#include <string>
#include <string_view>
#include <vector>

namespace {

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

void WriteFile(const std::filesystem::path& path, const std::vector<uint8_t>& bytes) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

void WriteLe32(std::vector<uint8_t>& bytes, std::size_t offset, uint32_t value) {
    bytes[offset + 0] = static_cast<uint8_t>(value & 0xFFu);
    bytes[offset + 1] = static_cast<uint8_t>((value >> 8) & 0xFFu);
    bytes[offset + 2] = static_cast<uint8_t>((value >> 16) & 0xFFu);
    bytes[offset + 3] = static_cast<uint8_t>((value >> 24) & 0xFFu);
}

void WriteLe16(std::vector<uint8_t>& bytes, std::size_t offset, uint16_t value) {
    bytes[offset + 0] = static_cast<uint8_t>(value & 0xFFu);
    bytes[offset + 1] = static_cast<uint8_t>((value >> 8) & 0xFFu);
}

uint8_t ComputeGbaComplement(const std::vector<uint8_t>& rom) {
    unsigned sum = 0;
    for (std::size_t i = 0xA0; i <= 0xBC; ++i) {
        sum = (sum + rom[i]) & 0xFFu;
    }
    return static_cast<uint8_t>((0xE7u - sum) & 0xFFu);
}

std::vector<uint8_t> BuildSyntheticGbaRom() {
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

std::vector<uint8_t> BuildSyntheticNdsRom() {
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

std::vector<uint8_t> BuildSyntheticGbaBios() {
    std::vector<uint8_t> bios(kGbaBiosSize, 0);
    for (std::size_t i = 0; i < bios.size(); ++i) {
        bios[i] = static_cast<uint8_t>(i & 0xFFu);
    }
    return bios;
}

void WriteWordLe(std::vector<uint8_t>& bytes, std::size_t offset, uint32_t value) {
    WriteLe32(bytes, offset, value);
}

uint32_t EncodeMovImm(uint32_t rd, uint32_t imm8) {
    return 0xE3A00000u | ((rd & 0xFu) << 12u) | (imm8 & 0xFFu);
}

uint32_t EncodeMul(uint32_t rd, uint32_t rm, uint32_t rs, bool accumulate = false, uint32_t rn = 0, bool set_flags = false) {
    return 0xE0000090u |
        (accumulate ? (1u << 21) : 0u) |
        (set_flags ? (1u << 20) : 0u) |
        ((rd & 0xFu) << 16u) |
        ((rn & 0xFu) << 12u) |
        ((rs & 0xFu) << 8u) |
        (rm & 0xFu);
}

uint32_t EncodeLdrLiteral(uint32_t rd, uint32_t imm12) {
    return 0xE59F0000u | ((rd & 0xFu) << 12u) | (imm12 & 0xFFFu);
}

uint32_t EncodeLdrLiteralAt(uint32_t rd, uint32_t instruction_address, uint32_t literal_address) {
    return EncodeLdrLiteral(rd, literal_address - (instruction_address + 8u));
}

uint32_t EncodeMsrCpsrControl(uint32_t rm) {
    return 0xE121F000u | (rm & 0xFu);
}

uint32_t EncodeSubImmSetFlags(uint32_t rd, uint32_t rn, uint32_t imm12) {
    return 0xE2500000u |
        ((rn & 0xFu) << 16u) |
        ((rd & 0xFu) << 12u) |
        (imm12 & 0xFFFu);
}

uint32_t EncodeLdrReg(uint32_t rd, uint32_t rn, uint32_t imm12) {
    return 0xE5900000u | ((rn & 0xFu) << 16u) | ((rd & 0xFu) << 12u) | (imm12 & 0xFFFu);
}

uint32_t EncodeStrReg(uint32_t rd, uint32_t rn, uint32_t imm12) {
    return 0xE5800000u | ((rn & 0xFu) << 16u) | ((rd & 0xFu) << 12u) | (imm12 & 0xFFFu);
}

uint32_t EncodeSubImm(uint32_t rd, uint32_t rn, uint32_t imm12) {
    return 0xE2400000u | ((rn & 0xFu) << 16u) | ((rd & 0xFu) << 12u) | (imm12 & 0xFFFu);
}

uint32_t EncodeStrhImm(uint32_t rd, uint32_t rn, uint32_t offset) {
    return 0xE1C000B0u |
        ((rn & 0xFu) << 16u) |
        ((rd & 0xFu) << 12u) |
        (((offset >> 4u) & 0xFu) << 8u) |
        (offset & 0xFu);
}

uint32_t EncodeLdrhImm(uint32_t rd, uint32_t rn, uint32_t offset) {
    return 0xE1D000B0u |
        ((rn & 0xFu) << 16u) |
        ((rd & 0xFu) << 12u) |
        (((offset >> 4u) & 0xFu) << 8u) |
        (offset & 0xFu);
}

uint32_t EncodeLdrsbImm(uint32_t rd, uint32_t rn, uint32_t offset) {
    return 0xE1D000D0u |
        ((rn & 0xFu) << 16u) |
        ((rd & 0xFu) << 12u) |
        (((offset >> 4u) & 0xFu) << 8u) |
        (offset & 0xFu);
}

uint32_t EncodeLdrshImm(uint32_t rd, uint32_t rn, uint32_t offset) {
    return 0xE1D000F0u |
        ((rn & 0xFu) << 16u) |
        ((rd & 0xFu) << 12u) |
        (((offset >> 4u) & 0xFu) << 8u) |
        (offset & 0xFu);
}

uint32_t EncodeStmiaWriteback(uint32_t rn, uint32_t reg_list) {
    return 0xE8A00000u | ((rn & 0xFu) << 16u) | (reg_list & 0xFFFFu);
}

uint32_t EncodeLdmiaWriteback(uint32_t rn, uint32_t reg_list) {
    return 0xE8B00000u | ((rn & 0xFu) << 16u) | (reg_list & 0xFFFFu);
}

uint32_t EncodeStmiaNoWriteback(uint32_t rn, uint32_t reg_list) {
    return 0xE8800000u | ((rn & 0xFu) << 16u) | (reg_list & 0xFFFFu);
}

uint32_t EncodeStmiaUser(uint32_t rn, uint32_t reg_list) {
    return 0xE8C00000u | ((rn & 0xFu) << 16u) | (reg_list & 0xFFFFu);
}

uint32_t EncodeLdmiaNoWriteback(uint32_t rn, uint32_t reg_list) {
    return 0xE8900000u | ((rn & 0xFu) << 16u) | (reg_list & 0xFFFFu);
}

uint32_t EncodeLdmiaUser(uint32_t rn, uint32_t reg_list) {
    return 0xE8D00000u | ((rn & 0xFu) << 16u) | (reg_list & 0xFFFFu);
}

uint32_t EncodeSwi(uint8_t imm8) {
    return 0xEF000000u | (static_cast<uint32_t>(imm8) << 16u);
}

uint32_t EncodeBranchRelativeWords(int32_t relative_words) {
    return 0xEA000000u | (static_cast<uint32_t>(relative_words) & 0x00FFFFFFu);
}

uint32_t EncodeArmBx(uint32_t rn) {
    return 0xE12FFF10u | (rn & 0xFu);
}

uint16_t EncodeThumbMovImm(uint32_t rd, uint32_t imm8) {
    return static_cast<uint16_t>(0x2000u | ((rd & 0x7u) << 8u) | (imm8 & 0xFFu));
}

uint16_t EncodeThumbSwi(uint8_t imm8) {
    return static_cast<uint16_t>(0xDF00u | imm8);
}

uint16_t EncodeThumbAddReg(uint32_t rd, uint32_t rs, uint32_t rn) {
    return static_cast<uint16_t>(0x1800u | ((rn & 0x7u) << 6u) | ((rs & 0x7u) << 3u) | (rd & 0x7u));
}

uint16_t EncodeThumbSubImm(uint32_t rd, uint32_t imm8) {
    return static_cast<uint16_t>(0x3800u | ((rd & 0x7u) << 8u) | (imm8 & 0xFFu));
}

uint16_t EncodeThumbAddImm(uint32_t rd, uint32_t imm8) {
    return static_cast<uint16_t>(0x3000u | ((rd & 0x7u) << 8u) | (imm8 & 0xFFu));
}

uint16_t EncodeThumbCmpImm(uint32_t rd, uint32_t imm8) {
    return static_cast<uint16_t>(0x2800u | ((rd & 0x7u) << 8u) | (imm8 & 0xFFu));
}

uint16_t EncodeThumbLdrLiteral(uint32_t rd, uint32_t imm8) {
    return static_cast<uint16_t>(0x4800u | ((rd & 0x7u) << 8u) | (imm8 & 0xFFu));
}

uint16_t EncodeThumbStrbImm(uint32_t rd, uint32_t rn, uint32_t imm5) {
    return static_cast<uint16_t>(0x7000u | ((imm5 & 0x1Fu) << 6u) | ((rn & 0x7u) << 3u) | (rd & 0x7u));
}

uint16_t EncodeThumbLdrbImm(uint32_t rd, uint32_t rn, uint32_t imm5) {
    return static_cast<uint16_t>(0x7800u | ((imm5 & 0x1Fu) << 6u) | ((rn & 0x7u) << 3u) | (rd & 0x7u));
}

uint16_t EncodeThumbBRelative(int32_t relative_words) {
    return static_cast<uint16_t>(0xE000u | (static_cast<uint32_t>(relative_words) & 0x07FFu));
}

uint16_t EncodeThumbBxReg(uint32_t rs) {
    return static_cast<uint16_t>(0x4700u | ((rs & 0xFu) << 3u));
}

uint16_t EncodeThumbBlPrefix(uint32_t imm11) {
    return static_cast<uint16_t>(0xF000u | (imm11 & 0x07FFu));
}

uint16_t EncodeThumbBlSuffix(uint32_t imm11) {
    return static_cast<uint16_t>(0xF800u | (imm11 & 0x07FFu));
}

std::vector<uint8_t> BuildProgramGbaRom(const std::vector<uint32_t>& words) {
    std::vector<uint8_t> rom = BuildSyntheticGbaRom();
    for (std::size_t i = 0; i < words.size(); ++i) {
        WriteWordLe(rom, i * 4u, words[i]);
    }
    return rom;
}

std::vector<uint8_t> BuildBytes(std::size_t size, uint8_t seed) {
    std::vector<uint8_t> bytes(size, 0);
    for (std::size_t i = 0; i < size; ++i) {
        bytes[i] = static_cast<uint8_t>(seed + static_cast<uint8_t>(i & 0x3Fu));
    }
    return bytes;
}

std::filesystem::path MakeTempRoot() {
    const auto root = std::filesystem::temp_directory_path() / "emugbds-tests";
    std::filesystem::create_directories(root);
    return root;
}

void EmitFixtures(const std::filesystem::path& dir) {
    std::filesystem::create_directories(dir);
    WriteFile(dir / "test.gba", BuildSyntheticGbaRom());
    WriteFile(dir / "test.nds", BuildSyntheticNdsRom());
    WriteFile(dir / "gba_bios.bin", BuildSyntheticGbaBios());
    WriteFile(dir / "nds7.bin", BuildBytes(0x100u, 0x70));
    WriteFile(dir / "nds9.bin", BuildBytes(0x1000u, 0x90));
    WriteFile(dir / "firmware.bin", BuildBytes(0x20000u, 0xF0));
}

void TestIngbaBackup(TestContext& t) {
    using emugbds::ingba::Backup;
    using emugbds::ingba::BackupType;
    const auto dir = MakeTempRoot() / "ingba-backup";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    std::string error;

    const std::vector<uint8_t> rom = BuildSyntheticGbaRom();
    const auto with_id = [&](const char* id, size_t offset = 0x400u) {
        std::vector<uint8_t> bytes = rom;
        std::memcpy(bytes.data() + offset, id, std::strlen(id));
        return bytes;
    };
    t.Expect(Backup::Detect(rom) == BackupType::None, "a ROM without an ID string has no save chip");
    t.Expect(Backup::Detect(with_id("SRAM_V113")) == BackupType::Sram &&
        Backup::Detect(with_id("SRAM_F_V102")) == BackupType::Sram &&
        Backup::Detect(with_id("EEPROM_V124")) == BackupType::Eeprom &&
        Backup::Detect(with_id("FLASH_V126")) == BackupType::Flash64K &&
        Backup::Detect(with_id("FLASH512_V131")) == BackupType::Flash64K &&
        Backup::Detect(with_id("FLASH1M_V103")) == BackupType::Flash128K,
        "GBATEK's backup ID strings select the save chip");
    t.Expect(Backup::Detect(with_id("SRAM_V113", 0x401u)) == BackupType::None, "ID strings must be word aligned");

    // SRAM through the bus: an 8-bit bus mirrored every 32 KiB, saved to <rom>.sav.
    WriteFile(dir / "sram.gba", with_id("SRAM_V113"));
    {
        emugbds::ingba::MemoryBus bus;
        t.Expect(bus.LoadRom(dir / "sram.gba", error), "an SRAM game loads");
        bus.Write8(0x0E000010u, 0x42u);
        t.Expect(bus.Read8(0x0E008010u) == 0x42u && bus.Read8(0x0FFF8010u) == 0x42u, "SRAM mirrors every 32 KiB up to FFFFFFFh");
        t.Expect(bus.Read16(0x0E000010u) == 0x4242u && bus.Read32(0x0E000010u) == 0x42424242u,
            "wider SRAM reads repeat the byte (8-bit bus)");
        bus.Write16(0x0E000020u, 0x1234u);
        t.Expect(bus.Read8(0x0E000020u) == 0x34u && bus.Read8(0x0E000021u) == 0xFFu, "a halfword store reaches SRAM as one byte");
        t.Expect(bus.backup().dirty() && bus.backup().Flush(error) && std::filesystem::file_size(dir / "sram.sav") == 0x8000u &&
            !std::filesystem::exists(dir / "sram.sav.tmp"), "SRAM is written to a 32 KiB save file");
    }
    {
        emugbds::ingba::MemoryBus bus;
        t.Expect(bus.LoadRom(dir / "sram.gba", error) && bus.Read8(0x0E000010u) == 0x42u && !bus.backup().dirty(),
            "the save file loads back with the ROM");
    }

    // FLASH 64K: Macronix ID 1CC2h and a single bank.
    const auto command = [](Backup& chip, uint8_t value) {
        chip.Write8(0x5555u, 0xAAu);
        chip.Write8(0x2AAAu, 0x55u);
        chip.Write8(0x5555u, value);
    };
    Backup flash;
    t.Expect(flash.Load(BackupType::Flash64K, dir / "flash64.sav", error), "a blank 64K FLASH starts");
    command(flash, 0x90u);
    t.Expect(flash.Read8(0u) == 0xC2u && flash.Read8(1u) == 0x1Cu, "64K FLASH identifies as Macronix 1CC2h");
    flash.Write8(0u, 0xF0u);
    command(flash, 0xA0u);
    flash.Write8(0x0123u, 0x5Au);
    command(flash, 0xB0u);
    flash.Write8(0u, 1u);
    t.Expect(flash.Read8(0x0123u) == 0x5Au, "64K FLASH ignores bank switching");
    t.Expect(flash.Flush(error) && std::filesystem::file_size(dir / "flash64.sav") == 0x10000u, "64K FLASH saves 64 KiB");
    Backup larger;
    t.Expect(larger.Load(BackupType::Flash128K, dir / "flash64.sav", error) && larger.Read8(0x0123u) == 0x5Au &&
        larger.data().size() == 0x20000u, "a 64 KiB save loads into the first bank of a 128K chip");
    Backup smaller;
    error.clear();
    t.Expect(!smaller.Load(BackupType::Sram, dir / "flash64.sav", error) && !error.empty(),
        "a save file larger than the chip is refused, not truncated");

    // EEPROM, driven by DMA3 bit streams the way games do it (one bit per halfword).
    WriteFile(dir / "eeprom.gba", with_id("EEPROM_V124"));
    emugbds::ingba::MemoryBus bus;
    error.clear();
    t.Expect(bus.LoadRom(dir / "eeprom.gba", error), "an EEPROM game loads");
    const auto dma3 = [&](uint32_t source, uint32_t destination, uint32_t count) {
        bus.Write32(0x040000D4u, source);
        bus.Write32(0x040000D8u, destination);
        bus.Write32(0x040000DCu, count | (0x8000u << 16u)); // enable, immediate, 16-bit, incrementing
    };
    const auto send = [&](const std::vector<uint8_t>& bits) {
        for (size_t i = 0u; i < bits.size(); ++i) {
            bus.Write16(0x02000000u + static_cast<uint32_t>(i) * 2u, bits[i]);
        }
        dma3(0x02000000u, 0x0D000000u, static_cast<uint32_t>(bits.size()));
    };
    const auto append = [](std::vector<uint8_t>& bits, uint64_t value, uint32_t count) {
        for (uint32_t i = count; i-- > 0u;) {
            bits.push_back(static_cast<uint8_t>((value >> i) & 1u));
        }
    };
    std::vector<uint8_t> write = {1u, 0u};
    append(write, 3u, 6u);                     // block 3 (6-bit address: a 512-byte chip)
    append(write, 0x0123456789ABCDEFull, 64u);
    write.push_back(0u);
    send(write);
    t.Expect(bus.Read16(0x0D000000u) == 1u, "the EEPROM reports ready after a write");
    std::vector<uint8_t> read = {1u, 1u};
    append(read, 3u, 6u);
    read.push_back(0u);
    send(read);
    dma3(0x0D000000u, 0x02001000u, 68u);
    uint64_t value = 0u;
    for (uint32_t i = 4u; i < 68u; ++i) {
        value = (value << 1u) | (bus.Read16(0x02001000u + i * 2u) & 1u);
    }
    t.Expect(value == 0x0123456789ABCDEFull, "the EEPROM reads back what was written, after 4 dummy bits");
    t.Expect(bus.backup().data().size() == 0x200u && bus.backup().Flush(error) &&
        std::filesystem::file_size(dir / "eeprom.sav") == 0x200u, "a 6-bit address means a 512-byte EEPROM save");
    t.Expect(bus.Read8(0x08000000u) == rom[0], "ROM below the EEPROM window still reads normally");

    // The same 512-byte save used with 14-bit addresses grows to 8K; block 3 keeps its place.
    write = {1u, 0u};
    append(write, 64u, 14u);
    append(write, 0xFEDCBA9876543210ull, 64u);
    write.push_back(0u);
    send(write);
    t.Expect(bus.backup().data().size() == 0x2000u && bus.backup().data()[3u * 8u] == 0x01u &&
        bus.backup().data()[64u * 8u] == 0xFEu, "a 14-bit EEPROM address grows a 512-byte save to 8K without aliasing");

    // A ROM whose save is refused leaves the running game's save chip in place.
    emugbds::ingba::MemoryBus keep;
    t.Expect(keep.LoadRom(dir / "sram.gba", error), "an SRAM game loads before a failing one");
    WriteFile(dir / "oversize.gba", with_id("SRAM_V113"));
    WriteFile(dir / "oversize.sav", std::vector<uint8_t>(0x10000u, 0u));
    error.clear();
    t.Expect(!keep.LoadRom(dir / "oversize.gba", error) && keep.backup().type() == BackupType::Sram &&
        keep.Read8(0x0E000010u) == 0x42u, "a refused save file does not replace the running game's save");
}

void TestIngbaCartRtc(TestContext& t) {
    const auto dir = MakeTempRoot() / "ingba-rtc";
    std::filesystem::create_directories(dir);
    std::vector<uint8_t> rom = BuildSyntheticGbaRom();
    rom[0xC4u] = 0x5Au;
    WriteFile(dir / "rtc.gba", rom);
    emugbds::ingba::MemoryBus bus;
    std::string error;
    t.Expect(bus.LoadRom(dir / "rtc.gba", error), "RTC test ROM loads");
    t.Expect(bus.Read8(0x080000C4u) == 0x5Au && bus.Read16(0x080000C4u) == (rom[0xC4u] | (rom[0xC5u] << 8u)),
        "the GPIO port is write-only until enabled, so ROM data shows through");

    constexpr uint32_t kData = 0x080000C4u;
    constexpr uint16_t kSck = 1u, kSio = 2u, kCs = 4u;
    bus.Write16(0x080000C8u, 1u); // registers readable
    bus.Write16(0x080000C6u, 7u); // SCK, SIO, CS driven by the GBA
    t.Expect(bus.Read16(0x080000C8u) == 1u && bus.Read16(0x080000C6u) == 7u, "GPIO direction and control read back");
    // One RTC transfer: CS goes high, the command goes out LSB first, then `count` bytes come back.
    const auto transfer = [&](uint8_t command, uint32_t count) {
        std::vector<uint8_t> bytes;
        bus.Write16(0x080000C6u, 7u);
        bus.Write16(kData, kSck);
        bus.Write16(kData, kCs | kSck);
        for (uint32_t i = 0u; i < 8u; ++i) {
            const uint16_t sio = ((command >> i) & 1u) != 0u ? kSio : 0u;
            bus.Write16(kData, kCs | sio);
            bus.Write16(kData, kCs | kSck | sio);
        }
        bus.Write16(0x080000C6u, 5u); // SIO becomes an input
        for (uint32_t n = 0u; n < count; ++n) {
            uint8_t byte = 0u;
            for (uint32_t i = 0u; i < 8u; ++i) {
                bus.Write16(kData, kCs);
                bus.Write16(kData, kCs | kSck);
                byte = static_cast<uint8_t>(byte | (((bus.Read16(kData) & kSio) != 0u ? 1u : 0u) << i));
            }
            bytes.push_back(byte);
        }
        bus.Write16(0x080000C6u, 7u);
        bus.Write16(kData, kSck); // CS low ends the command
        return bytes;
    };
    const auto bcd_ok = [](uint8_t value, int max) {
        return (value & 0x0Fu) <= 9u && (value >> 4u) <= 9u && ((value >> 4u) * 10 + (value & 0x0Fu)) <= max;
    };
    t.Expect(transfer(0xC6u, 1u) == std::vector<uint8_t>{0x40u}, "control reads 24-hour mode with no power-off flag");
    // 65h sent MSB first, as GBA games do, is the date/time read command.
    std::vector<uint8_t> date = transfer(0xA6u, 7u);
    const std::time_t now = std::time(nullptr);
    const std::tm local = *std::localtime(&now);
    t.Expect(date.size() == 7u && date[0] == (((local.tm_year % 100) / 10) << 4 | (local.tm_year % 10)) &&
        bcd_ok(date[1], 12) && date[1] != 0u && bcd_ok(date[2], 31) && date[3] <= 6u &&
        bcd_ok(date[4] & 0x3Fu, 23) && bcd_ok(date[5], 59) && bcd_ok(date[6], 59),
        "date and time come back as BCD from the host clock");
    t.Expect(((date[4] & 0x80u) != 0u) == (local.tm_hour >= 12), "the GBA RTC puts the PM flag in hour bit 7");
    transfer(0x06u, 0u); // force reset
    t.Expect(transfer(0xC6u, 1u) == std::vector<uint8_t>{0x00u}, "force reset clears the control register");
    std::vector<uint8_t> time = transfer(0xE6u, 3u);
    t.Expect(time.size() == 3u && bcd_ok(time[0] & 0x3Fu, 11), "12-hour mode reports hours 00-11");
    t.Expect(transfer(0x96u, 1u) == std::vector<uint8_t>{0xFFu}, "the alarm register reads FFh");
}

void TestIngbaMemoryBus(TestContext& t) {
    const auto dir = MakeTempRoot() / "ingba-memory-bus";
    std::filesystem::create_directories(dir);

    const auto invalid_bios = dir / "invalid_gba_bios.bin";
    WriteFile(invalid_bios, {0x01});

    emugbds::ingba::MemoryBus bus;
    std::string error;
    t.Expect(!bus.LoadBios(invalid_bios, error), "ingba bus rejects non-16KiB BIOS");

    const auto gba_bios = dir / "gba_bios.bin";
    const auto bios_bytes = BuildSyntheticGbaBios();
    WriteFile(gba_bios, bios_bytes);
    error.clear();
    t.Expect(bus.LoadBios(gba_bios, error), "ingba bus loads 16KiB BIOS");
    t.Expect(bus.HasBios(), "ingba bus reports BIOS loaded");
    t.Expect(bus.Read8(0x00000010u) == bios_bytes[0x10], "ingba BIOS read returns expected value");

    bus.Write8(0x02000020u, 0xAA);
    t.Expect(bus.Read8(0x02000020u) == 0xAA, "ingba EWRAM read/write works");
    bus.Write8(0x03000008u, 0x55);
    t.Expect(bus.Read8(0x03000008u) == 0x55, "ingba IWRAM read/write works");
    t.Expect(bus.Read8(0x03FFFFF8u) == 0x00u, "ingba IWRAM mirror initially matches base storage");
    bus.Write32(0x03007FFCu, 0x08000101u);
    t.Expect(bus.Read32(0x03FFFFFCu) == 0x08000101u, "ingba IWRAM callback mirror reads the base callback slot");
    bus.Write8(0x03FFFFF8u, 0xA5u);
    t.Expect(bus.Read8(0x03007FF8u) == 0xA5u, "ingba IWRAM mirror writes the base BIOS flag slot");

    const auto gba_rom = dir / "test.gba";
    auto rom_bytes = BuildSyntheticGbaRom();
    std::memcpy(rom_bytes.data() + 0x200u, "FLASH1M_V103", 12u); // ask for the 128K FLASH chip
    WriteFile(gba_rom, rom_bytes);
    std::filesystem::remove(dir / "test.sav");
    error.clear();
    t.Expect(bus.LoadRom(gba_rom, error), "ingba bus loads ROM");
    t.Expect(bus.Read8(kGbaRomBase) == rom_bytes[0], "ingba ROM read at base works");
    // Past the end of the ROM the bus keeps the halfword address (whole 16 KiB pages and partial ones alike).
    for (const size_t size : {size_t{0x4000u}, size_t{0x4000u + 0x234u}}) {
        const auto open_rom = dir / "open-bus.gba";
        auto open_bytes = rom_bytes;
        open_bytes.resize(size);
        open_bytes[0xACu] = 'A';
        open_bytes[size - 1u] = 0x7Eu;
        WriteFile(open_rom, open_bytes);
        emugbds::ingba::MemoryBus open_bus;
        t.Expect(open_bus.LoadRom(open_rom, error), "ingba bus loads the open bus ROM");
        const uint32_t end = kGbaRomBase + static_cast<uint32_t>(size);
        t.Expect(open_bus.Read8(end - 1u) == 0x7Eu, "ingba last ROM byte reads back");
        for (const uint32_t address : {end, end + 0x4000u, 0x09FFFFFCu, 0x0A000000u + static_cast<uint32_t>(size)}) {
            const uint32_t low = (address >> 1u) & 0xFFFFu;
            t.Expect(open_bus.Read32(address) == (low | ((low + 1u) << 16u)), "ingba 32-bit read past the ROM returns the address");
            t.Expect(open_bus.Read16(address + 2u) == low + 1u, "ingba 16-bit read past the ROM returns the address");
            t.Expect(open_bus.Read8(address + 1u) == low >> 8u, "ingba 8-bit read past the ROM returns the address");
        }
        open_bytes[0xACu] = 'F';
        WriteFile(open_rom, open_bytes);
        emugbds::ingba::MemoryBus nes_bus;
        t.Expect(nes_bus.LoadRom(open_rom, error), "ingba bus loads the Classic NES ROM");
        t.Expect(nes_bus.Read8(end + 0xACu) == 'F' && nes_bus.Read8(end + static_cast<uint32_t>(size) - 1u) == 0x7Eu,
            "ingba Classic NES carts mirror their ROM");
    }

    t.Expect(bus.Read8(0x0E000000u) == 0xFFu, "ingba save window starts erased and does not alias ROM");
    bus.Write8(0x0E005555u, 0xAAu);
    bus.Write8(0x0E002AAAu, 0x55u);
    bus.Write8(0x0E005555u, 0x90u);
    t.Expect(bus.Read8(0x0E000000u) == 0xC2u, "ingba flash exposes manufacturer ID mode");
    t.Expect(bus.Read8(0x0E000001u) == 0x09u, "ingba flash exposes device ID mode");
    bus.Write8(0x0E000000u, 0xF0u);
    bus.Write8(0x0E005555u, 0xAAu);
    bus.Write8(0x0E002AAAu, 0x55u);
    bus.Write8(0x0E005555u, 0xA0u);
    bus.Write8(0x0E000123u, 0x5Au);
    t.Expect(bus.Read8(0x0E000123u) == 0x5Au, "ingba flash programs a byte");
    bus.Write8(0x0E005555u, 0xAAu);
    bus.Write8(0x0E002AAAu, 0x55u);
    bus.Write8(0x0E005555u, 0xB0u);
    bus.Write8(0x0E000000u, 0x01u);
    bus.Write8(0x0E005555u, 0xAAu);
    bus.Write8(0x0E002AAAu, 0x55u);
    bus.Write8(0x0E005555u, 0xA0u);
    bus.Write8(0x0E000123u, 0xA5u);
    t.Expect(bus.Read8(0x0E000123u) == 0xA5u, "ingba flash bank switch selects the second bank");
    bus.Write8(0x0E005555u, 0xAAu);
    bus.Write8(0x0E002AAAu, 0x55u);
    bus.Write8(0x0E005555u, 0xB0u);
    bus.Write8(0x0E000000u, 0x00u);
    t.Expect(bus.Read8(0x0E000123u) == 0x5Au, "ingba flash bank switch restores the first bank");
    bus.Write8(0x0E005555u, 0xAAu);
    bus.Write8(0x0E002AAAu, 0x55u);
    bus.Write8(0x0E005555u, 0x80u);
    bus.Write8(0x0E005555u, 0xAAu);
    bus.Write8(0x0E002AAAu, 0x55u);
    bus.Write8(0x0E000123u, 0x30u);
    t.Expect(bus.Read8(0x0E000123u) == 0xFFu, "ingba flash sector erase restores erased bytes");

    bus.Write16(0x04000000u, 0x0403u);
    t.Expect(bus.Read16(0x04000000u) == 0x0403u, "ingba IO register write/read works");
    bus.SetLcdStatus(0u, true, true, false);
    bus.Write16(0x04000004u, 0x0028u);
    t.Expect(bus.Read16(0x04000004u) == 0x002Bu, "ingba DISPSTAT write keeps read-only LCD status bits");
    bus.Write16(0x04000100u, 0xFFFEu);
    bus.Write16(0x04000102u, 0x00C0u);
    bus.AdvanceTimers(1u);
    t.Expect(bus.Read16(0x04000100u) == 0xFFFFu, "ingba timer advances at its configured rate");
    bus.AdvanceTimers(1u);
    t.Expect(bus.Read16(0x04000100u) == 0xFFFEu, "ingba timer reloads after overflow");
    t.Expect((bus.Read16(0x04000202u) & 0x0008u) != 0u, "ingba timer overflow requests its IRQ");
    emugbds::ingba::MemoryBus timer_bus;
    t.Expect(timer_bus.CyclesUntilTimerOverflow() == 0xFFFFFFFFu, "ingba stopped timers never overflow");
    timer_bus.Write16(0x04000100u, 0xFFF0u);
    timer_bus.Write16(0x04000102u, 0x0081u); // Enabled, prescaler 64.
    t.Expect(timer_bus.CyclesUntilTimerOverflow() == 1024u, "ingba timer overflow bound covers the prescaler");
    timer_bus.AdvanceTimers(24u);
    t.Expect(timer_bus.CyclesUntilTimerOverflow() == 1000u, "ingba timer overflow bound includes prescaler phase");
    bus.Write8(0x04000301u, 0x00u);
    t.Expect(bus.ConsumeHaltRequest(), "ingba HALTCNT write requests a CPU halt");
    t.Expect(!bus.ConsumeHaltRequest(), "ingba HALTCNT request is consumed once");
    bus.Write16(0x05000002u, 0x7C00u);
    t.Expect(bus.Read16(0x05000002u) == 0x7C00u, "ingba palette halfword write preserves distinct bytes");
    bus.Write8(0x05000003u, 0x5Au);
    t.Expect(bus.Read16(0x05000002u) == 0x5A5Au, "ingba palette byte write duplicates across its halfword");

    bus.Write16(0x04000000u, 0x0000u); // Tile mode: OBJ VRAM begins at 0x06010000.
    bus.Write16(0x06000000u, 0x03E0u);
    t.Expect(bus.Read16(0x06000000u) == 0x03E0u, "ingba VRAM halfword write preserves distinct bytes");
    bus.Write8(0x06000000u, 0x11u);
    bus.Write8(0x06008000u, 0x33u);
    bus.Write16(0x06010000u, 0x2222u);
    bus.Write8(0x06010001u, 0x44u);
    t.Expect(bus.Read16(0x06000000u) == 0x1111u, "ingba BG VRAM byte write duplicates across its halfword");
    t.Expect(bus.Read16(0x06008000u) == 0x3333u, "ingba VRAM middle bank remains distinct");
    t.Expect(bus.Read16(0x06010000u) == 0x2222u, "ingba OBJ VRAM ignores byte writes in tile modes");
    t.Expect(bus.Read16(0x06018000u) == 0x2222u, "ingba VRAM upper mirror maps to the upper physical bank");

    bus.Write16(0x07000000u, 0x1234u);
    bus.Write8(0x07000001u, 0xAAu);
    t.Expect(bus.Read16(0x07000000u) == 0x1234u, "ingba OAM ignores byte writes");

    bus.Write32(0x02000000u, 0x12345678u);
    bus.Write32(0x040000D4u, 0x02000000u); // DMA3 source
    bus.Write32(0x040000D8u, 0x06000000u); // DMA3 destination
    bus.Write16(0x040000DCu, 1u);          // word count
    bus.Write16(0x040000DEu, 0xC400u);     // immediate + 32-bit + IRQ + enable
    t.Expect(bus.Read32(0x06000000u) == 0x12345678u, "ingba immediate DMA3 copies source word into VRAM");
    t.Expect((bus.Read16(0x04000202u) & 0x0800u) != 0u, "ingba DMA3 completion requests its IRQ");
    t.Expect((bus.Read16(0x040000DEu) & 0x8000u) == 0u, "ingba immediate DMA3 clears enable bit after transfer");
}

void TestIngbaCoreRunFrame(TestContext& t) {
    const auto dir = MakeTempRoot() / "ingba-core-run";
    std::filesystem::create_directories(dir);
    const auto gba_rom = dir / "test.gba";
    WriteFile(gba_rom, BuildSyntheticGbaRom());

    emugbds::ingba::Core core;
    std::string error;
    t.Expect(core.Initialize(error), "ingba core initializes");
    error.clear();
    t.Expect(!core.RunFrame(error), "ingba core rejects run without ROM");

    error.clear();
    t.Expect(core.LoadRom(gba_rom, error), "ingba core loads ROM");
    t.Expect(core.cpu().r[15] == kGbaRomBase, "ingba core reset PC points to ROM base without BIOS");
    const auto frames_before = core.frame_counter();
    error.clear();
    t.Expect(core.RunFrame(error), "ingba core advances one frame");
    t.Expect(core.frame_counter() == frames_before + 1, "ingba frame counter increments");
    t.Expect(core.IsRunning(), "ingba core remains running after smoke frame");
}

void TestIngbaDirectBootState(TestContext& t) {
    const auto dir = MakeTempRoot() / "ingba-direct-boot-state";
    std::filesystem::create_directories(dir);
    const auto gba_rom = dir / "stack_boot.gba";

    std::vector<uint8_t> rom = BuildSyntheticGbaRom();
    WriteWordLe(rom, 0x00u, 0xEB000001u); // BL 0x0800000C
    WriteWordLe(rom, 0x04u, EncodeMovImm(0u, 0x42u));
    WriteWordLe(rom, 0x08u, 0xEAFFFFFEu); // B .
    WriteWordLe(rom, 0x0Cu, 0xE92D4001u); // STMFD SP!, {r0, lr}
    WriteWordLe(rom, 0x10u, 0xE8BD8001u); // LDMFD SP!, {r0, pc}
    WriteFile(gba_rom, rom);

    emugbds::ingba::Core core;
    std::string error;
    t.Expect(core.Initialize(error), "ingba core initializes for direct boot");
    t.Expect(core.LoadRom(gba_rom, error), "ingba core loads direct boot ROM");
    t.Expect(core.cpu().cpsr == 0x0000001Fu, "ingba direct boot enters System mode");
    t.Expect(core.cpu().r[13] == 0x03007F00u, "ingba direct boot sets SP_usr to 0x03007F00");
    t.Expect(core.cpu().banked_r13_r14_irq[0] == 0x03007FA0u, "ingba direct boot sets SP_irq to 0x03007FA0");
    t.Expect(core.cpu().banked_r13_r14_svc[0] == 0x03007FE0u, "ingba direct boot sets SP_svc to 0x03007FE0");
    t.Expect(core.bus().Read8(0x04000300u) == 0x01u, "ingba direct boot sets POSTFLG");

    t.Expect(core.RunFrame(error), "ingba direct boot runs stack call without runaway");
    t.Expect(core.cpu().r[15] == kGbaRomBase + 0x08u, "ingba direct boot returns from subroutine via stack");
    t.Expect(core.cpu().r[0] == 0x42u, "ingba direct boot reaches instruction after BL");
}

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

void TestIngbaIrqWakesHalt(TestContext& t) {
    const auto dir = MakeTempRoot() / "ingba-irq-halt";
    std::filesystem::create_directories(dir);
    const auto gba_rom = dir / "irq_halt.gba";

    constexpr uint32_t kLiteralBase = 0xA0u;
    std::vector<uint8_t> rom = BuildSyntheticGbaRom();
    auto write_ldr = [&](uint32_t address, uint32_t rd, uint32_t literal_address) {
        WriteWordLe(rom, address, EncodeLdrLiteralAt(rd, address, literal_address));
    };

    write_ldr(0x00u, 0u, kLiteralBase + 0x00u);
    WriteWordLe(rom, 0x04u, EncodeMsrCpsrControl(0u)); // Enable IRQs and use System mode.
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
    WriteWordLe(rom, 0x34u, EncodeSwi(0x02u)); // HALT until the VBlank IRQ arrives.
    WriteWordLe(rom, 0x38u, EncodeBranchRelativeWords(-2));

    write_ldr(0x40u, 1u, kLiteralBase + 0x18u);
    WriteWordLe(rom, 0x44u, EncodeLdrhImm(2u, 1u, 2u)); // Observe IF before acknowledging it.
    WriteWordLe(rom, 0x48u, EncodeMovImm(0u, 1u));
    WriteWordLe(rom, 0x4Cu, EncodeStrhImm(0u, 1u, 2u)); // IF is write-one-to-clear.
    WriteWordLe(rom, 0x50u, EncodeMovImm(0u, 0x77u));
    WriteWordLe(rom, 0x54u, EncodeSubImmSetFlags(15u, 14u, 4u)); // SUBS pc, lr, #4

    WriteWordLe(rom, kLiteralBase + 0x00u, 0x0000001Fu); // CPSR: System mode, IRQ enabled.
    WriteWordLe(rom, kLiteralBase + 0x04u, 0x08000040u); // IRQ callback in ROM.
    WriteWordLe(rom, kLiteralBase + 0x08u, 0x03007FFCu); // IRQ callback slot.
    WriteWordLe(rom, kLiteralBase + 0x0Cu, 0x04000200u); // IE.
    WriteWordLe(rom, kLiteralBase + 0x10u, 0x04000208u); // IME.
    WriteWordLe(rom, kLiteralBase + 0x14u, 0x04000004u); // DISPSTAT.
    WriteWordLe(rom, kLiteralBase + 0x18u, 0x04000200u); // IE/IF base.
    WriteFile(gba_rom, rom);

    emugbds::ingba::Core core;
    std::string error;
    t.Expect(core.Initialize(error), "ingba IRQ/HALT core initializes");
    error.clear();
    t.Expect(core.LoadRom(gba_rom, error), "ingba IRQ/HALT core loads ROM");
    error.clear();
    t.Expect(core.RunFrame(error), "ingba IRQ/HALT core runs frame");

    t.Expect(core.cpu().r[0] == 0x77u, "VBlank IRQ handler executes after HALT");
    t.Expect(core.cpu().r[2] == 0x0001u, "IRQ handler observes IF before acknowledging it");
    t.Expect((core.cpu().cpsr & 0x1Fu) == 0x1Fu, "IRQ return restores System mode");
    t.Expect((core.cpu().cpsr & (1u << 7u)) == 0u, "IRQ return restores IRQ enable state");
    t.Expect(core.iflags() == 0u, "serviced VBlank IRQ is acknowledged");
    t.Expect(core.ie() == 0x0001u, "VBlank IRQ remains enabled in IE");
    t.Expect(core.ime() == 0x0001u, "interrupt master enable remains active");
    t.Expect(core.cpu().r[15] == 0x08000038u, "IRQ return resumes at the HALT wait loop");
}

void TestIngbaHaltWakesWithMaskedIrq(TestContext& t) {
    const auto dir = MakeTempRoot() / "ingba-halt-masked-irq";
    std::filesystem::create_directories(dir);
    const auto gba_rom = dir / "halt_masked_irq.gba";

    constexpr uint32_t kLiteralBase = 0x60u;
    std::vector<uint8_t> rom = BuildSyntheticGbaRom();
    auto write_ldr = [&](uint32_t address, uint32_t rd, uint32_t literal_address) {
        WriteWordLe(rom, address, EncodeLdrLiteralAt(rd, address, literal_address));
    };

    write_ldr(0x00u, 1u, kLiteralBase + 0x00u);
    WriteWordLe(rom, 0x04u, EncodeMsrCpsrControl(1u));
    write_ldr(0x08u, 1u, kLiteralBase + 0x04u);
    WriteWordLe(rom, 0x0Cu, EncodeMovImm(0u, 1u));
    WriteWordLe(rom, 0x10u, EncodeStrReg(0u, 1u, 0u)); // IE = VBlank.
    write_ldr(0x14u, 1u, kLiteralBase + 0x08u);
    WriteWordLe(rom, 0x18u, EncodeMovImm(0u, 8u));
    WriteWordLe(rom, 0x1Cu, EncodeStrReg(0u, 1u, 0u)); // DISPSTAT VBlank IRQ enable.
    WriteWordLe(rom, 0x20u, EncodeSwi(0x02u));
    WriteWordLe(rom, 0x24u, EncodeMovImm(0u, 0x66u));
    WriteWordLe(rom, 0x28u, EncodeBranchRelativeWords(-2));

    WriteWordLe(rom, kLiteralBase + 0x00u, 0x0000001Fu); // System mode, IRQ enabled.
    WriteWordLe(rom, kLiteralBase + 0x04u, 0x04000200u); // IE.
    WriteWordLe(rom, kLiteralBase + 0x08u, 0x04000004u); // DISPSTAT.
    WriteFile(gba_rom, rom);

    emugbds::ingba::Core core;
    std::string error;
    t.Expect(core.Initialize(error), "ingba masked-IRQ HALT core initializes");
    error.clear();
    t.Expect(core.LoadRom(gba_rom, error), "ingba masked-IRQ HALT core loads ROM");
    error.clear();
    t.Expect(core.RunFrame(error), "ingba masked-IRQ HALT core runs frame");

    t.Expect(core.cpu().r[0] == 0x66u, "HALT wakes when IME masks IRQ delivery");
    t.Expect((core.cpu().cpsr & 0x1Fu) == 0x1Fu, "masked IRQ wake leaves CPU in System mode");
    t.Expect(core.iflags() == 0x0001u, "masked VBlank request remains pending");
    t.Expect(core.IsRunning(), "HALT does not make the emulation core unavailable");
}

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
            0xEAFFFFFEu, // B .                 2S + 1N (the N is the target's own fetch)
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
        t.Expect(cycles[0] == 1u && cycles[1] == 7u && cycles[2] == 9u && cycles[3] == 5u && cycles[4] == 2u,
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

void TestIngbaApuFifoMixing(TestContext& t) {
    emugbds::ingba::Apu apu;
    constexpr uint16_t kAOnTimer0BOnTimer1 = 0x4304u; // A: 100%, left+right, timer 0. B: timer 1, muted.
    apu.WriteFifo(0u, 0x40u);
    t.Expect(apu.OnTimerOverflow(0u, kAOnTimer0BOnTimer1) == 0x1u, "ingba APU requests a FIFO A refill when low");
    apu.Advance(512u, 0u, kAOnTimer0BOnTimer1, 0x0080u);
    t.Expect(apu.samples().size() == 2u, "ingba APU emits one stereo sample per 512 cycles");
    t.Expect(apu.samples()[0] == 64 * 4 * 64 && apu.samples()[1] == 64 * 4 * 64, "ingba APU scales a 100% FIFO sample");
    apu.ClearSamples();
    apu.Advance(512u, 0u, 0x4300u, 0x0080u);
    t.Expect(apu.samples()[0] == 64 * 2 * 64, "ingba APU halves a 50% FIFO sample");
    apu.ClearSamples();
    apu.Advance(512u, 0u, kAOnTimer0BOnTimer1, 0x0000u);
    t.Expect(apu.samples()[0] == 0, "ingba APU is silent when the master enable is off");
    apu.ClearSamples();
    apu.WriteFifo(0u, 0x7Fu);
    apu.WriteFifo(1u, 0x7Fu);
    apu.OnTimerOverflow(0u, 0x330Cu); // A and B on timer 0, both 100%, both sides.
    apu.Advance(512u, 0u, 0x330Cu, 0x0080u);
    t.Expect(apu.samples()[0] == 0x1FF * 64, "ingba APU clips the mixed output to the 10-bit range");
}

void TestIngbaApuPsg(TestContext& t) {
    using emugbds::ingba::Apu;
    constexpr uint16_t kSoundCntH = 0x0002u; // PSG at 100%
    constexpr uint16_t kMasterOn = 0x0080u;
    // Left outputs over `samples` output samples.
    const auto run = [&](Apu& apu, uint16_t soundcnt_l, uint32_t samples) {
        apu.ClearSamples();
        apu.Advance(samples * Apu::kCyclesPerSample, soundcnt_l, kSoundCntH, kMasterOn);
        std::vector<int16_t> left;
        for (size_t i = 0u; i < apu.samples().size(); i += 2u) {
            left.push_back(apu.samples()[i]);
        }
        return left;
    };
    // The DC blocker (output capacitor) lets levels droop slightly, so compare within 3%.
    const auto near = [](int32_t value, int32_t expected) {
        return std::abs(value - expected) <= std::abs(expected) * 3 / 100 + 1;
    };
    // One channel at volume 15, master volume 7 (x8), 100%: +/-120 of the 10-bit range = +/-7680 PCM.
    constexpr int16_t kHigh = 120 * 64;
    // Channel 2: 50% duty, n = 1984 -> 1024 cycles per duty step (2 output samples).
    const auto square = [](uint8_t envelope) {
        Apu apu;
        apu.Reset();
        apu.WritePsg(0x04000068u, 0x80u);    // NR21: 50% duty, length 64
        apu.WritePsg(0x04000069u, envelope); // NR22
        apu.WritePsg(0x0400006Cu, 0xC0u);    // NR23
        apu.WritePsg(0x0400006Du, 0x87u);    // NR24: trigger, frequency high bits 7
        return apu;
    };

    Apu tone = square(0xF0u);                // volume 15, no envelope
    t.Expect(tone.active_channels() == 0x2u, "a triggered square channel reports itself on");
    std::vector<int16_t> left = run(tone, 0x2277u, 16u); // ch2 on both sides, master 7/7
    t.Expect(left.size() == 16u && near(left[0], kHigh) && near(left[7], kHigh) && near(left[8], -kHigh) &&
        near(left[15], -kHigh), "a 50% square wave is high for 4 duty steps, then low for 4");
    Apu muted = square(0xF0u);
    t.Expect(run(muted, 0x0077u, 4u) == std::vector<int16_t>(4u, 0), "SOUNDCNT_L enable bits route the PSG");
    Apu quiet = square(0xF0u);
    t.Expect(near(run(quiet, 0x2207u, 1u)[0], 15 * 64), "master volume 0 still passes 1/8 of the level");

    // Length: 63 -> one 256 Hz length clock, then the channel stops.
    tone.WritePsg(0x04000068u, 0xBFu);       // 50% duty, length 63
    tone.WritePsg(0x0400006Du, 0xC7u);       // trigger with length enabled
    run(tone, 0x2277u, 64u * 2u + 4u);       // past the first length clock (64 samples per 512 Hz step)
    t.Expect(tone.active_channels() == 0u, "an expired length stops the channel and clears its on flag");
    tone.WritePsg(0x04000068u, 0xBFu);       // length 63 loaded while the channel is off
    tone.WritePsg(0x0400006Du, 0x47u);       // length enabled, no trigger
    run(tone, 0x2277u, 64u * 2u + 4u);       // the counter still runs out
    tone.WritePsg(0x0400006Du, 0xC7u);       // trigger: an expired counter reloads to 64
    run(tone, 0x2277u, 64u * 2u + 4u);
    t.Expect(tone.active_channels() == 0x2u, "length counts while a channel is off, so a later trigger gets a full length");

    // Channel 3 plays the bank NR30 selects; the CPU reads and writes the other one.
    Apu wave;
    wave.Reset();
    wave.WritePsg(0x04000070u, 0x40u);       // play bank 1, so the CPU sees bank 0
    for (uint32_t i = 0u; i < 16u; ++i) {
        wave.WriteWave(i, 0xF0u);            // digits F,0,F,0...
    }
    t.Expect(wave.ReadWave(0u) == 0xF0u, "wave RAM reads back the CPU's bank");
    wave.WritePsg(0x04000070u, 0x80u);       // play bank 0
    t.Expect(wave.ReadWave(0u) == 0x00u, "switching banks shows the CPU the other bank");
    wave.WritePsg(0x04000073u, 0x20u);       // NR32: 100%
    wave.WritePsg(0x04000074u, 0x80u);       // NR33: n = 1920 -> 1024 cycles per digit
    wave.WritePsg(0x04000075u, 0x87u);       // NR34: trigger
    left = run(wave, 0x4477u, 8u);
    t.Expect(left.size() == 8u && near(left[0], kHigh) && near(left[1], kHigh) && near(left[2], -kHigh) &&
        near(left[4], kHigh), "the wave channel plays high nibbles first, digit 15 as +15 and 0 as -15");
    Apu quarter;
    quarter.Reset();
    quarter.WritePsg(0x04000070u, 0x40u);
    for (uint32_t i = 0u; i < 16u; ++i) {
        quarter.WriteWave(i, 0xF0u);
    }
    quarter.WritePsg(0x04000070u, 0x80u);
    quarter.WritePsg(0x04000073u, 0x60u);    // 25%
    quarter.WritePsg(0x04000074u, 0x80u);
    quarter.WritePsg(0x04000075u, 0x87u);
    t.Expect(near(run(quarter, 0x4477u, 1u)[0], (15 / 4) * 8 * 64), "wave volume 25% shifts the digits down");

    // Noise: X starts at 4000h; the first steps shift out zeros (LOW).
    Apu noise;
    noise.Reset();
    noise.WritePsg(0x04000079u, 0xF0u);      // NR42: volume 15
    noise.WritePsg(0x0400007Cu, 0x40u);      // r=0, s=4: 16 << 5 = 512 cycles per step (one output sample)
    noise.WritePsg(0x0400007Du, 0x80u);      // trigger
    left = run(noise, 0x8877u, 1u);
    t.Expect(noise.active_channels() == 0x8u && near(left[0], -kHigh), "15-bit noise starts LOW from X=4000h");

    // Envelope: volume 1, rising one step every 1/64 s (step 7 of the 512 Hz sequencer).
    Apu envelope = square(0x19u);            // volume 1, increase, step time 1
    const int16_t before = run(envelope, 0x2277u, 1u)[0];
    run(envelope, 0x2277u, 512u);            // one full 64 Hz envelope period
    const int16_t after = run(envelope, 0x2277u, 1u)[0];
    // The volume steps mid-wave, so the DC blocker shifts the level briefly: check it rose toward double.
    t.Expect(near(before, 8 * 64) && after > before * 3 / 2 && after <= 2 * 8 * 64 + 1 && envelope.active_channels() == 0x2u,
        "the envelope starts at its initial volume and rises one step per 1/64 s");

    // A 12.5% duty wave has a DC offset (it sits low 7/8 of the time); the output capacitor removes it.
    Apu narrow;
    narrow.Reset();
    narrow.WritePsg(0x04000068u, 0x00u);     // 12.5% duty
    narrow.WritePsg(0x04000069u, 0xF0u);
    narrow.WritePsg(0x0400006Cu, 0xC0u);
    narrow.WritePsg(0x0400006Du, 0x87u);
    run(narrow, 0x2277u, 32768u);            // one second
    left = run(narrow, 0x2277u, 1600u);      // 100 periods of 16 samples
    double mean = 0.0;
    for (const int16_t value : left) {
        mean += value;
    }
    mean /= static_cast<double>(left.size());
    t.Expect(std::abs(mean) < 100.0, "the PSG output settles around zero (DC blocked)");

    // The bus: PSG registers mask write-only bits, report on flags, and clear while sound is off.
    emugbds::ingba::MemoryBus bus;
    bus.Write8(0x04000068u, 0xBFu);
    t.Expect(bus.Read8(0x04000068u) == 0u, "PSG writes are ignored while SOUNDCNT_X bit 7 is off");
    bus.Write8(0x04000084u, 0x80u);
    bus.Write8(0x04000068u, 0xBFu);
    bus.Write8(0x04000069u, 0xF0u);
    bus.Write8(0x0400006Du, 0x87u);
    t.Expect(bus.Read8(0x04000068u) == 0x80u && bus.Read8(0x0400006Du) == 0x00u,
        "length, frequency and trigger bits read back as zero");
    t.Expect(bus.Read8(0x04000084u) == 0x82u, "SOUNDCNT_X reports channel 2 on");
    bus.Write8(0x04000084u, 0x00u);
    t.Expect(bus.Read8(0x04000069u) == 0u && bus.Read8(0x04000084u) == 0u,
        "turning sound off clears the PSG registers and stops the channels");
}

void TestIngbaSoundDmaRefillsFifo(TestContext& t) {
    const auto dir = MakeTempRoot() / "ingba-sound-dma";
    std::filesystem::create_directories(dir);
    const auto gba_rom = dir / "sound_dma.gba";
    WriteFile(gba_rom, BuildSyntheticGbaRom());

    emugbds::ingba::MemoryBus bus;
    std::string error;
    t.Expect(bus.LoadRom(gba_rom, error), "ingba sound DMA bus loads ROM");
    for (uint32_t i = 0u; i < 64u; ++i) {
        bus.Write8(0x02000000u + i, static_cast<uint8_t>(i + 1u));
    }
    bus.Write32(0x040000BCu, 0x02000000u);   // DMA1 source.
    bus.Write32(0x040000C0u, 0x040000A0u);   // DMA1 destination: FIFO A.
    bus.Write16(0x040000C6u, 0xB600u);       // Enable, sound FIFO timing, repeat, 32-bit.
    bus.Write16(0x04000084u, 0x0080u);       // Master sound enable.
    bus.Write16(0x04000082u, 0x4304u);       // FIFO A on timer 0 at 100%, both sides.
    bus.Write16(0x04000100u, 0xFFFFu);       // Timer 0 overflows every cycle.
    bus.Write16(0x04000102u, 0x0080u);

    const auto play_first_sample = [&]() {
        bus.apu().ClearSamples();
        bus.AdvanceTimers(1u);   // Empty FIFO asks for data.
        bus.AdvanceTimers(1u);   // First byte plays; 15 left, so DMA refills again.
        bus.AdvanceTimers(510u); // Sample point: output still holds the first byte.
        return bus.apu().samples().empty() ? -1 : bus.apu().samples()[0];
    };
    t.Expect(play_first_sample() == 1 * 4 * 64, "ingba sound DMA feeds the FIFO and the sample holds its first byte");
    t.Expect(bus.Read32(0x040000BCu) == 0x02000000u, "ingba DMA leaves the programmed source register unchanged");
    t.Expect((bus.Read16(0x040000C6u) & 0x8000u) != 0u, "ingba sound DMA stays enabled in repeat mode");

    // Sound engines restart their buffer by toggling enable without rewriting SAD.
    bus.Write16(0x040000C6u, 0x3600u);
    bus.Write16(0x04000082u, 0x4304u | 0x0800u); // Also reset FIFO A.
    t.Expect(bus.Read16(0x04000082u) == 0x4304u, "ingba SOUNDCNT_H FIFO reset bit is not stored");
    bus.Write16(0x040000C6u, 0xB600u);
    t.Expect(play_first_sample() == 1 * 4 * 64, "ingba re-enabling sound DMA restarts from the programmed source");
}

void TestIngbaDmaLatchesCountOnEnable(TestContext& t) {
    const auto dir = MakeTempRoot() / "ingba-dma-latch";
    std::filesystem::create_directories(dir);
    const auto gba_rom = dir / "dma_latch.gba";
    WriteFile(gba_rom, BuildSyntheticGbaRom());

    emugbds::ingba::MemoryBus bus;
    std::string error;
    t.Expect(bus.LoadRom(gba_rom, error), "ingba DMA latch bus loads ROM");
    bus.Write32(0x02000000u, 0x11111111u);
    bus.Write32(0x02000004u, 0x22222222u);
    bus.Write32(0x040000D4u, 0x02000000u); // DMA3 source.
    bus.Write32(0x040000D8u, 0x02000100u); // DMA3 destination.
    bus.Write16(0x040000DCu, 1u);
    bus.Write16(0x040000DEu, 0x9400u);     // Enable, VBlank timing, 32-bit.
    bus.Write16(0x040000DCu, 2u);          // Rewritten while armed: must not affect this run.
    bus.TriggerDmaTiming(0x1u);
    t.Expect(bus.Read32(0x02000100u) == 0x11111111u, "ingba VBlank DMA copies its first unit");
    t.Expect(bus.Read32(0x02000104u) == 0u, "ingba DMA uses the word count latched on enable");
}

void TestIngbaTimerWakesHaltPromptly(TestContext& t) {
    const auto dir = MakeTempRoot() / "ingba-timer-halt";
    std::filesystem::create_directories(dir);
    const auto gba_rom = dir / "timer_halt.gba";

    constexpr uint32_t kLiteralBase = 0x40u;
    std::vector<uint8_t> rom = BuildSyntheticGbaRom();
    auto write_ldr = [&](uint32_t address, uint32_t rd, uint32_t literal_address) {
        WriteWordLe(rom, address, EncodeLdrLiteralAt(rd, address, literal_address));
    };

    write_ldr(0x00u, 1u, kLiteralBase + 0x00u);
    WriteWordLe(rom, 0x04u, EncodeMovImm(0u, 8u));
    WriteWordLe(rom, 0x08u, EncodeStrhImm(0u, 1u, 0u));       // IE = timer 0.
    write_ldr(0x0Cu, 1u, kLiteralBase + 0x04u);
    write_ldr(0x10u, 0u, kLiteralBase + 0x08u);
    WriteWordLe(rom, 0x14u, EncodeStrReg(0u, 1u, 0u));        // Timer 0: reload 0xFFF0, IRQ, start.
    WriteWordLe(rom, 0x18u, EncodeSwi(0x02u));                // HALT until the timer overflows.
    write_ldr(0x1Cu, 2u, kLiteralBase + 0x0Cu);
    WriteWordLe(rom, 0x20u, EncodeLdrhImm(3u, 2u, 0u));       // Sample DISPSTAT on wake.
    WriteWordLe(rom, 0x24u, EncodeBranchRelativeWords(-2));

    WriteWordLe(rom, kLiteralBase + 0x00u, 0x04000200u);
    WriteWordLe(rom, kLiteralBase + 0x04u, 0x04000100u);
    WriteWordLe(rom, kLiteralBase + 0x08u, 0x00C0FFF0u);
    WriteWordLe(rom, kLiteralBase + 0x0Cu, 0x04000004u);
    WriteFile(gba_rom, rom);

    emugbds::ingba::Core core;
    std::string error;
    t.Expect(core.Initialize(error), "ingba timer HALT core initializes");
    error.clear();
    t.Expect(core.LoadRom(gba_rom, error), "ingba timer HALT core loads ROM");
    error.clear();
    t.Expect(core.RunFrame(error), "ingba timer HALT core runs frame");
    t.Expect(core.cpu().r[15] == 0x08000024u, "ingba timer IRQ wakes HALT");
    t.Expect((core.cpu().r[3] & 0x0002u) == 0u, "ingba timer IRQ wakes HALT before the line's HBlank");
}

void TestIngbaVCountTargetWriteMidLine(TestContext& t) {
    const auto dir = MakeTempRoot() / "ingba-vcount-target";
    std::filesystem::create_directories(dir);
    const auto gba_rom = dir / "vcount_target.gba";

    constexpr uint32_t kLiteralBase = 0x40u;
    std::vector<uint8_t> rom = BuildSyntheticGbaRom();
    auto write_ldr = [&](uint32_t address, uint32_t rd, uint32_t literal_address) {
        WriteWordLe(rom, address, EncodeLdrLiteralAt(rd, address, literal_address));
    };

    write_ldr(0x00u, 1u, kLiteralBase + 0x00u);
    write_ldr(0x04u, 0u, kLiteralBase + 0x04u);
    WriteWordLe(rom, 0x08u, EncodeStrhImm(0u, 1u, 0u));       // DISPSTAT target = line 5.
    WriteWordLe(rom, 0x0Cu, EncodeMovImm(0u, 0x20u));
    WriteWordLe(rom, 0x10u, EncodeStrhImm(0u, 1u, 0u));       // Target = current line 0, VCount IRQ on.
    write_ldr(0x14u, 2u, kLiteralBase + 0x08u);
    WriteWordLe(rom, 0x18u, EncodeLdrhImm(3u, 2u, 0u));       // Sample IF right away.
    WriteWordLe(rom, 0x1Cu, EncodeBranchRelativeWords(-2));

    WriteWordLe(rom, kLiteralBase + 0x00u, 0x04000004u);
    WriteWordLe(rom, kLiteralBase + 0x04u, 0x00000500u);
    WriteWordLe(rom, kLiteralBase + 0x08u, 0x04000202u);
    WriteFile(gba_rom, rom);

    emugbds::ingba::Core core;
    std::string error;
    t.Expect(core.Initialize(error), "ingba VCOUNT target core initializes");
    error.clear();
    t.Expect(core.LoadRom(gba_rom, error), "ingba VCOUNT target core loads ROM");
    error.clear();
    t.Expect(core.RunFrame(error), "ingba VCOUNT target core runs frame");
    t.Expect((core.cpu().r[3] & 0x0004u) != 0u, "ingba mid-line VCOUNT target write requests the VCount IRQ at once");
}

void TestIngbaBlendChangesPerScanline(TestContext& t) {
    const auto dir = MakeTempRoot() / "ingba-blend-scanline";
    std::filesystem::create_directories(dir);
    const auto gba_rom = dir / "blend_scanline.gba";

    auto encode_bne = [](int32_t relative_words) {
        return (EncodeBranchRelativeWords(relative_words) & 0x0FFFFFFFu) | 0x10000000u;
    };
    std::vector<uint8_t> rom = BuildSyntheticGbaRom();
    WriteWordLe(rom, 0x00u, EncodeLdrLiteralAt(1u, 0x00u, 0x40u));
    WriteWordLe(rom, 0x04u, EncodeMovImm(0u, 0xA0u));
    WriteWordLe(rom, 0x08u, EncodeStrhImm(0u, 1u, 0x50u));     // BLDCNT: brighten the backdrop.
    WriteWordLe(rom, 0x0Cu, EncodeLdrhImm(2u, 1u, 0x06u));     // Wait for VCOUNT 80.
    WriteWordLe(rom, 0x10u, EncodeSubImmSetFlags(3u, 2u, 80u));
    WriteWordLe(rom, 0x14u, encode_bne(-4));
    WriteWordLe(rom, 0x18u, EncodeMovImm(0u, 16u));
    WriteWordLe(rom, 0x1Cu, EncodeStrhImm(0u, 1u, 0x54u));     // BLDY = 16 from here down.
    WriteWordLe(rom, 0x20u, EncodeLdrhImm(2u, 1u, 0x06u));     // Wait for VBlank.
    WriteWordLe(rom, 0x24u, EncodeSubImmSetFlags(3u, 2u, 160u));
    WriteWordLe(rom, 0x28u, encode_bne(-4));
    WriteWordLe(rom, 0x2Cu, EncodeMovImm(0u, 0u));
    WriteWordLe(rom, 0x30u, EncodeStrhImm(0u, 1u, 0x54u));     // BLDY = 0 for the next frame's top.
    WriteWordLe(rom, 0x34u, EncodeBranchRelativeWords(-12));
    WriteWordLe(rom, 0x40u, 0x04000000u);
    WriteFile(gba_rom, rom);

    emugbds::ingba::Core core;
    std::string error;
    t.Expect(core.Initialize(error), "ingba scanline blend core initializes");
    error.clear();
    t.Expect(core.LoadRom(gba_rom, error), "ingba scanline blend core loads ROM");
    error.clear();
    t.Expect(core.RunFrame(error), "ingba scanline blend core runs frame");
    const uint32_t* pixels = core.video_pixels();
    t.Expect(pixels[10u * 240u + 5u] == 0xFF000000u, "ingba lines before the BLDY write keep the plain backdrop");
    t.Expect(pixels[120u * 240u + 5u] == 0xFFFFFFFFu, "ingba lines after the BLDY write are brightened");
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
    WriteWordLe(rom, 0x44u, EncodeLdrhImm(2u, 1u, 2u));
    WriteWordLe(rom, 0x48u, EncodeMovImm(0u, 1u));
    WriteWordLe(rom, 0x4Cu, EncodeStrhImm(0u, 1u, 2u));
    WriteWordLe(rom, 0x50u, EncodeMovImm(0u, 0x77u));
    WriteWordLe(rom, 0x54u, EncodeSubImmSetFlags(15u, 14u, 4u)); // SUBS pc, lr, #4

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

    t.Expect(core.cpu().r[0] == 0x77u, "IRQ handler runs while interrupted code was Thumb");
    t.Expect(core.cpu().r[2] == 0x0001u, "Thumb-origin IRQ handler observes IF");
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
        EncodeLdrReg(3, 1, 0),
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

void TestIngbaInputMasks(TestContext& t) {
    const auto dir = MakeTempRoot() / "ingba-input";
    std::filesystem::create_directories(dir);
    const auto gba_rom = dir / "input.gba";
    WriteFile(gba_rom, BuildSyntheticGbaRom());

    emugbds::ingba::Core core;
    std::string error;
    t.Expect(core.Initialize(error), "ingba input core initializes");
    error.clear();
    t.Expect(core.LoadRom(gba_rom, error), "ingba input core loads ROM");
    t.Expect(core.keyinput_state() == 0x03FFu, "ingba keyinput defaults to all released");

    const uint32_t press = emugbds::input::GbaKeyMask(emugbds::input::GbaKey::A) |
        emugbds::input::GbaKeyMask(emugbds::input::GbaKey::Start);
    core.ApplyInputMasks(press, 0u);
    t.Expect(core.keyinput_state() == 0x03F6u, "ingba press mask clears active key bits");

    const uint32_t release_a = emugbds::input::GbaKeyMask(emugbds::input::GbaKey::A);
    core.ApplyInputMasks(0u, release_a);
    t.Expect(core.keyinput_state() == 0x03F7u, "ingba release mask restores released key bit");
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

void TestIngbaVideoMode3Render(TestContext& t) {
    const auto dir = MakeTempRoot() / "ingba-video-mode3";
    std::filesystem::create_directories(dir);
    const auto gba_rom = dir / "video_mode3.gba";

    std::vector<uint32_t> words = {
        EncodeLdrLiteral(4, 0x24), // -> 0x2C: DISPCNT
        EncodeLdrLiteral(0, 0x24), // -> 0x30: mode3 + BG2
        EncodeStrReg(0, 4, 0),
        EncodeLdrLiteral(4, 0x20), // -> 0x34: VRAM
        EncodeLdrLiteral(0, 0x20), // -> 0x38: two mode3 pixels
        EncodeStrReg(0, 4, 0),
        EncodeBranchRelativeWords(-2),
    };

    std::vector<uint8_t> rom = BuildProgramGbaRom(words);
    WriteWordLe(rom, 0x2Cu, 0x04000000u);
    WriteWordLe(rom, 0x30u, 0x00000403u);
    WriteWordLe(rom, 0x34u, 0x06000000u);
    WriteWordLe(rom, 0x38u, 0x03E0001Fu); // pixel0 red, pixel1 green
    WriteFile(gba_rom, rom);

    emugbds::ingba::Core core;
    std::string error;
    t.Expect(core.Initialize(error), "ingba mode3 core initializes");
    error.clear();
    t.Expect(core.LoadRom(gba_rom, error), "ingba mode3 core loads ROM");
    error.clear();
    t.Expect(core.RunFrame(error), "ingba mode3 core runs frame");

    const uint32_t* pixels = core.video_pixels();
    t.Expect(pixels != nullptr, "ingba mode3 core exposes video pixels");
    if (pixels != nullptr) {
        t.Expect(pixels[0] == 0xFF0000FFu, "ingba mode3 pixel0 renders red");
        t.Expect(pixels[1] == 0xFF00FF00u, "ingba mode3 pixel1 renders green");
    }

    core.set_hidden_layers(0x04u); // debug: hide BG2
    error.clear();
    t.Expect(core.RunFrame(error), "ingba mode3 core runs a frame with BG2 hidden");
    t.Expect(core.video_pixels()[0] == 0xFF000000u, "a hidden BG2 shows the backdrop instead");
    core.set_hidden_layers(0u);
    error.clear();
    t.Expect(core.RunFrame(error) && core.video_pixels()[0] == 0xFF0000FFu, "showing BG2 again restores it");
}

void TestIngbaVideoMode4Render(TestContext& t) {
    const auto dir = MakeTempRoot() / "ingba-video-mode4";
    std::filesystem::create_directories(dir);
    const auto gba_rom = dir / "video_mode4.gba";

    std::vector<uint32_t> words = {
        EncodeLdrLiteral(4, 0x30), // -> 0x38: DISPCNT
        EncodeLdrLiteral(0, 0x30), // -> 0x3C: mode4 + BG2
        EncodeStrReg(0, 4, 0),
        EncodeLdrLiteral(4, 0x2C), // -> 0x40: PAL RAM base
        EncodeLdrLiteral(0, 0x2C), // -> 0x44: palette[1] = red
        EncodeStrReg(0, 4, 0),
        EncodeLdrLiteral(4, 0x28), // -> 0x48: VRAM base
        EncodeLdrLiteral(0, 0x28), // -> 0x4C: index 1 in first pixel
        EncodeStrReg(0, 4, 0),
        EncodeBranchRelativeWords(-2),
    };

    std::vector<uint8_t> rom = BuildProgramGbaRom(words);
    WriteWordLe(rom, 0x38u, 0x04000000u);
    WriteWordLe(rom, 0x3Cu, 0x00000404u);
    WriteWordLe(rom, 0x40u, 0x05000000u);
    WriteWordLe(rom, 0x44u, 0x001F0000u);
    WriteWordLe(rom, 0x48u, 0x06000000u);
    WriteWordLe(rom, 0x4Cu, 0x00000001u);
    WriteFile(gba_rom, rom);

    emugbds::ingba::Core core;
    std::string error;
    t.Expect(core.Initialize(error), "ingba mode4 core initializes");
    error.clear();
    t.Expect(core.LoadRom(gba_rom, error), "ingba mode4 core loads ROM");
    error.clear();
    t.Expect(core.RunFrame(error), "ingba mode4 core runs frame");

    const uint32_t* pixels = core.video_pixels();
    t.Expect(pixels != nullptr, "ingba mode4 core exposes video pixels");
    if (pixels != nullptr) {
        t.Expect(pixels[0] == 0xFF0000FFu, "ingba mode4 pixel0 resolves palette index");
    }
}

void TestIngbaVideoObjRender(TestContext& t) {
    const auto dir = MakeTempRoot() / "ingba-video-obj";
    std::filesystem::create_directories(dir);
    const auto gba_rom = dir / "video_obj.gba";

    constexpr uint32_t kLiteralBase = 0x100u;
    std::vector<uint32_t> words;
    const auto emit_ldr = [&](uint32_t rd, uint32_t literal_address) {
        const uint32_t instruction_address = static_cast<uint32_t>(words.size() * 4u);
        words.push_back(EncodeLdrLiteralAt(rd, instruction_address, literal_address));
    };

    emit_ldr(4u, kLiteralBase + 0x00u); // DISPCNT
    emit_ldr(0u, kLiteralBase + 0x04u); // OBJ enabled
    words.push_back(EncodeStrReg(0u, 4u, 0u));
    emit_ldr(4u, kLiteralBase + 0x08u); // OBJ palette entry 1
    emit_ldr(0u, kLiteralBase + 0x0Cu); // red
    words.push_back(EncodeStrhImm(0u, 4u, 0u));
    emit_ldr(4u, kLiteralBase + 0x28u); // OBJ palette entry 3
    emit_ldr(0u, kLiteralBase + 0x2Cu); // red
    words.push_back(EncodeStrhImm(0u, 4u, 0u));
    emit_ldr(4u, kLiteralBase + 0x30u); // OBJ palette entry 2
    emit_ldr(0u, kLiteralBase + 0x34u); // green
    words.push_back(EncodeStrhImm(0u, 4u, 0u));
    emit_ldr(4u, kLiteralBase + 0x10u); // 4bpp OBJ tile memory
    emit_ldr(0u, kLiteralBase + 0x14u); // first OBJ texel is color 1
    words.push_back(EncodeStrReg(0u, 4u, 0u));
    emit_ldr(4u, kLiteralBase + 0x18u); // OAM
    emit_ldr(0u, kLiteralBase + 0x1Cu); // attr0
    words.push_back(EncodeStrhImm(0u, 4u, 0u));
    emit_ldr(0u, kLiteralBase + 0x20u); // attr1
    words.push_back(EncodeStrhImm(0u, 4u, 2u));
    emit_ldr(0u, kLiteralBase + 0x24u); // attr2
    words.push_back(EncodeStrhImm(0u, 4u, 4u));
    emit_ldr(4u, kLiteralBase + 0x38u); // 8bpp OBJ tile memory
    emit_ldr(0u, kLiteralBase + 0x3Cu); // color indices 1 and 2
    words.push_back(EncodeStrReg(0u, 4u, 0u));
    emit_ldr(4u, kLiteralBase + 0x40u); // second OAM entry
    emit_ldr(0u, kLiteralBase + 0x44u); // 8bpp attr0 at y=8
    words.push_back(EncodeStrhImm(0u, 4u, 0u));
    emit_ldr(0u, kLiteralBase + 0x48u); // attr1
    words.push_back(EncodeStrhImm(0u, 4u, 2u));
    emit_ldr(0u, kLiteralBase + 0x4Cu); // attr2, tile 2
    words.push_back(EncodeStrhImm(0u, 4u, 4u));
    emit_ldr(4u, kLiteralBase + 0x50u); // 16x16 tile 0
    emit_ldr(0u, kLiteralBase + 0x54u);
    words.push_back(EncodeStrReg(0u, 4u, 0u));
    emit_ldr(4u, kLiteralBase + 0x58u); // 16x16 tile 1
    emit_ldr(0u, kLiteralBase + 0x5Cu);
    words.push_back(EncodeStrReg(0u, 4u, 0u));
    emit_ldr(4u, kLiteralBase + 0x60u); // 16x16 tile 2
    emit_ldr(0u, kLiteralBase + 0x64u);
    words.push_back(EncodeStrReg(0u, 4u, 0u));
    emit_ldr(4u, kLiteralBase + 0x68u); // 16x16 tile 3
    emit_ldr(0u, kLiteralBase + 0x6Cu);
    words.push_back(EncodeStrReg(0u, 4u, 0u));
    emit_ldr(4u, kLiteralBase + 0x70u); // OAM entry 2
    emit_ldr(0u, kLiteralBase + 0x74u); // y=16
    words.push_back(EncodeStrhImm(0u, 4u, 0u));
    emit_ldr(0u, kLiteralBase + 0x78u); // 16x16 square
    words.push_back(EncodeStrhImm(0u, 4u, 2u));
    emit_ldr(0u, kLiteralBase + 0x7Cu); // tile 4
    words.push_back(EncodeStrhImm(0u, 4u, 4u));
    emit_ldr(4u, kLiteralBase + 0x80u); // BG0CNT
    emit_ldr(0u, kLiteralBase + 0x84u); // priority 0, screen base 1
    words.push_back(EncodeStrhImm(0u, 4u, 0u));
    emit_ldr(4u, kLiteralBase + 0x88u); // BG palette entry 1
    emit_ldr(0u, kLiteralBase + 0x8Cu); // blue
    words.push_back(EncodeStrhImm(0u, 4u, 0u));
    emit_ldr(4u, kLiteralBase + 0x90u); // BG tile 0
    emit_ldr(0u, kLiteralBase + 0x94u); // first texel uses palette entry 1
    words.push_back(EncodeStrReg(0u, 4u, 0u));
    words.push_back(EncodeBranchRelativeWords(-static_cast<int32_t>(words.size()) - 2));

    std::vector<uint8_t> rom = BuildProgramGbaRom(words);
    WriteWordLe(rom, kLiteralBase + 0x00u, 0x04000000u);
    WriteWordLe(rom, kLiteralBase + 0x04u, 0x00001140u);
    WriteWordLe(rom, kLiteralBase + 0x08u, 0x05000202u);
    WriteWordLe(rom, kLiteralBase + 0x0Cu, 0x0000001Fu);
    WriteWordLe(rom, kLiteralBase + 0x10u, 0x06010000u);
    WriteWordLe(rom, kLiteralBase + 0x14u, 0x00000301u);
    WriteWordLe(rom, kLiteralBase + 0x18u, 0x07000000u);
    WriteWordLe(rom, kLiteralBase + 0x1Cu, 0x00000000u);
    WriteWordLe(rom, kLiteralBase + 0x20u, 0x00000000u);
    WriteWordLe(rom, kLiteralBase + 0x24u, 0x00000000u);
    WriteWordLe(rom, kLiteralBase + 0x28u, 0x05000206u);
    WriteWordLe(rom, kLiteralBase + 0x2Cu, 0x0000001Fu);
    WriteWordLe(rom, kLiteralBase + 0x30u, 0x05000204u);
    WriteWordLe(rom, kLiteralBase + 0x34u, 0x000003E0u);
    WriteWordLe(rom, kLiteralBase + 0x38u, 0x06010040u);
    WriteWordLe(rom, kLiteralBase + 0x3Cu, 0x00000201u);
    WriteWordLe(rom, kLiteralBase + 0x40u, 0x07000008u);
    WriteWordLe(rom, kLiteralBase + 0x44u, 0x00002008u);
    WriteWordLe(rom, kLiteralBase + 0x48u, 0x00000000u);
    WriteWordLe(rom, kLiteralBase + 0x4Cu, 0x00000002u);
    WriteWordLe(rom, kLiteralBase + 0x50u, 0x06010080u);
    WriteWordLe(rom, kLiteralBase + 0x54u, 0x00000001u);
    WriteWordLe(rom, kLiteralBase + 0x58u, 0x060100A0u);
    WriteWordLe(rom, kLiteralBase + 0x5Cu, 0x00000002u);
    WriteWordLe(rom, kLiteralBase + 0x60u, 0x060100C0u);
    WriteWordLe(rom, kLiteralBase + 0x64u, 0x00000003u);
    WriteWordLe(rom, kLiteralBase + 0x68u, 0x060100E0u);
    WriteWordLe(rom, kLiteralBase + 0x6Cu, 0x00000002u);
    WriteWordLe(rom, kLiteralBase + 0x70u, 0x07000010u);
    WriteWordLe(rom, kLiteralBase + 0x74u, 0x00000010u);
    WriteWordLe(rom, kLiteralBase + 0x78u, 0x00004000u);
    WriteWordLe(rom, kLiteralBase + 0x7Cu, 0x00000004u);
    WriteWordLe(rom, kLiteralBase + 0x80u, 0x04000008u);
    WriteWordLe(rom, kLiteralBase + 0x84u, 0x00000100u);
    WriteWordLe(rom, kLiteralBase + 0x88u, 0x05000002u);
    WriteWordLe(rom, kLiteralBase + 0x8Cu, 0x00007C00u);
    WriteWordLe(rom, kLiteralBase + 0x90u, 0x06000000u);
    WriteWordLe(rom, kLiteralBase + 0x94u, 0x00000001u);
    WriteFile(gba_rom, rom);

    emugbds::ingba::Core core;
    std::string error;
    t.Expect(core.Initialize(error), "ingba OBJ core initializes");
    error.clear();
    t.Expect(core.LoadRom(gba_rom, error), "ingba OBJ core loads ROM");
    error.clear();
    t.Expect(core.RunFrame(error), "ingba OBJ core runs frame");

    const uint32_t* pixels = core.video_pixels();
    t.Expect(pixels != nullptr, "ingba OBJ core exposes video pixels");
    if (pixels != nullptr) {
        t.Expect(pixels[0] == 0xFF0000FFu, "ingba OBJ wins ties against a same-priority background");
        t.Expect(pixels[1] == 0xFF000000u, "ingba OBJ transparent pixels preserve backdrop");
        t.Expect(pixels[2] == 0xFF0000FFu, "ingba OBJ reads the second packed tile byte");
        t.Expect(pixels[7u * 240u + 7u] == 0xFF000000u, "ingba OBJ tile does not read outside its tile data");
        t.Expect(pixels[8u * 240u] == 0xFF0000FFu, "ingba 8bpp OBJ resolves its first byte");
        t.Expect(pixels[8u * 240u + 1u] == 0xFF00FF00u, "ingba 8bpp OBJ advances to its second byte");
        t.Expect(pixels[16u * 240u] == 0xFF0000FFu, "ingba 1D OBJ maps its top-left tile");
        t.Expect(pixels[16u * 240u + 8u] == 0xFF00FF00u, "ingba 1D OBJ maps its top-right tile");
        t.Expect(pixels[24u * 240u] == 0xFF0000FFu, "ingba 1D OBJ maps its bottom-left tile");
        t.Expect(pixels[24u * 240u + 8u] == 0xFF00FF00u, "ingba 1D OBJ maps its bottom-right tile");
    }
}

void TestIngbaVideoMode2Render(TestContext& t) {
    const auto dir = MakeTempRoot() / "ingba-video-mode2";
    std::filesystem::create_directories(dir);
    const auto gba_rom = dir / "video_mode2.gba";

    constexpr uint32_t kLiteralBase = 0x200u;
    std::vector<uint32_t> words;
    const auto emit_ldr = [&](uint32_t rd, uint32_t literal_address) {
        const uint32_t instruction_address = static_cast<uint32_t>(words.size() * 4u);
        words.push_back(EncodeLdrLiteralAt(rd, instruction_address, literal_address));
    };
    const auto emit_store_half = [&](uint32_t address_literal, uint32_t value_literal) {
        emit_ldr(4u, address_literal);
        emit_ldr(0u, value_literal);
        words.push_back(EncodeStrhImm(0u, 4u, 0u));
    };
    const auto emit_store_word = [&](uint32_t address_literal, uint32_t value_literal) {
        emit_ldr(4u, address_literal);
        emit_ldr(0u, value_literal);
        words.push_back(EncodeStrReg(0u, 4u, 0u));
    };

    emit_store_half(kLiteralBase + 0x00u, kLiteralBase + 0x04u); // DISPCNT: mode 2 + BG2
    emit_store_half(kLiteralBase + 0x08u, kLiteralBase + 0x0Cu); // BG2CNT: 256-color, char base 1
    emit_store_half(kLiteralBase + 0x10u, kLiteralBase + 0x14u); // BG2PA
    emit_store_half(kLiteralBase + 0x18u, kLiteralBase + 0x1Cu); // BG2PD
    emit_store_half(kLiteralBase + 0x20u, kLiteralBase + 0x24u); // BG2X
    emit_store_half(kLiteralBase + 0x28u, kLiteralBase + 0x2Cu); // BG2Y
    emit_store_half(kLiteralBase + 0x30u, kLiteralBase + 0x34u); // palette entry 1
    emit_store_word(kLiteralBase + 0x38u, kLiteralBase + 0x3Cu); // first affine tile row
    words.push_back(EncodeBranchRelativeWords(-static_cast<int32_t>(words.size()) - 2));

    std::vector<uint8_t> rom = BuildProgramGbaRom(words);
    WriteWordLe(rom, kLiteralBase + 0x00u, 0x04000000u);
    WriteWordLe(rom, kLiteralBase + 0x04u, 0x00000402u);
    WriteWordLe(rom, kLiteralBase + 0x08u, 0x0400000Cu);
    WriteWordLe(rom, kLiteralBase + 0x0Cu, 0x00000004u);
    WriteWordLe(rom, kLiteralBase + 0x10u, 0x04000020u);
    WriteWordLe(rom, kLiteralBase + 0x14u, 0x00000100u);
    WriteWordLe(rom, kLiteralBase + 0x18u, 0x04000026u);
    WriteWordLe(rom, kLiteralBase + 0x1Cu, 0x00000100u);
    WriteWordLe(rom, kLiteralBase + 0x20u, 0x04000028u);
    WriteWordLe(rom, kLiteralBase + 0x24u, 0x00000000u);
    WriteWordLe(rom, kLiteralBase + 0x28u, 0x0400002Cu);
    WriteWordLe(rom, kLiteralBase + 0x2Cu, 0x00000000u);
    WriteWordLe(rom, kLiteralBase + 0x30u, 0x05000002u);
    WriteWordLe(rom, kLiteralBase + 0x34u, 0x0000001Fu);
    WriteWordLe(rom, kLiteralBase + 0x38u, 0x06004000u);
    WriteWordLe(rom, kLiteralBase + 0x3Cu, 0x01010101u);
    WriteFile(gba_rom, rom);

    emugbds::ingba::Core core;
    std::string error;
    t.Expect(core.Initialize(error), "ingba mode2 core initializes");
    error.clear();
    t.Expect(core.LoadRom(gba_rom, error), "ingba mode2 core loads ROM");
    error.clear();
    t.Expect(core.RunFrame(error), "ingba mode2 core runs frame");

    const uint32_t* pixels = core.video_pixels();
    t.Expect(pixels != nullptr, "ingba mode2 core exposes video pixels");
    if (pixels != nullptr) {
        t.Expect(pixels[0] == 0xFF0000FFu, "ingba mode2 affine BG2 renders a tile pixel");
        t.Expect(pixels[3] == 0xFF0000FFu, "ingba mode2 affine BG2 advances through tile pixels");
        t.Expect(pixels[4] == 0xFF000000u, "ingba mode2 affine BG2 transparent tile pixels preserve backdrop");
    }
}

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
}

void TestIndsEmptyCardSlot(TestContext& t) {
    emugbds::inds::MemoryBus bus;
    auto& arm7 = bus.arm7();
    auto& arm9 = bus.arm9();
    arm9.Write16(0x04000204u, 0x0800u);          // EXMEMCNT: NDS slot to the ARM7
    arm7.Write16(0x040001A0u, 0xC000u);          // AUXSPICNT: slot enable, transfer IRQ
    arm7.Write32(0x04000210u, 1u << 19);         // IE: card transfer complete
    arm7.Write32(0x040001A8u, 0x00000090u);      // Command 90h: chip ID
    arm7.Write32(0x040001A4u, 0xA7000000u);      // Start, release reset, 4-byte block
    t.Expect((arm7.Read32(0x040001A4u) & 0x80800000u) == 0x80800000u, "card transfer is busy with data ready");
    t.Expect(arm7.Read32(0x04100010u) == 0xFFFFFFFFu, "an empty NDS slot reads all ones");
    t.Expect((arm7.Read32(0x040001A4u) & 0x80800000u) == 0u, "the transfer ends after its last word");
    t.Expect((arm7.Read32(0x04000214u) & (1u << 19)) != 0u, "transfer completion raises the card IRQ on the slot owner");
    t.Expect((arm9.Read32(0x04000214u) & (1u << 19)) == 0u, "the other CPU gets no card IRQ");
    t.Expect(arm9.Read32(0x040001A4u) == 0u, "the CPU without slot rights reads card registers as zero");
    arm9.Write32(0x040001A4u, 0x87000000u);
    t.Expect((arm7.Read32(0x040001A4u) & 0x80000000u) == 0u, "the CPU without slot rights cannot start a transfer");
    arm7.Write32(0x040001A4u, 0x80000000u);      // Reset bit 29 cannot be cleared; zero-length block
    t.Expect((arm7.Read32(0x040001A4u) & 0xA0800000u) == 0x20000000u, "a zero-length transfer completes at once; RESB sticks");
}

void TestIndsSpiDevices(TestContext& t) {
    const auto dir = MakeTempRoot() / "inds-spi";
    std::filesystem::create_directories(dir);
    const auto firmware = dir / "firmware.bin";
    std::vector<uint8_t> image(0x40000u, 0u);
    image[0x20u] = 0xA1u;
    image[0x21u] = 0xB2u;
    WriteFile(firmware, image);

    emugbds::inds::MemoryBus bus;
    std::string error;
    t.Expect(bus.LoadFirmware(firmware, error), "SPI firmware image loads");
    auto& arm7 = bus.arm7();
    auto exchange = [&](uint16_t spicnt, uint8_t out) {
        arm7.Write16(0x040001C0u, spicnt);
        arm7.Write16(0x040001C2u, out);
        return static_cast<uint8_t>(arm7.Read16(0x040001C2u));
    };
    constexpr uint16_t kFlashHold = 0x8000u | 0x0100u | 0x0800u; // enable, firmware, hold
    constexpr uint16_t kFlashLast = 0x8000u | 0x0100u;
    exchange(kFlashHold, 0x03u); // READ
    exchange(kFlashHold, 0x00u);
    exchange(kFlashHold, 0x00u);
    exchange(kFlashHold, 0x20u);
    t.Expect(exchange(kFlashHold, 0u) == 0xA1u && exchange(kFlashLast, 0u) == 0xB2u, "SPI flash READ streams the firmware image");
    exchange(kFlashHold, 0x9Fu); // RDID
    t.Expect(exchange(kFlashHold, 0u) == 0x20u && exchange(kFlashHold, 0u) == 0x40u && exchange(kFlashLast, 0u) == 0x12u,
        "SPI flash reports a 256 KiB ST M45PE20-style ID");
    exchange(kFlashLast, 0x06u); // WREN
    exchange(kFlashHold, 0x05u); // RDSR
    t.Expect(exchange(kFlashLast, 0u) == 0x02u, "SPI flash status shows write enable");
    exchange(kFlashHold, 0x0Au); // PW at 000100h
    exchange(kFlashHold, 0x00u);
    exchange(kFlashHold, 0x01u);
    exchange(kFlashHold, 0x00u);
    exchange(kFlashLast, 0x5Au);
    t.Expect(bus.firmware_image()[0x100u] == 0x5Au, "SPI flash page write updates the in-memory image");
    t.Expect(bus.io().firmware_revision() == 1u && bus.firmware_save_path() == dir / "firmware.sav",
        "a firmware write is counted for saving to <firmware>.sav");
    // A saved image (settings changed in the firmware menu) is preferred over the dump.
    std::vector<uint8_t> saved = image;
    saved[0x100u] = 0x77u;
    WriteFile(dir / "firmware.sav", saved);
    emugbds::inds::MemoryBus reloaded;
    t.Expect(reloaded.LoadFirmware(firmware, error) && reloaded.firmware_image()[0x100u] == 0x77u,
        "the firmware settings save loads instead of the dump");
    WriteFile(dir / "firmware.sav", std::vector<uint8_t>(0x100u, 0u));
    emugbds::inds::MemoryBus mismatch;
    error.clear();
    t.Expect(!mismatch.LoadFirmware(firmware, error) && !error.empty(), "a firmware save of the wrong size is refused");
    std::filesystem::remove(dir / "firmware.sav");
    exchange(kFlashHold, 0x05u);
    t.Expect(exchange(kFlashLast, 0u) == 0x00u, "a completed page write clears write enable");
    exchange(kFlashHold, 0x03u); // READ left held, then the device switches
    exchange(0x8000u | 0x0800u, 0x80u); // power management, hold: must start a new command
    t.Expect(exchange(0x8000u, 0u) == 0x0Du, "switching SPI device ends the held flash command");

    constexpr uint16_t kPowerHold = 0x8000u | 0x0800u; // enable, power management, hold
    constexpr uint16_t kPowerLast = 0x8000u;
    exchange(kPowerHold, 0x00u); // write register 0
    exchange(kPowerLast, 0x05u);
    exchange(kPowerHold, 0x80u); // read register 0
    t.Expect(exchange(kPowerLast, 0u) == 0x05u, "SPI power management registers read back");

    arm7.Write32(0x04000210u, 1u << 23);
    exchange(0x8000u | 0x4000u | 0x0200u, 0x90u); // touchscreen, IRQ enabled
    t.Expect((arm7.Read32(0x04000214u) & (1u << 23)) != 0u, "an SPI transfer with IRQ enabled raises IF bit 23");

    arm7.Write16(0x04000504u, 0x0200u);
    t.Expect(arm7.Read16(0x04000504u) == 0x0200u, "SOUNDBIAS keeps the value the BIOS ramps");
}

void TestIndsVramBanking(TestContext& t) {
    emugbds::inds::MemoryBus bus;
    auto& arm9 = bus.arm9();
    auto& arm7 = bus.arm7();
    arm9.Write8(0x04000240u, 0x80u); // A: LCDC
    arm9.Write16(0x06800010u, 0x1234u);
    t.Expect(arm9.Read16(0x06800010u) == 0x1234u, "VRAM A in LCDC mode is read/write at 6800000h");
    arm9.Write8(0x06800010u, 0xFFu);
    t.Expect(arm9.Read16(0x06800010u) == 0x1234u, "ARM9 byte writes to VRAM are ignored");
    t.Expect(bus.video().LcdcBank16(0u, 8u) == 0x1234u, "VRAM display reads an LCDC bank by pixel");
    arm9.Write8(0x04000240u, 0x89u); // A: engine A BG, offset 1
    t.Expect(arm9.Read16(0x06800010u) == 0u, "a bank leaves LCDC when remapped");
    t.Expect(arm9.Read16(0x06020010u) == 0x1234u, "engine A BG offset 1 maps the bank at 6020000h");
    t.Expect(arm9.Read16(0x06020010u + 0x80000u) == 0x1234u, "engine A BG VRAM mirrors every 512 KiB");
    t.Expect(bus.video().Read16(emugbds::inds::VideoMemory::Area::EngineABg, 0x20010u) == 0x1234u,
        "the display reads the same BG VRAM");
    arm9.Write8(0x04000242u, 0x82u); // C: ARM7
    arm7.Write8(0x06000003u, 0x5Au);
    t.Expect(arm7.Read8(0x06000003u) == 0x5Au, "VRAM C in ARM7 mode takes ARM7 byte writes");
    t.Expect((arm7.Read8(0x04000240u) & 3u) == 1u, "VRAMSTAT shows bank C allocated to the ARM7");
    arm9.Write8(0x04000249u, 0x81u); // I: engine B BG at 6208000h
    arm9.Write16(0x06208000u, 0xBEEFu);
    t.Expect(bus.video().Read16(emugbds::inds::VideoMemory::Area::EngineBBg, 0x8000u) == 0xBEEFu,
        "VRAMCNT_I at 4000249h maps bank I to engine B BG at 6208000h");
    arm9.Write16(0x05000402u, 0x7FFFu);
    t.Expect(arm9.Read16(0x05000C02u) == 0x7FFFu && bus.video().Palette(1, false, 1u) == 0x7FFFu,
        "palette RAM mirrors every 2 KiB; 5000400h is engine B's BG palette");
}

// Card commands as the CPU issues them: 8 command bytes at 40001A8h, then a 4-byte or 200h block.
void TestIndsCartridgeReads(TestContext& t) {
    const auto dir = MakeTempRoot() / "inds-cart";
    std::filesystem::create_directories(dir);
    std::vector<uint8_t> image(0x20000u, 0u);
    for (size_t i = 0u; i < image.size(); ++i) {
        image[i] = static_cast<uint8_t>(i ^ (i >> 8u));
    }
    WriteFile(dir / "cart.nds", image);
    emugbds::inds::MemoryBus bus;
    std::string error;
    t.Expect(bus.LoadNdsRom(dir / "cart.nds", error), "cartridge image loads");
    auto& arm9 = bus.arm9();
    arm9.Write16(0x040001A0u, 0x8000u); // slot enabled, ROM mode
    bus.io().card().EnterMainDataMode(); // as after the BIOS card boot (or direct boot)
    auto command = [&](uint32_t low, uint32_t high, uint32_t block) {
        arm9.Write32(0x040001A8u, low);
        arm9.Write32(0x040001ACu, high);
        arm9.Write32(0x040001A4u, 0xA0000000u | (block << 24u));
    };
    command(0x000000B8u, 0u, 7u); // B8h: chip ID
    t.Expect(arm9.Read32(0x04100010u) == 0x000000C2u, "chip ID: Macronix, 1 MiB for a 128 KiB image");
    command(0x1F0000B7u, 0xF0u, 7u); // B7h 00001FF0h: inside the redirect range
    const uint32_t redirected = arm9.Read32(0x04100010u);
    t.Expect(redirected == (image[0x81F0u] | (image[0x81F1u] << 8u) | (image[0x81F2u] << 16u) | (image[0x81F3u] << 24u)),
        "B7h below 8000h reads 8000h + (addr & 1FFh)");
    command(0x0F0100B7u, 0xFCu, 1u); // B7h 00010FFCh, 200h bytes: wraps inside the 4 KiB block
    const uint32_t first = arm9.Read32(0x04100010u);
    const uint32_t wrapped = arm9.Read32(0x04100010u);
    t.Expect(first == (image[0x10FFCu] | (image[0x10FFDu] << 8u) | (image[0x10FFEu] << 16u) | (image[0x10FFFu] << 24u)) &&
            wrapped == (image[0x10000u] | (image[0x10001u] << 8u) | (image[0x10002u] << 16u) | (image[0x10003u] << 24u)),
        "a B7h stream wraps to the start of its 4 KiB block");
    for (uint32_t i = 2u; i < 0x80u; ++i) {
        arm9.Read32(0x04100010u); // finish the block so the next command can start
    }
    command(0x000002B7u, 0x00u, 7u); // B7h 02000000h: past the image, mirrors to 0 -> 8000h
    t.Expect(arm9.Read32(0x04100010u) == (image[0x8000u] | (image[0x8001u] << 8u) | (image[0x8002u] << 16u) | (image[0x8003u] << 24u)),
        "addresses past the ROM mirror (then redirect)");
}

// The card's KEY1 stage, driven the way the BIOS does it (GBATEK "DS Cartridge Protocol"), with a
// made-up key table in place of the ARM7 BIOS one.
void TestIndsCardKey1Boot(TestContext& t) {
    using emugbds::inds::GameCard;
    using emugbds::inds::Key1;
    std::vector<uint8_t> bios7(0x4000u);
    uint32_t seed = 12345u;
    for (uint8_t& byte : bios7) {
        seed = seed * 1103515245u + 12345u;
        byte = static_cast<uint8_t>(seed >> 16u);
    }
    std::vector<uint8_t> rom(0x10000u);
    for (size_t i = 0u; i < rom.size(); ++i) {
        rom[i] = static_cast<uint8_t>(i * 7u + (i >> 9u));
    }
    std::memcpy(&rom[0x0Cu], "TEST", 4u);
    const uint8_t checked_id[8] = {0xFFu, 0xDEu, 0xFFu, 0xE7u, 0xFFu, 0xDEu, 0xFFu, 0xE7u};
    std::memcpy(&rom[0x4000u], checked_id, 8u); // a decrypted dump, ID already checked
    const uint32_t gamecode = rom[0x0Cu] | (rom[0x0Du] << 8u) | (rom[0x0Eu] << 16u) | (static_cast<uint32_t>(rom[0x0Fu]) << 24u);

    GameCard card;
    card.AttachRom(&rom);
    card.AttachKeyTable(&bios7);
    card.Reset();
    card.WriteWord(0x00u, 0x8000u, 0xFFFFu); // slot enabled, ROM mode
    const auto send = [&](uint64_t command, uint32_t block) {
        uint32_t words[2] = {}; // register byte 0 is the command's most significant byte
        for (uint32_t i = 0u; i < 8u; ++i) {
            words[i / 4u] |= static_cast<uint32_t>((command >> ((7u - i) * 8u)) & 0xFFu) << ((i % 4u) * 8u);
        }
        card.WriteWord(0x08u, words[0], 0xFFFFFFFFu);
        card.WriteWord(0x0Cu, words[1], 0xFFFFFFFFu);
        card.WriteWord(0x04u, 0xA0000000u | (block << 24u), 0xFFFFFFFFu);
    };
    Key1 commands{};
    Key1 level3{};
    t.Expect(commands.Init(bios7, gamecode, 2, 8u) && level3.Init(bios7, gamecode, 3, 8u), "KEY1 initialises from the key table");
    const auto encrypted = [&](uint64_t plain) {
        uint32_t lo = static_cast<uint32_t>(plain);
        uint32_t hi = static_cast<uint32_t>(plain >> 32u);
        commands.Encrypt(lo, hi);
        return (static_cast<uint64_t>(hi) << 32u) | lo;
    };

    send(0x9000000000000000ull, 7u);
    const uint32_t chip_id = card.ReadData();
    send(0x3C00000000000000ull, 0u); // activate KEY1
    send(encrypted(0x1000012345600001ull), 7u);
    t.Expect(card.ReadData() == chip_id, "the KEY1 chip ID command returns the chip ID");

    std::vector<uint8_t> block(0x1000u);
    send(encrypted(0x2000412345600002ull), 4u); // secure area block 4 (4000h), 1000h bytes
    for (uint32_t i = 0u; i < 0x1000u; i += 4u) {
        const uint32_t word = card.ReadData();
        std::memcpy(&block[i], &word, 4u);
    }
    // The BIOS's decryption: level 2 on the first 8 bytes, then level 3 over the first 2 KiB.
    for (uint32_t offset = 0u; offset < 0x800u; offset += 8u) {
        uint32_t words[2] = {};
        std::memcpy(words, &block[offset], 8u);
        if (offset == 0u) {
            commands.Decrypt(words[0], words[1]);
        }
        level3.Decrypt(words[0], words[1]);
        std::memcpy(&block[offset], words, 8u);
    }
    t.Expect(std::memcmp(block.data(), "encryObj", 8u) == 0, "the secure area decrypts to the encryObj ID");
    t.Expect(std::equal(block.begin() + 8, block.end(), rom.begin() + 0x4008),
        "the rest of the secure area decrypts to the ROM's bytes");

    send(encrypted(0xA000012345600003ull), 0u); // enter main data mode
    send(0xB700008000000000ull, 7u);          // B7h 00008000h
    t.Expect(card.ReadData() == (rom[0x8000u] | (rom[0x8001u] << 8u) | (rom[0x8002u] << 16u) | (static_cast<uint32_t>(rom[0x8003u]) << 24u)),
        "main data mode reads the ROM");
}

// Display capture (GBATEK "DS Video Capture"): engine A's composed picture into an LCDC VRAM bank.
void TestIndsDisplayCapture(TestContext& t) {
    emugbds::inds::MemoryBus bus;
    auto& arm9 = bus.arm9();
    std::vector<uint32_t> line(256u);
    arm9.Write32(0x04000304u, 0x0003u);            // POWCNT1: LCDs and engine A on
    arm9.Write8(0x04000240u, 0x80u);               // VRAMCNT_A: LCDC
    arm9.Write32(0x04000000u, 0x00010000u);        // DISPCNT A: graphics display, no layers (backdrop only)
    arm9.Write16(0x05000000u, 0x1234u);            // backdrop colour
    arm9.Write32(0x04000064u, 0x80300000u);        // DISPCAPCNT: enable, source A, bank A offset 0, 256x192
    bus.engine(0).RenderLine(5u, true, line.data()); // capture waits for line 0
    t.Expect(bus.video().LcdcBank16(0u, 5u * 256u) == 0u, "capture starts only at line 0");
    for (uint32_t y = 0u; y < 192u; ++y) {
        bus.engine(0).RenderLine(y, true, line.data());
    }
    t.Expect(bus.video().LcdcBank16(0u, 0u) == 0x9234u && bus.video().LcdcBank16(0u, 191u * 256u + 255u) == 0x9234u,
        "capture writes engine A's colour, opaque, over the whole 256x192 area");
    t.Expect((arm9.Read32(0x04000064u) & 0x80000000u) == 0u, "capture clears its enable bit when the frame ends");

    // Blend source A with source B (the bank as it is now) at EVA = EVB = 8: the same colour comes back.
    arm9.Write32(0x04000064u, 0xC0300808u);        // enable, A+B blended, EVA 8, EVB 8
    for (uint32_t y = 0u; y < 192u; ++y) {
        bus.engine(0).RenderLine(y, true, line.data());
    }
    t.Expect(bus.video().LcdcBank16(0u, 100u * 256u + 7u) == 0x9234u, "A+B capture blends by EVA/EVB");
}

// The 3D engine driven through its registers (GBATEK "DS 3D Video"), with identity matrices so vertex
// coordinates are clip coordinates.
void TestIndsGpu3d(TestContext& t) {
    using emugbds::inds::Gpu3d;
    emugbds::inds::VideoMemory video;
    Gpu3d gpu(video);
    const auto port = [&](uint32_t command, uint32_t value) { gpu.WriteWord(0x04000400u + command * 4u, value, 0xFFFFFFFFu); };
    const auto vertex = [&](int32_t x, int32_t y, int32_t z) {
        port(0x23u, (static_cast<uint32_t>(x) & 0xFFFFu) | (static_cast<uint32_t>(y) << 16u));
        port(0x23u, static_cast<uint32_t>(z) & 0xFFFFu);
    };

    // Packed commands: MTX_MODE(1), MTX_IDENTITY, MTX_TRANS(1.0, 2.0, 3.0), then their parameters.
    gpu.WriteWord(0x04000400u, 0x001C1510u, 0xFFFFFFFFu);
    for (uint32_t value : {1u, 0x1000u, 0x2000u, 0x3000u}) {
        gpu.WriteWord(0x04000400u, value, 0xFFFFFFFFu);
    }
    t.Expect(gpu.ReadWord(0x04000670u) == 0x1000u && gpu.ReadWord(0x04000674u) == 0x2000u && gpu.ReadWord(0x04000678u) == 0x3000u,
        "packed GXFIFO commands translate the clip matrix");
    port(0x15u, 0u); // back to identity

    // A blue triangle over the lower middle of the screen, rear plane transparent.
    gpu.WriteWord(0x04000350u, 0x00000000u, 0xFFFFFFFFu); // CLEAR_COLOR: alpha 0
    gpu.WriteWord(0x04000354u, 0x7FFFu, 0x0000FFFFu);     // CLEAR_DEPTH: far
    port(0x29u, 0x001F00C0u);                               // POLYGON_ATTR: solid, both sides
    port(0x40u, 0u);                                        // BEGIN_VTXS: triangles
    port(0x20u, 0x7C00u);                                   // COLOR: blue
    vertex(-0x1000, -0x1000, 0);
    vertex(0x1000, -0x1000, 0);
    vertex(0, 0x1000, 0);
    port(0x50u, 0u); // SWAP_BUFFERS
    t.Expect((gpu.ReadWord(0x04000600u) & (1u << 27)) != 0u, "SWAP_BUFFERS keeps the geometry engine busy until V-Blank");
    port(0x20u, 0x001Fu); // queued behind the swap
    t.Expect(((gpu.ReadWord(0x04000600u) >> 16u) & 0x1FFu) == 1u, "commands after a pending swap wait in the FIFO");
    gpu.StartVBlank();
    t.Expect((gpu.ReadWord(0x04000600u) & ((1u << 27) | (1u << 26))) == (1u << 26), "the swap at V-Blank lets the FIFO drain");
    gpu.RenderFrame(0u);
    t.Expect(gpu.alpha(128u, 150u) == 31u && gpu.color(128u, 150u) == 0x7C00u, "the triangle is drawn in its colour");
    t.Expect(gpu.alpha(4u, 4u) == 0u, "outside the triangle the rear plane shows (transparent)");

    // A quad textured from texture slot 0 (bank A): 8x8 direct-colour green, modulated by white.
    video.SetBankControl(0u, 0x80u); // LCDC, to fill it
    uint8_t* texels = video.CpuPointer(true, 0x06800000u);
    for (uint32_t i = 0u; i < 64u; ++i) {
        texels[i * 2u] = 0xE0u; // 83E0h: green, opaque
        texels[i * 2u + 1u] = 0x83u;
    }
    video.SetBankControl(0u, 0x83u); // texture image slot 0
    port(0x2Au, (7u << 26) | (1u << 16) | (1u << 17)); // TEXIMAGE_PARAM: direct colour, 8x8, repeat
    port(0x40u, 1u);                                     // quads
    port(0x20u, 0x7FFFu);                                // white
    port(0x22u, 0u);
    vertex(-0x1000, -0x1000, 0);
    port(0x22u, 0x80u);
    vertex(0x1000, -0x1000, 0);
    port(0x22u, 0x00800080u);
    vertex(0x1000, 0x1000, 0);
    port(0x22u, 0x00800000u);
    vertex(-0x1000, 0x1000, 0);
    port(0x50u, 0u);
    gpu.StartVBlank();
    gpu.RenderFrame(1u); // DISP3DCNT: texture mapping on
    t.Expect(gpu.color(10u, 10u) == 0x03E0u && gpu.alpha(10u, 10u) == 31u, "a direct-colour texture modulates to its own colour");

    // Clipping rounds this triangle's left corner to just outside the screen (x = -15, w = 14). On line 53 only
    // column 0 is left of the span, and the palette-texture path has to draw it.
    video.SetBankControl(4u, 0x80u); // LCDC, to fill it
    uint8_t* colors = video.CpuPointer(true, 0x06880000u);
    std::fill(colors, colors + 32u, uint8_t{0xFFu});
    video.SetBankControl(4u, 0x83u); // texture palette slots 0-3
    port(0x10u, 0u);                 // projection: w = z, and z = 0
    for (const uint32_t value : {0x1000u, 0u, 0u, 0u, 0u, 0x1000u, 0u, 0u, 0u, 0u, 0u, 0x1000u, 0u, 0u, 0u, 0u}) {
        port(0x16u, value);
    }
    port(0x10u, 1u);
    port(0x2Au, (3u << 26) | (1u << 16) | (1u << 17)); // 16-colour texture, 8x8, repeat
    port(0x2Bu, 0u);
    port(0x40u, 0u);
    port(0x22u, 0u);
    vertex(-1, 18, 29);
    vertex(-26, -3, 4);
    vertex(-11, 23, 29);
    port(0x50u, 0u);
    gpu.StartVBlank();
    gpu.RenderFrame(1u);
    t.Expect(gpu.alpha(0u, 53u) == 31u, "a span clipped down to its last column is still drawn");
    port(0x10u, 0u);
    port(0x15u, 0u);
    port(0x10u, 1u);

    // BOX_TEST: a box inside the view volume, then one entirely outside it.
    port(0x70u, (0xF800u) | (0xF800u << 16u));
    port(0x70u, 0xF800u | (0x1000u << 16u));
    port(0x70u, 0x1000u | (0x1000u << 16u));
    t.Expect((gpu.ReadWord(0x04000600u) & 2u) != 0u, "a box inside the view volume passes the box test");
    port(0x70u, 0x2000u | (0x2000u << 16u));
    port(0x70u, 0x2000u | (0x0800u << 16u));
    port(0x70u, 0x0800u | (0x0800u << 16u));
    t.Expect((gpu.ReadWord(0x04000600u) & 2u) == 0u, "a box outside the view volume fails it");
}

void TestIndsGpu3dEffects(TestContext& t) {
    using emugbds::inds::Gpu3d;
    emugbds::inds::VideoMemory video;
    Gpu3d gpu(video);
    const auto port = [&](uint32_t command, uint32_t value) { gpu.WriteWord(0x04000400u + command * 4u, value, 0xFFFFFFFFu); };
    const auto reg = [&](uint32_t address, uint32_t value) { gpu.WriteWord(address, value, 0xFFFFFFFFu); };
    // A quad from (x0, y0) to (x1, y1) in clip space (w = 1.0), at depth z, in one colour.
    const auto quad = [&](uint32_t attr, uint32_t color, int32_t x0, int32_t y0, int32_t x1, int32_t y1, int32_t z) {
        port(0x29u, attr);
        port(0x40u, 1u);
        port(0x20u, color);
        for (const auto& [x, y] : {std::pair{x0, y0}, std::pair{x1, y0}, std::pair{x1, y1}, std::pair{x0, y1}}) {
            port(0x23u, (static_cast<uint32_t>(x) & 0xFFFFu) | (static_cast<uint32_t>(y) << 16u));
            port(0x23u, static_cast<uint32_t>(z) & 0xFFFFu);
        }
    };
    const auto frame = [&](uint32_t swap, uint16_t disp3dcnt) {
        port(0x50u, swap);
        gpu.StartVBlank();
        gpu.RenderFrame(disp3dcnt);
    };
    constexpr uint32_t kSolid = 31u << 16, kBothSides = 0xC0u;
    const auto id = [](uint32_t polygon_id) { return polygon_id << 24; };
    reg(0x04000350u, 0x001F0000u); // CLEAR_COLOR: black, opaque, polygon ID 0, no fog
    reg(0x04000354u, 0x7FFFu);     // CLEAR_DEPTH: far

    // Edge marking: an opaque red square with ID 8 gets edge colour 1 on its outline only.
    reg(0x04000330u, 0x03E0u << 16); // EDGE_COLOR 1 (IDs 08h-0Fh, upper half): green
    quad(kSolid | kBothSides | id(8u), 0x001Fu, -0x0800, -0x0800, 0x0800, 0x0800, 0);
    frame(0u, 1u << 5);
    t.Expect(gpu.color(64u, 96u) == 0x03E0u, "edge marking colours the polygon's outline");
    t.Expect(gpu.color(128u, 96u) == 0x001Fu, "the interior keeps the polygon colour");
    gpu.RenderFrame(0u); // the same list without edge marking
    t.Expect(gpu.color(64u, 96u) == 0x001Fu, "no outline when edge marking is off");

    // Fog: full density everywhere turns fogged polygon pixels the fog colour; the rear plane has no fog.
    reg(0x04000358u, 0x001F7C00u); // FOG_COLOR: blue, alpha 31
    reg(0x0400035Cu, 0u);          // FOG_OFFSET
    for (uint32_t i = 0u; i < 32u; i += 4u) {
        reg(0x04000360u + i, 0x7F7F7F7Fu); // FOG_TABLE: full
    }
    quad(kSolid | kBothSides | (1u << 15), 0x001Fu, -0x0800, -0x0800, 0x0800, 0x0800, 0);
    frame(0u, 1u << 7);
    t.Expect(gpu.color(128u, 96u) == 0x7C00u, "fog replaces a fogged pixel at full density");
    t.Expect(gpu.color(4u, 4u) == 0x0000u, "the rear plane without its fog flag stays unfogged");

    // Shadow polygons (manual sort): a white floor (ID 1), a mask over the left half (ID 0), then a
    // black shadow volume at alpha 16 over the whole floor (ID 2): only the right half is darkened.
    quad(kSolid | kBothSides | id(1u), 0x7FFFu, -0x1000, -0x1000, 0x1000, 0x1000, 0x0800);
    quad((3u << 4) | (16u << 16) | kBothSides | id(0u), 0x0000u, -0x1000, -0x1000, 0, 0x1000, 0);
    quad((3u << 4) | (16u << 16) | kBothSides | id(2u), 0x0000u, -0x1000, -0x1000, 0x1000, 0x1000, 0);
    frame(1u, 1u << 3);
    t.Expect(gpu.color(64u, 96u) == 0x7FFFu, "the shadow mask keeps its area lit");
    const uint16_t shaded = gpu.color(192u, 96u);
    t.Expect(shaded != 0x7FFFu && shaded != 0u && gpu.alpha(192u, 96u) == 31u, "the shadow volume darkens the rest of the floor");
    quad(kSolid | kBothSides | id(1u), 0x7FFFu, -0x1000, -0x1000, 0x1000, 0x1000, 0x0800);
    quad((3u << 4) | (16u << 16) | kBothSides | id(1u), 0x0000u, -0x1000, -0x1000, 0x1000, 0x1000, 0);
    frame(1u, 1u << 3);
    t.Expect(gpu.color(192u, 96u) == 0x7FFFu, "a shadow is not cast on polygons with its own ID");

    // Anti-aliasing: a white square whose left edge is at x = 64.5 covers half of pixel 64.
    quad(kSolid | kBothSides, 0x7FFFu, -0x07F0, -0x0800, 0x0800, 0x0800, 0);
    frame(0u, 1u << 4);
    const uint16_t edge = gpu.color(64u, 96u);
    t.Expect((edge & 31u) > 8u && (edge & 31u) < 24u, "anti-aliasing blends a half-covered edge pixel");
    t.Expect(gpu.color(100u, 96u) == 0x7FFFu, "the interior is not anti-aliased");
    gpu.RenderFrame(0u);
    t.Expect(gpu.color(64u, 96u) == 0x7FFFu, "without anti-aliasing the edge pixel is solid");
    // Drawn before the red square behind it, the white edge still mixes with red, not the rear plane.
    quad(kSolid | kBothSides, 0x7FFFu, -0x07F0, -0x0800, 0x0800, 0x0800, 0);
    quad(kSolid | kBothSides | id(5u), 0x001Fu, -0x1000, -0x1000, 0x1000, 0x1000, 0x0800);
    frame(0u, 1u << 4);
    const uint16_t over_red = gpu.color(64u, 96u);
    t.Expect((over_red & 31u) == 31u && ((over_red >> 5u) & 31u) > 8u && ((over_red >> 5u) & 31u) < 24u,
        "an anti-aliased edge blends with a polygon drawn behind it later");
    // An edge at x = 64.75 covers a quarter of pixel 64, whose centre is outside the square.
    quad(kSolid | kBothSides, 0x7FFFu, -0x07E8, -0x0800, 0x0800, 0x0800, 0);
    frame(0u, 1u << 4);
    const uint16_t quarter = gpu.color(64u, 96u);
    t.Expect((quarter & 31u) > 2u && (quarter & 31u) < 14u, "a quarter-covered edge pixel is blended in");
    // Two white quads sharing an edge at x = 128.25, the farther one drawn first: the seam pixel is
    // covered by both, so it must stay white rather than blend towards the black rear plane.
    quad(kSolid | kBothSides, 0x7FFFu, -0x0800, -0x0800, 0x0008, 0x0800, 0x0010);
    quad(kSolid | kBothSides, 0x7FFFu, 0x0008, -0x0800, 0x0800, 0x0800, 0);
    frame(0u, 1u << 4);
    t.Expect(gpu.color(128u, 96u) == 0x7FFFu, "a seam between two anti-aliased polygons does not darken");
}

void TestIndsBackupMemory(TestContext& t) {
    const auto dir = MakeTempRoot() / "inds-backup";
    std::filesystem::create_directories(dir);
    const auto save = dir / "game.sav";
    std::filesystem::remove(save);
    emugbds::inds::Backup backup;
    std::string error;
    t.Expect(backup.Load(save, error), "a missing save starts a blank chip");
    auto session = [&](std::initializer_list<uint8_t> bytes, size_t read_count = 0u) {
        std::vector<uint8_t> in;
        for (uint8_t byte : bytes) {
            backup.Transfer(byte);
        }
        for (size_t i = 0u; i < read_count; ++i) {
            in.push_back(backup.Transfer(0u));
        }
        backup.Deselect();
        return in;
    };
    t.Expect(session({0x05u}, 1u)[0] == 0x00u, "status of a blank chip: ready");
    t.Expect(session({0x03u, 0x12u, 0x34u}, 2u) == std::vector<uint8_t>{0xFFu, 0xFFu}, "a blank chip reads FFh");
    session({0x06u});
    t.Expect((session({0x05u}, 1u)[0] & 0x02u) != 0u, "WREN sets the write-enable latch");
    // 64K EEPROM page write: command, 2 address bytes, 128 data bytes.
    backup.Transfer(0x02u);
    backup.Transfer(0x01u);
    backup.Transfer(0x00u);
    for (uint32_t i = 0u; i < 128u; ++i) {
        backup.Transfer(static_cast<uint8_t>(i));
    }
    backup.Deselect();
    t.Expect(backup.address_bytes() == 2u, "a 2-byte address and a 128-byte page mean a 64K EEPROM");
    t.Expect(session({0x03u, 0x01u, 0x05u}, 2u) == std::vector<uint8_t>{0x05u, 0x06u}, "EEPROM reads back what was written");
    t.Expect((session({0x05u}, 1u)[0] & 0x02u) == 0u, "a finished write clears the write-enable latch");
    session({0x02u, 0x01u, 0x05u, 0xAAu}); // no WREN: ignored
    t.Expect(session({0x03u, 0x01u, 0x05u}, 1u)[0] == 0x05u, "writes without WREN are ignored");
    session({0x06u});
    session({0x02u, 0x01u, 0x7Fu, 0xA1u, 0xA2u}); // crosses the 128-byte page end at 017Fh
    t.Expect(session({0x03u, 0x01u, 0x7Fu}, 1u)[0] == 0xA1u && session({0x03u, 0x01u, 0x00u}, 1u)[0] == 0xA2u,
        "page writes wrap within the page");
    t.Expect(backup.Flush(error) && std::filesystem::file_size(save) == 0x10000u, "the save file is written at 64K");

    emugbds::inds::Backup reloaded;
    t.Expect(reloaded.Load(save, error) && reloaded.address_bytes() == 2u, "the save file size selects the chip type");
    reloaded.Transfer(0x03u);
    reloaded.Transfer(0x01u);
    reloaded.Transfer(0x7Fu);
    t.Expect(reloaded.Transfer(0u) == 0xA1u, "a reloaded save keeps its contents");
    reloaded.Deselect();

    emugbds::inds::Backup flash;
    t.Expect(flash.Load(dir / "flash.sav", error), "blank FLASH chip");
    flash.Transfer(0xDBu); // page erase is FLASH-only
    flash.Transfer(0u);
    flash.Transfer(0u);
    flash.Transfer(0u);
    flash.Deselect();
    t.Expect(flash.address_bytes() == 3u, "FLASH-only commands select 3-byte FLASH");
    flash.Transfer(0x9Fu);
    t.Expect(flash.Transfer(0u) == 0x20u, "FLASH answers a JEDEC ID");
    flash.Deselect();
}

void TestIndsCardInfrared(TestContext& t) {
    // Pokemon HG/SS and B/W carts put an infrared chip in front of the save chip (game code
    // "Ixxx"): the first byte of each AUXSPI session is an IR command, and 00h forwards the rest.
    const auto dir = MakeTempRoot() / "inds-infrared";
    std::filesystem::create_directories(dir);
    std::filesystem::remove(dir / "ir.sav");
    std::vector<uint8_t> rom(0x1000u);
    std::memcpy(&rom[0x0Cu], "IRBO", 4u);
    emugbds::inds::GameCard card;
    card.AttachRom(&rom);
    std::string error;
    t.Expect(card.LoadSave(dir / "ir.sav", error), "an IR cart starts without a save file");
    // One chip-select session: hold stays set until the last byte.
    const auto session = [&](std::initializer_list<uint8_t> bytes) {
        std::vector<uint8_t> in;
        size_t left = bytes.size();
        for (uint8_t byte : bytes) {
            const uint32_t control = --left == 0u ? 0xA000u : 0xA040u; // slot enabled, SPI mode, hold
            card.WriteWord(0x00u, control | (static_cast<uint32_t>(byte) << 16u), 0x00FFFFFFu);
            in.push_back(static_cast<uint8_t>(card.ReadWord(0x00u) >> 16u));
        }
        return in;
    };
    t.Expect(session({0x08u, 0x00u})[1] == 0xAAu, "IR command 08h returns the chip version");
    t.Expect(session({0x01u, 0x00u})[1] == 0x00u, "IR receive reports no packet");
    const std::vector<uint8_t> id = session({0x00u, 0x9Fu, 0x00u, 0x00u, 0x00u});
    t.Expect(id[2] == 0x20u && id[3] == 0x40u && id[4] == 0x13u, "00h forwards to a 512K FLASH chip");
    session({0x00u, 0x06u});
    session({0x00u, 0x02u, 0x07u, 0x00u, 0x10u, 0x5Au});
    t.Expect(session({0x00u, 0x03u, 0x07u, 0x00u, 0x10u, 0x00u})[5] == 0x5Au, "savedata written through the prefix reads back");
    t.Expect(card.backup().Flush(error) && std::filesystem::file_size(dir / "ir.sav") == 0x80000u, "the save file is 512K");

    emugbds::inds::GameCard existing;
    existing.AttachRom(&rom);
    std::ofstream(dir / "small.sav", std::ios::binary) << std::string(0x40000u, 'Z');
    t.Expect(existing.LoadSave(dir / "small.sav", error) && existing.backup().data().size() == 0x40000u,
        "an existing IR save keeps its size");

    std::memcpy(&rom[0x0Cu], "TEST", 4u); // an ordinary cart: no prefix
    session({0x06u});
    t.Expect((session({0x05u, 0x00u})[1] & 0x02u) != 0u, "ordinary carts talk to the save chip directly");
}

void TestIndsSound(TestContext& t) {
    emugbds::inds::MemoryBus bus;
    auto& arm7 = bus.arm7();
    auto& sound = bus.io().sound();
    constexpr uint32_t kChannelCnt = 0x04000400u;
    constexpr uint32_t kPcm8 = 0u << 29;
    constexpr uint32_t kPcm16 = 1u << 29;
    constexpr uint32_t kAdpcm = 2u << 29;
    constexpr uint32_t kPsg = 3u << 29;
    constexpr uint32_t kLoop = 1u << 27;
    constexpr uint32_t kOneShot = 2u << 27;
    constexpr uint32_t kStart = 1u << 31;
    constexpr uint32_t kFullVolume = 0x7Fu;
    constexpr uint32_t kPanRight = 0x7Fu << 16;
    constexpr uint32_t kOutputCycles = 1023u; // one 32768 Hz output sample is ~1022.75 ARM7 cycles
    // Left outputs over `count` output samples, with runs of equal values merged.
    const auto run = [&](uint32_t count, bool right = false) {
        sound.ClearSamples();
        sound.Advance(count * kOutputCycles);
        std::vector<int16_t> changes;
        for (size_t i = right ? 1u : 0u; i < sound.samples().size(); i += 2u) {
            if (changes.empty() || changes.back() != sound.samples()[i]) {
                changes.push_back(sound.samples()[i]);
            }
        }
        return changes;
    };
    const auto channel = [&](uint32_t index, uint32_t source, uint16_t timer, uint16_t loop, uint32_t length, uint32_t control) {
        const uint32_t base = kChannelCnt + index * 0x10u;
        arm7.Write32(base + 4u, source);
        arm7.Write32(base + 8u, timer | (static_cast<uint32_t>(loop) << 16u));
        arm7.Write32(base + 0xCu, length);
        arm7.Write32(base, control);
    };
    const auto busy = [&](uint32_t index) { return (arm7.Read32(kChannelCnt + index * 0x10u) & kStart) != 0u; };

    arm7.Write16(0x04000500u, 0x807Fu); // SOUNDCNT: enabled, master volume 127
    arm7.Write16(0x04000504u, 0x200u);  // SOUNDBIAS midpoint
    t.Expect(arm7.Read16(0x04000500u) == 0x807Fu && arm7.Read16(0x04000504u) == 0x200u, "SOUNDCNT and SOUNDBIAS read back");

    // PCM16 0x4000 at full volume, panned left: GBATEK's bit widths give DAC level 0x300, i.e. 0x4000 out.
    for (uint32_t i = 0u; i < 8u; ++i) {
        arm7.Write16(0x02000000u + i * 2u, 0x4000u);
    }
    const uint16_t slow = static_cast<uint16_t>(0x10000u - 2048u); // 4096 ARM7 cycles per channel sample
    channel(0u, 0x02000000u, slow, 0u, 4u, kStart | kOneShot | kPcm16 | kFullVolume);
    t.Expect(arm7.Read32(kChannelCnt + 4u) == 0u, "SOUNDxSAD is write-only");
    t.Expect(busy(0u), "a started channel is busy");
    std::vector<int16_t> left = run(60u);
    t.Expect(left.size() == 3u && left[0] == 0 && left[1] == 0x4000 && left[2] == 0,
        "a one-shot PCM16 sound starts after its delay, plays its samples, then goes silent");
    t.Expect(!busy(0u), "a one-shot sound clears busy at its end");
    channel(0u, 0x02000000u, slow, 0u, 4u, kStart | kOneShot | kPcm16 | kFullVolume | kPanRight);
    t.Expect(run(60u, true) == std::vector<int16_t>({0, 0x4000, 0}) && run(1u) == std::vector<int16_t>({0}),
        "panning fully right moves the sound to the right speaker");

    // PCM8 loop: a byte NN plays as NN00h, and a looping sound stays busy.
    for (uint32_t i = 0u; i < 16u; ++i) {
        arm7.Write8(0x02000100u + i, 0x40u);
    }
    channel(1u, 0x02000100u, slow, 1u, 3u, kStart | kLoop | kPcm8 | kFullVolume);
    left = run(120u);
    t.Expect(left.size() == 2u && left[1] == 0x4000 && busy(1u), "a looping PCM8 sound keeps playing");
    arm7.Write32(kChannelCnt + 0x10u, kLoop | kPcm8 | kFullVolume); // clear start: stop
    t.Expect(!busy(1u) && run(4u) == std::vector<int16_t>({0}), "clearing the start bit stops a channel");

    // IMA-ADPCM: header PCM 4000h at index 88, then nibbles 0 and 8 (step 7FFFh, then 7462h).
    // 4000h + 7FFFh/8 = 4FFFh (DAC 0x200+319), then - 7462h/8 = 4173h (DAC 0x200+261).
    arm7.Write32(0x02000200u, 0x00584000u);
    arm7.Write32(0x02000204u, 0x00000080u);
    for (uint32_t i = 2u; i < 4u; ++i) {
        arm7.Write32(0x02000200u + i * 4u, 0u);
    }
    channel(2u, 0x02000200u, slow, 0u, 4u, kStart | kOneShot | kAdpcm | kFullVolume);
    left = run(80u);
    t.Expect(left.size() >= 3u && left[0] == 0 && left[1] == 319 * 64 && left[2] == 261 * 64,
        "ADPCM decodes with GBATEK's step table and index steps");
    arm7.Write32(kChannelCnt + 0x20u, 0u);

    // PSG 50% duty on channel 8: starts LOW, four LOW then four HIGH steps.
    channel(8u, 0u, slow, 0u, 0u, kStart | kPsg | (3u << 24) | kFullVolume);
    left = run(80u);
    t.Expect(left.size() >= 4u && left[0] == 0 && left[1] == -32768 && left[2] == 32704 && left[3] == -32768,
        "a PSG square wave alternates LOW and HIGH");
    arm7.Write32(kChannelCnt + 0x80u, 0u);
    channel(3u, 0u, slow, 0u, 0u, kStart | kPsg | kFullVolume);
    t.Expect(run(20u) == std::vector<int16_t>({0}), "channels 0-7 have no PSG");
    arm7.Write32(kChannelCnt + 0x30u, 0u);
    channel(14u, 0u, slow, 0u, 0u, kStart | kPsg | kFullVolume);
    left = run(20u);
    t.Expect(left.size() >= 2u && left[1] == -32768, "noise starts from X=7FFFh, whose first output is LOW");
    arm7.Write32(kChannelCnt + 0xE0u, 0u);

    // Capture 0 records the left mixer as PCM16, at channel 1's timer rate.
    channel(0u, 0x02000000u, slow, 1u, 3u, kStart | kLoop | kPcm16 | kFullVolume);
    arm7.Write32(0x04000418u, slow);         // SOUND1TMR doubles as the capture 0 timer
    arm7.Write32(0x04000510u, 0x02001000u);  // SNDCAP0DAD
    arm7.Write32(0x04000514u, 4u);           // SNDCAP0LEN: 4 words
    arm7.Write8(0x04000508u, 0x80u);         // start, left mixer, loop, PCM16
    t.Expect(arm7.Read32(0x04000514u) == 0u && arm7.Read32(0x04000510u) == 0x02001000u,
        "SNDCAPxDAD reads back, SNDCAPxLEN is write-only");
    run(120u);
    bool captured = false;
    for (uint32_t i = 0u; i < 8u; ++i) {
        captured = captured || arm7.Read16(0x02001000u + i * 2u) == 0x4000u;
    }
    t.Expect(captured && (arm7.Read8(0x04000508u) & 0x80u) != 0u, "capture writes the mixer output to memory and keeps looping");
    arm7.Write8(0x04000508u, 0x84u);         // restart as one-shot
    arm7.Write8(0x04000508u, 0x00u);
    arm7.Write8(0x04000508u, 0x84u);
    run(120u);
    t.Expect((arm7.Read8(0x04000508u) & 0x80u) == 0u, "a one-shot capture clears busy when its buffer is full");

    // Capture samples its source when its timer fires, not at the last output sample: a 512-cycle
    // capture of channel 0 (64-cycle period, so its 3-sample start delay ends at cycle 192) records
    // 4000h before the first output mix at cycle ~1023.
    arm7.Write8(0x04000508u, 0x00u);
    arm7.Write32(kChannelCnt, 0u);           // channel 0 silent for the last output mix before the capture
    sound.ClearSamples();
    sound.Advance(0x1000u);                  // line up just after an output sample
    for (uint32_t i = 0u; i < 4u; ++i) {
        arm7.Write32(0x02001000u + i * 4u, 0xFFFFFFFFu);
    }
    channel(0u, 0x02000000u, static_cast<uint16_t>(0x10000u - 32u), 1u, 3u, kStart | kLoop | kPcm16 | kFullVolume);
    arm7.Write32(0x04000418u, 0x10000u - 256u); // capture 0 period: 512 cycles
    arm7.Write8(0x04000508u, 0x82u);         // start, source channel 0, loop, PCM16
    sound.ClearSamples();
    sound.Advance(600u);
    (void)arm7.Read8(0x04000508u);           // a sound register access brings the unit up to date
    t.Expect(sound.samples().size() <= 2u && arm7.Read16(0x02001000u) == 0x4000u,
        "capture records its source at the capture event, before any output mix");
    arm7.Write8(0x04000508u, 0x00u);

    arm7.Write16(0x04000500u, 0x007Fu); // master enable off
    t.Expect(run(10u) == std::vector<int16_t>({0}), "SOUNDCNT master enable off silences the output");
}

void TestIndsSlot2Cartridge(TestContext& t) {
    const auto dir = MakeTempRoot() / "inds-slot2";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    std::vector<uint8_t> rom = BuildSyntheticGbaRom();
    std::memcpy(rom.data() + 0x400u, "SRAM_V113", 9u);
    WriteFile(dir / "slot2.gba", rom);
    std::string error;
    {
        emugbds::inds::MemoryBus bus;
        auto& arm9 = bus.arm9();
        auto& arm7 = bus.arm7();
        t.Expect(arm9.Read8(0x0A000000u) == 0xFFu, "an empty GBA slot's SRAM region reads FFh");
        t.Expect(bus.LoadSlot2Rom(dir / "slot2.gba", error), "a Slot-2 cartridge loads");
        t.Expect(arm9.Read8(0x08000000u) == rom[0] && arm7.Read8(0x08000000u) == 0u,
            "the ARM9 owns the GBA slot by default; the ARM7 reads 00h");
        arm9.Write8(0x0A000010u, 0x42u);
        t.Expect(arm9.Read8(0x0A010010u) == 0x42u && arm9.Read16(0x0A000010u) == 0x4242u,
            "Slot-2 SRAM repeats every 64 KiB and fills both bytes of a halfword read");
        arm9.Write16(0x04000204u, 0x0080u); // EXMEMCNT: the GBA slot goes to the ARM7
        t.Expect(arm7.Read8(0x08000000u) == rom[0] && arm7.Read8(0x0A000010u) == 0x42u && arm9.Read8(0x0A000010u) == 0u,
            "EXMEMCNT bit 7 hands the GBA slot to the ARM7");
        t.Expect(bus.slot2_backup().dirty() && bus.slot2_backup().Flush(error) &&
            std::filesystem::file_size(dir / "slot2.sav") == 0x8000u, "the cartridge's SRAM saves to <gba rom>.sav");
    }
    emugbds::inds::MemoryBus bus;
    t.Expect(bus.LoadSlot2Rom(dir / "slot2.gba", error) && bus.arm9().Read8(0x0A000010u) == 0x42u,
        "the GBA save file loads with the Slot-2 cartridge");
}

void TestIndsGeometryAndWifiStubs(TestContext& t) {
    emugbds::inds::MemoryBus bus;
    auto& arm9 = bus.arm9();
    auto& arm7 = bus.arm7();
    t.Expect((arm9.Read32(0x04000600u) & 0x0E000000u) == 0x06000000u, "GXSTAT: FIFO empty, engine idle");
    arm9.Write32(0x04000600u, 2u << 30); // FIFO IRQ when empty
    t.Expect((arm9.Read32(0x04000214u) & (1u << 21)) != 0u, "the geometry FIFO IRQ follows its (always true) condition");
    arm9.Write32(0x04000214u, 1u << 21);
    t.Expect((arm9.Read32(0x04000214u) & (1u << 21)) != 0u, "acknowledging a level IRQ while its condition holds has no effect");

    t.Expect(arm7.Read16(0x04808000u) == 0x1440u, "W_ID reads the DS wifi chip ID");
    arm7.Write16(0x04808158u, 0x6000u); // BB read register 0
    t.Expect(arm7.Read16(0x0480815Cu) == 0x6Du && arm7.Read16(0x0480815Eu) == 0u, "baseband chip ID, never busy");
    arm7.Write16(0x0480815Au, 0x42u);
    arm7.Write16(0x04808158u, 0x5013u); // BB write register 13h
    arm7.Write16(0x04808158u, 0x6013u);
    t.Expect(arm7.Read16(0x0480815Cu) == 0x42u, "baseband registers read back");
    arm7.Write16(0x04804010u, 0xBEEFu);
    arm7.Write8(0x04804010u, 0x11u);
    t.Expect(arm7.Read16(0x0480C010u) == 0xBEEFu, "wifi RAM mirrors at 480C000h and ignores STRB");
}

void TestIndsMathUnit(TestContext& t) {
    emugbds::inds::MemoryBus bus;
    auto& arm9 = bus.arm9();
    auto result64 = [&](uint32_t address) {
        return static_cast<uint64_t>(arm9.Read32(address)) | (static_cast<uint64_t>(arm9.Read32(address + 4u)) << 32u);
    };
    arm9.Write16(0x04000280u, 0u); // 32/32
    arm9.Write32(0x04000290u, 7u);
    arm9.Write32(0x04000298u, static_cast<uint32_t>(-2));
    t.Expect(result64(0x040002A0u) == static_cast<uint64_t>(-3) && result64(0x040002A8u) == 1u,
        "32-bit signed divide sign-extends quotient and remainder");
    arm9.Write32(0x04000290u, 5u);
    arm9.Write32(0x04000298u, 0u);
    t.Expect((arm9.Read16(0x04000280u) & 0x4000u) != 0u, "divide by zero sets DIVCNT bit 14");
    t.Expect(result64(0x040002A0u) == 0x00000000FFFFFFFFull && result64(0x040002A8u) == 5u,
        "32-bit divide by zero gives -1 with the upper half inverted and REMAIN=NUMER");
    arm9.Write16(0x04000280u, 2u); // 64/64
    arm9.Write32(0x04000290u, 0u);
    arm9.Write32(0x04000294u, 0x10u); // 10_0000_0000h
    arm9.Write32(0x04000298u, 0x100u);
    arm9.Write32(0x0400029Cu, 0u);
    t.Expect(result64(0x040002A0u) == 0x0000000010000000ull && (arm9.Read16(0x04000280u) & 0x4000u) == 0u,
        "64-bit divide uses both halves and clears the DIV0 flag");
    arm9.Write16(0x040002B0u, 1u); // 64-bit sqrt
    arm9.Write32(0x040002B8u, 0u);
    arm9.Write32(0x040002BCu, 0x100u); // 2^40
    t.Expect(arm9.Read32(0x040002B4u) == (1u << 20), "64-bit square root");
    arm9.Write16(0x040002B0u, 0u); // 32-bit mode ignores the upper word
    arm9.Write32(0x040002B8u, 99u);
    t.Expect(arm9.Read32(0x040002B4u) == 9u, "32-bit square root rounds down and ignores the upper word");
}

void TestIndsRtc(TestContext& t) {
    emugbds::inds::MemoryBus bus;
    auto& arm7 = bus.arm7();
    constexpr uint16_t kClockSelectOut = 0x0060u; // SCK and CS driven by the CPU
    auto write_lines = [&](uint16_t lines) { arm7.Write16(0x04000138u, lines); };
    auto send_byte = [&](uint8_t byte) {
        for (int bit = 0; bit < 8; ++bit) {
            const uint16_t data = static_cast<uint16_t>((byte >> bit) & 1u);
            write_lines(static_cast<uint16_t>(kClockSelectOut | 0x10u | 0x4u | data));       // SCK low
            write_lines(static_cast<uint16_t>(kClockSelectOut | 0x10u | 0x4u | 0x2u | data)); // SCK high
        }
    };
    auto receive_byte = [&]() {
        uint8_t byte = 0u;
        for (int bit = 0; bit < 8; ++bit) {
            write_lines(kClockSelectOut | 0x4u);
            write_lines(kClockSelectOut | 0x4u | 0x2u);
            byte = static_cast<uint8_t>(byte | ((arm7.Read16(0x04000138u) & 1u) << bit));
        }
        return byte;
    };
    auto begin = [&](uint8_t command) {
        write_lines(kClockSelectOut | 0x10u | 0x2u); // CS low, SCK high
        write_lines(kClockSelectOut | 0x10u | 0x6u); // CS high
        send_byte(command);
    };
    auto end = [&]() { write_lines(kClockSelectOut | 0x10u | 0x2u); };

    begin(0x86u); // read status 1 (LSB-first command)
    t.Expect(receive_byte() == 0x02u, "RTC status 1 reads 24-hour mode with no power-off flag");
    end();
    begin(0x76u); // write free register
    send_byte(0x5Au);
    end();
    begin(0xF6u);
    t.Expect(receive_byte() == 0x5Au, "RTC free register reads back what was written");
    end();
    begin(0x6Fu); // MSB-first form of F6h
    t.Expect(receive_byte() == 0x5Au, "RTC accepts MSB-first commands");
    end();
    begin(0xA6u); // read date and time
    const uint8_t year = receive_byte();
    const uint8_t month = receive_byte();
    const uint8_t day = receive_byte();
    end();
    auto valid_bcd = [](uint8_t value, uint8_t low, uint8_t high) {
        return (value & 0x0Fu) <= 9u && value >= low && value <= high;
    };
    t.Expect(valid_bcd(year, 0x00u, 0x99u) && valid_bcd(month, 0x01u, 0x12u) && valid_bcd(day, 0x01u, 0x31u),
        "RTC date reads as valid BCD");
}

// Builds a direct-boot ROM: ARM9 code at ROM 400h -> 02000000h, ARM7 code at ROM 800h -> 02380000h.
std::vector<uint8_t> BuildDualCpuNdsRom(const std::vector<uint32_t>& arm9, const std::vector<uint32_t>& arm7) {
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

bool BootSyntheticDs(TestContext& t, emugbds::inds::Core& core, const std::filesystem::path& rom_path) {
    std::string error;
    const bool ok = core.Configure(std::nullopt, std::nullopt, std::nullopt, emugbds::core::DsBootMode::Direct, false, error) &&
        core.Initialize(error) && core.LoadPrimaryRom(rom_path, error);
    t.Expect(ok, "synthetic DS ROM direct-boots");
    return ok;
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
    // Test IntrWait(0, 0x10) with bit 4 pre-set in [DTCM+3FF8h]: must return immediately and clear bit 4.
    emit9(EncodeMovImm(1u, 0x10u));
    emit9(EncodeStrReg(1u, 4u, 0u));              // [DTCM+3FF8h] = 0x10
    emit9(EncodeMovImm(0u, 0u));                  // r0 = 0 (no discard)
    emit9(encode_nds_swi(0x04u));                 // IntrWait(0, 0x10)
    emit9(EncodeLdrReg(0u, 4u, 0u));              // r0 = [DTCM+3FF8h] (expect 0)
    emit9(EncodeStrReg(0u, 5u, 0x0Cu));
    emit9(EncodeMovImm(0u, 0x99u));
    emit9(EncodeStrReg(0u, 5u, 0x10u));           // done marker
    emit9(spin);

    // ARM9 IRQ handler at 0x020000B0 (r0 = 0x04000000 on entry from built-in BIOS):
    uint32_t h9 = 0xB0u;
    const auto emit_h9 = [&](uint32_t w) { a9(h9, w); h9 += 4u; };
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
    t.Expect(read32(0x0202000Cu) == 0u, "ARM9 IntrWait(0, mask) cleared pre-set check bit and returned");

    t.Expect(read32(0x0202010Cu) == 0x77u, "ARM7 completed IRQ + VBlankIntrWait without BIOS files");
    t.Expect(read32(0x02020104u) == 0u, "ARM7 VBlankIntrWait cleared [0380FFF8h] check bit");
    t.Expect(read32(0x02020108u) >= 2u, "ARM7 VBlankIntrWait discarded old flag and waited for a new VBlank");
    std::filesystem::remove_all(dir);
}

void TestSaveStates(TestContext& t) {
    const auto dir = MakeTempRoot() / "save-states";
    std::filesystem::create_directories(dir);
    const uint32_t add_r0 = 0xE2800001u; // ADD r0, r0, #1, then a branch back to it: r0 counts
    std::string error;

    // The stream itself: a range check that fails rolls the values back; a damaged file is refused.
    {
        using emugbds::core::StateStream;
        uint32_t value = 50u;
        const auto sync = [&](StateStream& stream) {
            stream.Value(value);
            stream.Require(value < 10u);
        };
        std::vector<uint8_t> bad;
        StateStream::Save(sync, bad);
        value = 5u;
        t.Expect(!StateStream::Load(sync, bad, error) && value == 5u && error.find("out of range") != std::string::npos,
            "a value out of range is refused and rolled back");
        std::vector<uint8_t> good;
        StateStream::Save(sync, good);
        value = 7u;
        std::vector<uint8_t> damaged = good;
        damaged[damaged.size() / 2u] ^= 0x40u;
        t.Expect(!StateStream::Load(sync, damaged, error) && value == 7u && error.find("damaged") != std::string::npos,
            "a damaged state file is refused before anything changes");
        t.Expect(StateStream::Load(sync, good, error) && value == 5u, "an intact state loads");
    }

    // GBA: save, run on, load, and the same frames give the same machine again.
    std::vector<uint8_t> rom = BuildSyntheticGbaRom();
    WriteLe32(rom, 0x00, add_r0);
    WriteLe32(rom, 0x04, EncodeBranchRelativeWords(-3));
    WriteFile(dir / "count.gba", rom);
    emugbds::ingba::Core gba;
    t.Expect(gba.Initialize(error) && gba.LoadRom(dir / "count.gba", error), "the counting GBA ROM loads");
    std::vector<uint8_t> state;
    t.Expect(!gba.LoadState(state, error), "an empty state is refused");
    gba.RunFrame(error);
    gba.RunFrame(error);
    t.Expect(gba.SaveState(state, error) && !state.empty(), "a GBA state is saved");
    const uint32_t saved = gba.cpu().r[0];
    for (int i = 0; i < 3; ++i) {
        gba.RunFrame(error);
    }
    const uint32_t later = gba.cpu().r[0];
    const uint64_t later_frame = gba.frame_counter();
    t.Expect(later != saved, "the GBA counter advances");
    t.Expect(gba.LoadState(state, error) && gba.cpu().r[0] == saved, "loading a GBA state rewinds the machine");
    for (int i = 0; i < 3; ++i) {
        gba.RunFrame(error);
    }
    t.Expect(gba.cpu().r[0] == later && gba.frame_counter() == later_frame, "the same frames replay identically");
    std::vector<uint8_t> truncated(state.begin(), state.end() - 16);
    t.Expect(!gba.LoadState(truncated, error) && gba.cpu().r[0] == later, "a truncated state fails and changes nothing");

    rom[0x10] = 0x5Au; // another game
    WriteFile(dir / "other.gba", rom);
    emugbds::ingba::Core other;
    t.Expect(other.Initialize(error) && other.LoadRom(dir / "other.gba", error), "a second GBA ROM loads");
    error.clear();
    t.Expect(!other.LoadState(state, error) && error.find("different game") != std::string::npos,
        "a state from another game is refused");

    // DS: the ARM9 counts, the ARM7 spins.
    WriteFile(dir / "count.nds", BuildDualCpuNdsRom({add_r0, EncodeBranchRelativeWords(-3)}, {EncodeBranchRelativeWords(-2)}));
    emugbds::inds::Core ds;
    if (!BootSyntheticDs(t, ds, dir / "count.nds")) {
        return;
    }
    ds.RunFrame(error);
    t.Expect(ds.SaveState(state, error), "a DS state is saved");
    const uint32_t ds_saved = ds.arm9().r[0];
    for (int i = 0; i < 3; ++i) {
        ds.RunFrame(error);
    }
    const uint32_t ds_later = ds.arm9().r[0];
    t.Expect(ds_later != ds_saved, "the DS counter advances");
    t.Expect(ds.LoadState(state, error) && ds.arm9().r[0] == ds_saved, "loading a DS state rewinds the machine");
    for (int i = 0; i < 3; ++i) {
        ds.RunFrame(error);
    }
    t.Expect(ds.arm9().r[0] == ds_later, "the same DS frames replay identically");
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
    t.Expect((arm7.Read16(0x04000136u) & 0x40u) != 0u && convert(0xD1u) == 0u, "lifting the pen reads as up and 0");
}

// Two windows on one save: the second is refused until the first lets go, and keeps writes in memory.
void TestSaveOwnership(TestContext& t) {
    const std::filesystem::path folder = std::filesystem::temp_directory_path() / "emugbds_save_lock_test";
    std::filesystem::create_directories(folder);
    const std::filesystem::path lock = folder / "game.sav.lock";
    emugbds::core::FileLock first;
    emugbds::core::FileLock second;
    t.Expect(first.Acquire(lock), "the first window gets the save");
#ifdef _WIN32
    t.Expect(!second.Acquire(lock), "the second window does not");
#endif
    first.Release();
    t.Expect(second.Acquire(lock), "it does once the first lets go");
    second.Release();
    t.Expect(!std::filesystem::exists(lock), "no lock file stays behind");

    const std::filesystem::path save = folder / "game.sav";
    std::filesystem::remove(save);
    emugbds::inds::GameCard card;
    std::string error;
    t.Expect(card.LoadSave(save, error), "a card opens its save");
    card.backup().AssumeFlash(512u * 1024u);
    card.backup().DetachFile();
    t.Expect(card.backup().Flush(error) && !std::filesystem::exists(save), "a detached save never writes the file");
    std::filesystem::remove_all(folder);
}

// A second window with firmware and Slot-2 saves in memory loads existing saves and never creates or changes them.
void TestFirmwareAndSlot2SaveInMemory(TestContext& t) {
    const std::filesystem::path dir = MakeTempRoot() / "save-in-memory";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);

    const auto firmware = dir / "firmware.bin";
    const auto firmware_sav = dir / "firmware.sav";
    const auto slot2 = dir / "slot2.gba";
    const auto slot2_sav = dir / "slot2.sav";
    const auto nds = dir / "writer.nds";

    std::vector<uint8_t> fw_image(0x40000u, 0u);
    WriteFile(firmware, fw_image);
    std::vector<uint8_t> gba_rom = BuildSyntheticGbaRom();
    std::memcpy(gba_rom.data() + 0x400u, "SRAM_V113", 9u);
    WriteFile(slot2, gba_rom);

    // ARM9 writes 42h to Slot-2 SRAM 0A000010h; ARM7 writes 5Ah to firmware offset 000100h over SPI.
    const uint32_t spin = EncodeBranchRelativeWords(-2);
    const std::vector<uint32_t> arm9 = {
        EncodeLdrLiteralAt(0u, 0x00u, 0x10u), // r0 = 0x0A000010
        EncodeMovImm(1u, 0x42u),
        0xE5C01000u,                          // STRB r1, [r0]
        spin,
        0x0A000010u,
    };
    std::vector<uint32_t> arm7(3u, 0u);
    const auto emit_spi = [&](uint32_t cnt_reg, uint8_t byte) {
        arm7.push_back(EncodeStrhImm(cnt_reg, 0u, 0u)); // SPICNT
        arm7.push_back(EncodeMovImm(3u, byte));
        arm7.push_back(EncodeStrhImm(3u, 0u, 2u));      // SPIDATA
    };
    emit_spi(2u, 0x06u); // WREN
    emit_spi(1u, 0x0Au); // PW at 000100h
    emit_spi(1u, 0x00u);
    emit_spi(1u, 0x01u);
    emit_spi(1u, 0x00u);
    emit_spi(2u, 0x5Au);
    arm7.push_back(spin);
    const uint32_t pool = static_cast<uint32_t>(arm7.size() * 4u);
    arm7[0] = EncodeLdrLiteralAt(0u, 0x00u, pool + 0u);
    arm7[1] = EncodeLdrLiteralAt(1u, 0x04u, pool + 4u);
    arm7[2] = EncodeLdrLiteralAt(2u, 0x08u, pool + 8u);
    arm7.push_back(0x040001C0u);
    arm7.push_back(0x8900u); // enable, firmware, hold
    arm7.push_back(0x8100u); // enable, firmware, release
    WriteFile(nds, BuildDualCpuNdsRom(arm9, arm7));

    auto boot_core = [&](emugbds::inds::Core& core, bool in_memory, std::string& error) {
        core.set_firmware_save_in_memory(in_memory);
        core.set_slot2_save_in_memory(in_memory);
        return core.Configure(std::nullopt, std::nullopt, firmware, emugbds::core::DsBootMode::Direct, false, error) &&
            core.Initialize(error) && core.LoadSlot2Rom(slot2, error) && core.LoadPrimaryRom(nds, error);
    };

    std::string error;
    {
        // No save files yet: in-memory mode still updates RAM, but FlushSave creates neither file.
        emugbds::inds::Core core;
        t.Expect(boot_core(core, true, error) && core.RunFrame(error), "in-memory core runs with no existing saves");
        t.Expect(core.memory().firmware_image()[0x100u] == 0x5Au && core.memory().slot2_backup().data()[0x10u] == 0x42u,
            "firmware and Slot-2 writes still take effect in memory");
        t.Expect(core.FlushSave(error) && !std::filesystem::exists(firmware_sav) && !std::filesystem::exists(slot2_sav),
            "FlushSave creates neither firmware.sav nor slot2.sav when kept in memory");
    }
    {
        // Existing save files: in-memory mode loads them, but FlushSave leaves both files unchanged.
        std::vector<uint8_t> existing_fw = fw_image;
        existing_fw[0x100u] = 0x77u;
        WriteFile(firmware_sav, existing_fw);
        std::vector<uint8_t> existing_slot2(0x8000u, 0xFFu);
        existing_slot2[0x10u] = 0x33u;
        WriteFile(slot2_sav, existing_slot2);

        emugbds::inds::Core core;
        t.Expect(boot_core(core, true, error), "in-memory core loads existing saves");
        t.Expect(core.memory().firmware_image()[0x100u] == 0x77u && core.memory().slot2_backup().data()[0x10u] == 0x33u,
            "existing firmware.sav and slot2.sav still load in memory-only mode");
        t.Expect(core.RunFrame(error) && core.FlushSave(error), "in-memory core runs and flushes cleanly");

        std::vector<uint8_t> fw_disk;
        std::vector<uint8_t> slot2_disk;
        t.Expect(emugbds::core::ReadWholeFile(firmware_sav, fw_disk, error) && fw_disk[0x100u] == 0x77u,
            "FlushSave leaves existing firmware.sav unchanged when kept in memory");
        t.Expect(emugbds::core::ReadWholeFile(slot2_sav, slot2_disk, error) && slot2_disk[0x10u] == 0x33u,
            "FlushSave leaves existing slot2.sav unchanged when kept in memory");
    }
    {
        // Owner window (in-memory false): FlushSave writes both save files as usual.
        emugbds::inds::Core core;
        t.Expect(boot_core(core, false, error) && core.RunFrame(error) && core.FlushSave(error),
            "owner core runs and flushes both saves");
        std::vector<uint8_t> fw_disk;
        std::vector<uint8_t> slot2_disk;
        t.Expect(emugbds::core::ReadWholeFile(firmware_sav, fw_disk, error) && fw_disk[0x100u] == 0x5Au,
            "owner FlushSave writes firmware.sav");
        t.Expect(emugbds::core::ReadWholeFile(slot2_sav, slot2_disk, error) && slot2_disk[0x10u] == 0x42u,
            "owner FlushSave writes slot2.sav");
    }
    std::filesystem::remove_all(dir);
}

// Two consoles on one in-process link: frames reach the other, directed frames get their ACK.
void TestIndsWifiLink(TestContext& t) {
    using emugbds::inds::MacAddress;
    using emugbds::inds::Wifi;
    using emugbds::inds::WifiPacket;
    struct Hub {
        std::array<std::vector<WifiPacket>, 2> inbox{};
        std::array<MacAddress, 2> macs{};
        std::array<bool, 2> present{};
    } hub;
    struct Endpoint final : emugbds::inds::WifiLink {
        Hub* hub = nullptr;
        size_t self = 0;
        void Exchange(const MacAddress& mac, std::vector<WifiPacket>& sent, std::vector<WifiPacket>& received,
                      std::vector<MacAddress>& peers) override {
            hub->macs[self] = mac;
            hub->present[self] = true;
            const size_t other = 1u - self;
            hub->inbox[other].insert(hub->inbox[other].end(), sent.begin(), sent.end());
            received = std::move(hub->inbox[self]);
            hub->inbox[self].clear();
            peers.clear();
            if (hub->present[other]) {
                peers.push_back(hub->macs[other]);
            }
        }
        void Leave() override { hub->present[self] = false; }
    };
    std::array<Wifi, 2> consoles;
    std::array<Endpoint, 2> links;
    for (size_t i = 0u; i < 2u; ++i) {
        links[i].hub = &hub;
        links[i].self = i;
        consoles[i].Reset();
        consoles[i].set_link(&links[i]);
    }
    const auto w16 = [&](Wifi& wifi, uint32_t offset, uint16_t value) {
        const bool high = (offset & 2u) != 0u;
        wifi.WriteWord(offset & ~3u, static_cast<uint32_t>(value) << (high ? 16u : 0u), high ? 0xFFFF0000u : 0x0000FFFFu);
    };
    const auto r16 = [&](Wifi& wifi, uint32_t offset) {
        return static_cast<uint16_t>(wifi.ReadWord(offset & ~3u) >> ((offset & 2u) != 0u ? 16u : 0u));
    };
    const auto run = [&](uint32_t us) { // both consoles side by side, in small steps
        for (uint32_t done = 0u; done < us; done += 32u) {
            consoles[0].Advance(32u * 34u);
            consoles[1].Advance(32u * 34u);
        }
    };
    for (size_t i = 0u; i < 2u; ++i) {
        Wifi& wifi = consoles[i];
        w16(wifi, 0x8018u, 0x0900u);                         // MAC 00:09:BF:00:00:0n
        w16(wifi, 0x801Au, 0x00BFu);
        w16(wifi, 0x801Cu, static_cast<uint16_t>((i + 1u) << 8u));
        w16(wifi, 0x8036u, 0u);
        w16(wifi, 0x8040u, 0x8000u);                         // powered at once
        w16(wifi, 0x8004u, 1u);
        w16(wifi, 0x8050u, 0x4C00u);
        w16(wifi, 0x8052u, 0x5F60u);
        w16(wifi, 0x8056u, 0x0600u);
        w16(wifi, 0x805Au, 0x0600u);
        w16(wifi, 0x80D0u, 0x0401u);
        w16(wifi, 0x8030u, 0x8001u);
    }
    run(600u); // both join the air
    const auto send = [&](const std::array<uint8_t, 6>& to) {
        Wifi& wifi = consoles[0];
        const uint16_t header[6] = {0u, 0u, 0u, 0u, 0x0014u, 32u};
        for (uint32_t i = 0u; i < 6u; ++i) {
            w16(wifi, 0x4000u + i * 2u, header[i]);
        }
        std::array<uint8_t, 28> ieee{0x08, 0x00, 0, 0};
        std::copy(to.begin(), to.end(), ieee.begin() + 4);
        for (uint32_t i = 0u; i < 28u; i += 2u) {
            w16(wifi, 0x400Cu + i, static_cast<uint16_t>(ieee[i] | (ieee[i + 1u] << 8u)));
        }
        w16(wifi, 0x802Cu, 0x0701u);
        w16(wifi, 0x80A0u, 0x8000u);
        w16(wifi, 0x80AEu, 0x0001u);
        run(1500u);
    };
    send({0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF});
    t.Expect(r16(consoles[1], 0x8054u) != 0x0600u, "a broadcast reaches the other console");
    const uint16_t after_broadcast = r16(consoles[1], 0x8054u);
    send({0x00, 0x09, 0xBF, 0x00, 0x00, 0x02});
    t.Expect(r16(consoles[0], 0x4000u) == 0x0001u && r16(consoles[0], 0x81C0u) == 0u,
        "a frame to the other console is ACKed");
    t.Expect(r16(consoles[1], 0x8054u) != after_broadcast, "and arrives there");
    send({0x00, 0x09, 0xBF, 0x00, 0x00, 0x07});
    t.Expect(r16(consoles[0], 0x4000u) == 0x0003u, "a frame to a console that is not there fails");

    // Multiplay: console 0 sends a CMD naming slave 1; console 1 (W_AID_LOW = 1) answers from REPLY1.
    const auto put = [&](Wifi& wifi, uint32_t at, std::initializer_list<uint16_t> halves) {
        for (const uint16_t half : halves) {
            w16(wifi, at, half);
            at += 2u;
        }
    };
    put(consoles[0], 0x4200u, {0u, 0u, 0u, 0u, 0x0014u, 34u,                 // TX header: 2 Mbit/s, 30 bytes + FCS
                               0x0228u, 0u, 0x0903u, 0x00BFu, 0x0000u,       // CMD to 03:09:BF:00:00:00
                               0u, 0u, 0u, 0u, 0u, 0u, 0u, 0x03E6u, 0x0002u, 0x1100u});
    put(consoles[1], 0x4400u, {0u, 0u, 0u, 0u, 0x0014u, 32u,                 // the reply, to the host's MAC
                               0x0118u, 0u, 0x0900u, 0x00BFu, 0x0100u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0x0000u, 0x0000u});
    w16(consoles[1], 0x8028u, 1u);
    w16(consoles[1], 0x8094u, 0x8200u);
    const uint16_t slave_rx = r16(consoles[1], 0x8054u);
    w16(consoles[0], 0x8010u, 0xFFFFu);
    w16(consoles[0], 0x8118u, 1000u);                    // W_CMD_COUNT running
    w16(consoles[0], 0x80EEu, 1u);
    w16(consoles[0], 0x8090u, 0x8100u);
    w16(consoles[0], 0x80AEu, 0x0002u);
    run(3000u);
    t.Expect(r16(consoles[0], 0x4200u) == 0x0001u && (r16(consoles[0], 0x8010u) & 0x1000u) != 0u,
        "the host's CMD ends with every slave replied, and IRQ12");
    t.Expect((r16(consoles[1], 0x4404u) & 0xFFu) == 1u && r16(consoles[1], 0x8098u) == 0x8200u,
        "the slave sent REPLY1 (moved to REPLY2, TXHDR[4] counted)");
    t.Expect(((r16(consoles[1], 0x8054u) - slave_rx) & 0x0FFFu) == 42u,
        "the slave heard the CMD once, then the CMD ACK");
    // W_CMD_COUNT running out at any moment (also while the CMD ACK is on the air) ends the CMD once.
    bool single_ack = true;
    for (uint16_t count = 30u; count <= 120u; ++count) {
        w16(consoles[0], 0x4000u, 0xABCDu); // nothing writes here
        w16(consoles[1], 0x8094u, 0x8200u);
        w16(consoles[0], 0x8118u, count);
        w16(consoles[0], 0x8090u, 0x8100u);
        w16(consoles[0], 0x80AEu, 0x0002u);
        run(2500u);
        single_ack = single_ack && r16(consoles[0], 0x4000u) == 0xABCDu && (r16(consoles[0], 0x8090u) & 0x8000u) == 0u;
    }
    t.Expect(single_ack, "a CMD gets one CMD ACK, however its time runs out");

    // Sequence numbers (GBATEK "DS Wifi Multiplay Master/Slave"): the CMD and its ACK use one each,
    // and a reply from REPLY2 carries W_TX_SEQNO.
    const uint16_t host_sequence = r16(consoles[0], 0x8210u);
    w16(consoles[1], 0x8094u, 0x8200u);
    w16(consoles[0], 0x8118u, 1000u);
    w16(consoles[0], 0x8090u, 0x8100u);
    w16(consoles[0], 0x80AEu, 0x0002u);
    run(3000u);
    t.Expect(r16(consoles[0], 0x8210u) == ((host_sequence + 2u) & 0x0FFFu), "the CMD and its ACK advance W_TX_SEQNO by two");
    t.Expect(r16(consoles[1], 0x4400u + 12u + 22u) == static_cast<uint16_t>(r16(consoles[1], 0x8210u) << 4u),
        "a reply carries W_TX_SEQNO");

    // Channels: with the firmware's table, a frame only reaches a console tuned to the same channel.
    std::vector<uint8_t> firmware(0x200u, 0u);
    firmware[0x40u] = 2u;
    const auto table_entry = [&](uint32_t at, uint32_t value) {
        firmware[at] = static_cast<uint8_t>(value);
        firmware[at + 1u] = static_cast<uint8_t>(value >> 8u);
        firmware[at + 2u] = static_cast<uint8_t>(value >> 16u);
    };
    for (uint32_t ch = 0u; ch < 14u; ++ch) {
        table_entry(0xF2u + ch * 6u, (5u << 18u) | (0x1000u + ch));
        table_entry(0xF5u + ch * 6u, (6u << 18u) | (0x2000u + ch));
    }
    const auto tune = [&](Wifi& wifi, uint32_t channel) {
        for (const uint32_t index : {5u, 6u}) {
            w16(wifi, 0x817Eu, static_cast<uint16_t>((index == 5u ? 0x1000u : 0x2000u) + channel - 1u));
            w16(wifi, 0x817Cu, static_cast<uint16_t>(index << 2u));
        }
    };
    for (Wifi& wifi : consoles) {
        t.Expect(wifi.Channel() == 0u, "no table: the channel is unknown");
        wifi.LoadChannelTable(firmware);
    }
    tune(consoles[0], 1u);
    tune(consoles[1], 7u);
    t.Expect(consoles[0].Channel() == 1u && consoles[1].Channel() == 7u, "the channel reads back from RF[5] and RF[6]");
    uint16_t heard = r16(consoles[1], 0x8054u);
    w16(consoles[1], 0x805Au, heard); // the RX buffer read to the end: room for what follows
    send({0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF});
    t.Expect(r16(consoles[1], 0x8054u) == heard, "a frame on another channel is not heard");
    tune(consoles[1], 1u);
    send({0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF});
    t.Expect(r16(consoles[1], 0x8054u) != heard, "a frame on the same channel is");
    consoles[0].LoadChannelTable(std::vector<uint8_t>(0x200u, 0u));
    t.Expect(consoles[0].Channel() == 0u, "a blank table leaves the channel unknown");
}

// Wifi hardware (GBATEK "DS Wifi"): IRQs, transmits, the RX buffer, timers, power.
void TestIndsWifi(TestContext& t) {
    emugbds::inds::Wifi wifi;
    wifi.Reset();
    constexpr uint32_t kRegs = 0x8000u; // 4808000h
    const auto w16 = [&](uint32_t offset, uint16_t value) {
        const bool high = (offset & 2u) != 0u;
        wifi.WriteWord(offset & ~3u, static_cast<uint32_t>(value) << (high ? 16u : 0u), high ? 0xFFFF0000u : 0x0000FFFFu);
    };
    const auto r16 = [&](uint32_t offset) {
        return static_cast<uint16_t>(wifi.ReadWord(offset & ~3u) >> ((offset & 2u) != 0u ? 16u : 0u));
    };
    const auto reg = [&](uint32_t r) { return kRegs + r; };
    const auto microseconds = [&](uint32_t us) { wifi.Advance(us * 34u); };
    t.Expect(r16(reg(0x000u)) == 0x1440u && r16(reg(0x03Cu)) == 0x0200u && r16(reg(0x052u)) == 0x4800u,
        "wifi registers start at their power-on values");
    const uint16_t random1 = r16(reg(0x044u));
    microseconds(10u);
    const uint16_t random2 = r16(reg(0x044u));
    t.Expect(random2 <= 0x7FFu && random1 != r16(reg(0x044u)), "W_RANDOM is an 11-bit value that keeps changing");

    // IRQs reach IF.Bit24 only when (W_IF AND W_IE) turns non-zero.
    w16(reg(0x012u), 0x4000u);
    w16(reg(0x21Cu), 0x4000u);
    t.Expect(wifi.ConsumeIrq() && !wifi.ConsumeIrq(), "a wifi IRQ is raised once");
    w16(reg(0x21Cu), 0x4000u);
    t.Expect(!wifi.ConsumeIrq(), "no new IRQ while (W_IF AND W_IE) stays non-zero");
    w16(reg(0x010u), 0x4000u);
    w16(reg(0x21Cu), 0x4000u);
    t.Expect(wifi.ConsumeIrq(), "after acknowledging, the next one is raised again");
    w16(reg(0x010u), 0xFFFFu);
    w16(reg(0x012u), 0u);

    // Power up: a queued enable completes with IRQ11.
    w16(reg(0x036u), 0u);
    w16(reg(0x004u), 1u);
    w16(reg(0x03Cu), 2u);
    microseconds(1100u);
    t.Expect((r16(reg(0x03Cu)) & 0x0200u) == 0u && (r16(reg(0x010u)) & 0x0800u) != 0u, "power-up ends with the wakeup IRQ");
    w16(reg(0x010u), 0xFFFFu);

    // A broadcast from LOC1: 2 Mbit/s, 24-byte IEEE header + 4-byte body + FCS = 32 bytes.
    const auto frame_at = [&](uint32_t address, uint8_t first_address_byte) {
        const uint16_t header[6] = {0u, 0u, 0u, 0u, 0x0014u, 32u};
        for (uint32_t i = 0u; i < 6u; ++i) {
            w16(0x4000u + address + i * 2u, header[i]);
        }
        const uint8_t ieee[28] = {0x08, 0x00, 0, 0, first_address_byte, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
                                  0x00, 0x09, 0xBF, 1, 2, 3, 0x00, 0x09, 0xBF, 1, 2, 3, 0, 0, 0xDE, 0xAD, 0xBE, 0xEF};
        for (uint32_t i = 0u; i < 28u; i += 2u) {
            w16(0x4000u + address + 12u + i, static_cast<uint16_t>(ieee[i] | (ieee[i + 1u] << 8u)));
        }
    };
    frame_at(0x000u, 0xFFu);
    w16(reg(0x02Cu), 0x0707u);
    w16(reg(0x0A0u), 0x8000u);       // LOC1 = halfword 0, requested
    w16(reg(0x0AEu), 0x0001u);       // W_TXREQ_SET LOC1
    t.Expect((r16(reg(0x0B6u)) & 1u) != 0u, "W_TXBUSY shows LOC1 while it is sent");
    microseconds(400u);               // 192 us preamble + 128 us data
    t.Expect((r16(reg(0x010u)) & 0x0082u) == 0x0082u, "a transmit raises TX start and TX done");
    t.Expect(r16(0x4000u) == 0x0001u && (r16(reg(0x0A0u)) & 0x8000u) == 0u && r16(reg(0x0B8u)) == 0x0001u,
        "a broadcast passes: TXHDR status okay, LOC1 released, W_TXSTAT done");
    t.Expect(r16(0x4000u + 12u + 22u) == 0x0000u && r16(reg(0x210u)) == 1u, "the sequence number goes in and advances");
    const auto sent = wifi.TakeTransmitted();
    t.Expect(sent.size() == 1u && sent[0].size() == 28u && sent[0][24] == 0xDEu, "the frame leaves without its FCS");
    w16(reg(0x010u), 0xFFFFu);

    // A frame to one console: no ACK, so the initial try plus two retries fail.
    frame_at(0x100u, 0x00u);
    w16(reg(0x02Cu), 0x0702u);
    w16(reg(0x0A4u), 0x8080u);       // LOC2 = halfword 80h
    w16(reg(0x0AEu), 0x0004u);
    microseconds(1200u);
    t.Expect(r16(0x4100u) == 0x0003u && (r16(reg(0x0B8u)) & 0x3003u) == 0x1003u, "a directed frame fails without its ACK");
    t.Expect(r16(reg(0x1C0u)) == 3u && r16(reg(0x1C0u)) == 0u, "each try counts a transmit error (read to clear)");
    t.Expect(wifi.TakeTransmitted().size() == 3u, "the retries go out too");
    w16(reg(0x010u), 0xFFFFu);
    // Cancelling a failing frame's request mid-air: no retry, and the slot is released.
    w16(reg(0x02Cu), 0x0707u);
    w16(reg(0x0A4u), 0x8080u);
    w16(reg(0x0AEu), 0x0004u);
    microseconds(250u);              // on the air
    w16(reg(0x0ACu), 0x0004u);       // W_TXREQ_RESET LOC2
    microseconds(400u);
    t.Expect((r16(reg(0x0B6u)) & 0x0004u) == 0u && r16(0x4100u) == 0x0003u && wifi.TakeTransmitted().size() == 1u,
        "a cancelled retry releases its slot as failed");
    r16(reg(0x1C0u));
    w16(reg(0x010u), 0xFFFFu);

    // Receive into the circular buffer at 4C00h-5F60h, then read it back through W_RXBUF_RD_DATA.
    w16(reg(0x050u), 0x4C00u);
    w16(reg(0x052u), 0x5F60u);
    w16(reg(0x056u), 0x0600u);
    w16(reg(0x05Au), 0x0600u);
    w16(reg(0x0D0u), 0x0401u);       // accept broadcasts from any BSS
    w16(reg(0x030u), 0x8001u);       // enable, latch the write cursor
    std::vector<uint8_t> frame(30u);
    frame[0] = 0x80u;                 // beacon
    for (uint32_t i = 4u; i < 10u; ++i) {
        frame[i] = 0xFFu;
    }
    frame[29] = 0x77u;
    t.Expect(wifi.Receive(frame, 20u), "a broadcast frame is received");
    t.Expect(r16(reg(0x054u)) == 0x0600u + (12u + 32u) / 2u, "W_RXBUF_WRCSR moves past the 4-byte-aligned frame");
    t.Expect((r16(reg(0x010u)) & 0x0041u) == 0x0041u, "receiving raises RX start and RX done");
    w16(reg(0x058u), 0x0C00u);
    const uint16_t flags = r16(reg(0x060u));
    r16(reg(0x060u));
    r16(reg(0x060u));
    const uint16_t rate = r16(reg(0x060u));
    const uint16_t length = r16(reg(0x060u));
    t.Expect((flags & 0x000Fu) == 1u && rate == 20u && length == 30u, "the RX header describes the beacon");
    w16(reg(0x058u), 0x0C00u + 12u + 28u);
    t.Expect(r16(reg(0x060u)) == 0x7700u, "the frame body follows the RX header");
    // A gap displacement far past the end still wraps into the ring.
    w16(reg(0x062u), 0x0C02u);
    w16(reg(0x064u), 0x0FFFu);
    w16(reg(0x058u), 0x0C00u);
    r16(reg(0x060u));
    const uint16_t cursor = r16(reg(0x058u));
    t.Expect(cursor >= 0x0C00u && cursor < 0x1F60u, "the read cursor stays inside the RX ring");
    w16(reg(0x062u), 0u);
    w16(reg(0x064u), 0u);

    // Timers: with a 2 ms beacon interval and 200h us pre-beacon, IRQ15 comes before IRQ14.
    w16(reg(0x010u), 0xFFFFu);
    w16(reg(0x08Cu), 2u);            // W_BEACONINT
    w16(reg(0x11Cu), 2u);            // W_BEACON_COUNT
    w16(reg(0x110u), 0x0200u);       // W_PRE_BEACON
    w16(reg(0x0EAu), 1u);            // compare (IRQ14/15) on
    w16(reg(0x0E8u), 1u);            // microsecond counter on
    microseconds(1600u);
    t.Expect((r16(reg(0x010u)) & 0xC000u) == 0x8000u, "the pre-beacon IRQ comes first");
    microseconds(600u);
    t.Expect((r16(reg(0x010u)) & 0x4000u) != 0u && r16(reg(0x11Cu)) == 2u, "then the beacon IRQ, reloading W_BEACON_COUNT");
    t.Expect(r16(reg(0x0F8u)) != 0u, "W_US_COUNT runs");
}

// Microphone: the touchscreen controller's AUX input (channel 6), GBATEK "DS Touch Screen Controller".
void TestIndsMicrophone(TestContext& t) {
    emugbds::inds::MemoryBus bus;
    auto& arm7 = bus.arm7();
    const auto exchange = [&](uint16_t spicnt, uint8_t out) {
        arm7.Write16(0x040001C0u, spicnt);
        arm7.Write16(0x040001C2u, out);
        return static_cast<uint8_t>(arm7.Read16(0x040001C2u));
    };
    constexpr uint16_t kTouchHold = 0x8000u | 0x0200u | 0x0800u;
    const auto convert = [&](uint8_t control, bool eight_bit) {
        exchange(kTouchHold, control);
        const uint8_t high = exchange(kTouchHold, 0u);
        const uint8_t low = exchange(0x8000u | 0x0200u, 0u);
        return eight_bit ? static_cast<uint16_t>((high << 1u) | (low >> 7u)) : static_cast<uint16_t>((high << 5u) | (low >> 3u));
    };
    constexpr uint8_t kAux12 = 0xE4u; // start, channel 6, 12-bit, single-ended
    constexpr uint8_t kAux8 = 0xECu;  // the same in 8-bit mode
    t.Expect(convert(kAux12, false) == 0x800u && convert(kAux8, true) == 0x80u, "a silent microphone reads mid-scale");
    const int16_t loud[2] = {16000, -16000};
    bus.io().spi().PushMicrophoneSamples(loud, 2u);
    t.Expect(convert(kAux12, false) == 0xBE8u, "a microphone sample reads as an offset from mid-scale");
    t.Expect(convert(kAux8, true) == 0x41u, "8-bit conversions take the top 8 bits");
    t.Expect(convert(kAux12, false) == 0x800u, "after the samples run out the microphone is silent");
    bus.io().spi().SetMicrophoneBlow(true);
    int loud_reads = 0;
    for (int i = 0; i < 16; ++i) {
        const int value = convert(kAux12, false);
        loud_reads += (value < 0x400 || value > 0xC00) ? 1 : 0;
    }
    t.Expect(loud_reads == 16, "blowing gives loud readings");
}

// Main memory display (GBATEK "DS Video Capture and Main Memory Display Mode"): DMA start mode 4
// streams a bitmap from main RAM through DISP_MMEM_FIFO to engine A, and to capture source B.
void TestIndsMainMemoryDisplay(TestContext& t) {
    emugbds::inds::MemoryBus bus;
    auto& arm9 = bus.arm9();
    std::array<uint32_t, 256> line{};
    arm9.Write16(0x04000304u, 0x0003u);               // POWCNT1: LCDs and engine A on
    for (uint32_t x = 0u; x < 256u; ++x) {
        arm9.Write16(0x02000000u + x * 2u, static_cast<uint16_t>(x < 128u ? 0x001Fu : 0x7C00u)); // red, then blue
    }
    arm9.Write32(0x04000000u, 0x00030000u);           // DISPCNT A: main memory display
    arm9.Write32(0x040000B0u, 0x02000000u);           // DMA0 source: main RAM
    arm9.Write32(0x040000B4u, 0x04000068u);           // DMA0 destination: DISP_MMEM_FIFO
    // Enable, mode 4 (main memory display), 32-bit, repeat, fixed destination, 4 words.
    arm9.Write32(0x040000B8u, 0x80000000u | (4u << 27) | (1u << 26) | (1u << 25) | (2u << 21) | 4u);
    bus.io().StartLine(100u);
    t.Expect(bus.arm9().Read32(0x040000B0u) == 0x02000000u && bus.engine(0).ReadWord(0x68u) == 0u,
        "main memory display DMA enabled mid-frame waits for the next frame");
    bus.io().StartLine(0u);
    bus.engine(0).RenderLine(0u, true, line.data());
    t.Expect(line[0] == 0xFF0000FFu && line[127] == 0xFF0000FFu && line[128] == 0xFFFF0000u && line[255] == 0xFFFF0000u,
        "main memory display shows the DMA'd bitmap line");

    arm9.Write8(0x04000240u, 0x80u);                  // VRAM A: LCDC
    arm9.Write32(0x04000064u, 0x80000000u | (1u << 29) | (1u << 25) | (3u << 20)); // capture source B = FIFO, 256x192
    arm9.Write32(0x040000B0u, 0x02000000u);
    arm9.Write32(0x040000B8u, 0u);
    arm9.Write32(0x040000B8u, 0x80000000u | (4u << 27) | (1u << 26) | (1u << 25) | (2u << 21) | 4u);
    bus.io().StartLine(0u);
    bus.engine(0).RenderLine(0u, true, line.data());
    t.Expect(bus.video().LcdcBank16(0u, 0u) == 0x801Fu && bus.video().LcdcBank16(0u, 200u) == 0xFC00u,
        "capture source B takes the main memory display line");
}

// Mosaic (GBATEK "LCD I/O Mosaic Function"): blocks show their first pixel / first line.
void TestIndsEngine2dMosaic(TestContext& t) {
    emugbds::inds::MemoryBus bus;
    auto& arm9 = bus.arm9();
    std::array<uint32_t, 256> line{};
    auto& engine = bus.engine(1); // engine B: no 3D
    constexpr uint32_t kRed = 0xFF0000FFu, kGreen = 0xFF00FF00u, kBlue = 0xFFFF0000u;
    arm9.Write16(0x04000304u, 0x8207u);               // POWCNT1: both engines on
    arm9.Write8(0x04000242u, 0x84u);                  // VRAM C: engine B BG at 6200000h
    arm9.Write8(0x04000243u, 0x84u);                  // VRAM D: engine B OBJ at 6600000h
    arm9.Write16(0x05000402u, 0x001Fu);               // engine B BG colour 1: red
    arm9.Write16(0x05000404u, 0x03E0u);               // colour 2: green
    arm9.Write16(0x05000604u, 0x7C00u);               // engine B OBJ colour 2: blue
    arm9.Write16(0x05000602u, 0x7FFFu);               // OBJ colour 1: white
    for (uint32_t row = 0u; row < 8u; ++row) {
        arm9.Write16(0x06200020u + row * 4u, 0x2221u); // tile 1: column 0 red, the rest green
        arm9.Write16(0x06200022u + row * 4u, 0x2222u);
        const uint16_t fill = row == 0u ? 0x1111u : 0x2222u; // tile 2: row 0 red, the rest green
        arm9.Write16(0x06200040u + row * 4u, fill);
        arm9.Write16(0x06200042u + row * 4u, fill);
        arm9.Write16(0x06600020u + row * 4u, 0x2221u); // OBJ tile 1: column 0 white, the rest blue
        arm9.Write16(0x06600022u + row * 4u, 0x2222u);
    }
    arm9.Write16(0x06200800u, 0x0001u);               // map: tile 1, tile 2, tile 1
    arm9.Write16(0x06200802u, 0x0002u);
    arm9.Write16(0x06200804u, 0x0001u);
    arm9.Write32(0x04001000u, 0x00010100u);           // engine B: BG0 only
    arm9.Write16(0x04001008u, 0x0100u);               // BG0CNT: map at 2 KiB, 16 colours
    engine.RenderLine(2u, true, line.data());
    t.Expect(line[0] == kRed && line[1] == kGreen && line[8] == kGreen, "without mosaic every pixel shows itself");
    arm9.Write16(0x04001008u, 0x0140u);               // BG0 mosaic on
    arm9.Write16(0x0400104Cu, 0x0033u);               // MOSAIC: BG blocks 4x4
    engine.RenderLine(2u, true, line.data());
    t.Expect(line[1] == kRed && line[3] == kRed && line[4] == kGreen && line[16] == kRed,
        "horizontal mosaic repeats each block's first pixel");
    t.Expect(line[8] == kRed, "vertical mosaic shows the block's first line");

    // OBJ at x=5: with 4-pixel OBJ mosaic, pixels 5-7 sample x=4 (outside it) and 8-11 sample x=8.
    arm9.Write32(0x04001000u, 0x00011010u);           // OBJ only, 1D mapping
    arm9.Write16(0x07000400u, 0x0000u);               // OBJ 0: y=0, 8x8
    arm9.Write16(0x07000402u, 0x0005u);
    arm9.Write16(0x07000404u, 0x0001u);
    engine.RenderLine(0u, true, line.data());
    t.Expect(line[5] == 0xFFFFFFFFu && line[6] == kBlue, "without mosaic the OBJ starts at x=5");
    arm9.Write16(0x07000400u, 0x1000u);               // OBJ mosaic on
    arm9.Write16(0x0400104Cu, 0x0300u);               // MOSAIC: OBJ blocks 4 wide
    engine.RenderLine(0u, true, line.data());
    t.Expect(line[5] != 0xFFFFFFFFu && line[5] != kBlue && line[8] == kBlue && line[11] == kBlue,
        "OBJ mosaic samples each block's first screen pixel");
}

void TestIndsEngine2dRendering(TestContext& t) {
    emugbds::inds::MemoryBus bus;
    auto& arm9 = bus.arm9();
    std::array<uint32_t, 256> line{};
    auto& engine = bus.engine(0);
    engine.RenderLine(0u, true, line.data());
    t.Expect(line[0] == 0xFFFFFFFFu, "display mode 0 shows a white line");
    {
        emugbds::inds::MemoryBus bright_bus;
        bright_bus.arm9().Write32(0x04000000u, 0x00010000u);
        bright_bus.arm9().Write16(0x05000000u, 0x001Fu);
        bright_bus.arm9().Write16(0x0400006Cu, 0xFFFFu); // reserved mode 3: no brightness change
        bright_bus.engine(0).RenderLine(0u, true, line.data());
        t.Expect(line[0] == 0xFF0000FFu, "MASTER_BRIGHT FFFFh on the first line leaves the picture alone");
    }

    arm9.Write8(0x04000240u, 0x81u);                 // VRAM A: engine A BG at 6000000h
    arm9.Write8(0x04000241u, 0x82u);                 // VRAM B: engine A OBJ at 6400000h
    arm9.Write16(0x05000000u, 0x0000u);              // backdrop black
    arm9.Write16(0x05000002u, 0x001Fu);              // BG palette 1: red
    arm9.Write16(0x05000202u, 0x7C00u);              // OBJ palette 1: blue
    arm9.Write16(0x04000008u, 0x0100u);              // BG0CNT: char base 0, screen base 2 KiB, 16 colours
    arm9.Write16(0x06000800u, 0x0001u);              // map entry (0,0) = tile 1
    for (uint32_t i = 0u; i < 32u; ++i) {
        arm9.Write16(0x06000020u + i * 2u, 0x1111u); // tile 1: all colour 1
        arm9.Write16(0x06400020u + i * 2u, 0x1111u); // OBJ tile 1
    }
    arm9.Write32(0x04000000u, 0x00011110u);          // graphics display, BG0 + OBJ, 1D OBJ mapping
    arm9.Write16(0x07000000u, 0x0000u);              // OBJ 0: y=0, 8x8
    arm9.Write16(0x07000002u, 0x0004u);              // x=4
    arm9.Write16(0x07000004u, 0x0001u);              // tile 1, priority 0
    engine.RenderLine(0u, true, line.data());
    t.Expect(line[0] == 0xFF0000FFu, "a text BG tile draws its palette colour (red)");
    t.Expect(line[4] == 0xFFFF0000u, "an OBJ draws over a BG of equal priority (blue)");
    t.Expect(line[12] == 0xFF000000u, "beyond the tile and OBJ the backdrop shows");
    engine.set_hidden_layers(0x10u); // debug: hide OBJ
    engine.RenderLine(0u, true, line.data());
    t.Expect(line[4] == 0xFF0000FFu, "hiding OBJ shows the BG under it");
    engine.set_hidden_layers(0x01u); // hide BG0
    engine.RenderLine(0u, true, line.data());
    t.Expect(line[0] == 0xFF000000u && line[4] == 0xFFFF0000u, "hiding BG0 leaves the OBJ over the backdrop");
    engine.set_hidden_layers(0u);
    for (uint32_t i = 0u; i < 32u; ++i) {
        arm9.Write16(0x06400040u + i * 2u, 0x0101u); // 2D 256-colour OBJ data at tile 2 (64 bytes): colour 1
    }
    arm9.Write32(0x04000000u, 0x00011100u);          // 2D OBJ mapping
    arm9.Write16(0x07000000u, 0x2000u);              // 256 colours
    arm9.Write16(0x07000004u, 0x0003u);              // odd tile 3: bit 0 ignored -> tile 2
    engine.RenderLine(0u, true, line.data());
    t.Expect(line[4] == 0xFFFF0000u, "a 256-colour 2D OBJ ignores tile number bit 0");
    arm9.Write32(0x04000000u, 0x00011110u);
    arm9.Write16(0x07000000u, 0x0000u);
    arm9.Write16(0x07000004u, 0x0001u);
    arm9.Write16(0x0400006Cu, 0x8010u);              // master brightness down, factor 16
    engine.RenderLine(0u, true, line.data());
    t.Expect(line[0] == 0xFF000000u, "master brightness down 16 makes black");
    arm9.Write16(0x0400006Cu, 0u);

    arm9.Write8(0x04000242u, 0x80u);                 // VRAM C: LCDC
    arm9.Write16(0x06840000u + (2u * 256u + 3u) * 2u, 0x03E0u); // pixel (3, 2): green
    arm9.Write32(0x04000000u, 0x00020000u | (2u << 18)); // VRAM display of bank C
    engine.RenderLine(2u, true, line.data());
    t.Expect(line[3] == 0xFF00FF00u, "VRAM display mode shows the LCDC bank as a bitmap");
    engine.RenderLine(2u, false, line.data());
    t.Expect(line[3] == 0xFFFFFFFFu, "a powered-off engine shows white");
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

void TestRuntimeKernelSlot2Switch(TestContext& t) {
    const auto dir = MakeTempRoot() / "runtime-kernel";
    std::filesystem::create_directories(dir);
    const auto slot2 = dir / "test.gba";
    WriteFile(slot2, BuildSyntheticGbaRom());

    auto ds = std::make_unique<emugbds::cores::InHouseDsCoreAdapter>();
    auto gba = std::make_unique<emugbds::cores::InHouseGbaCoreAdapter>();
    emugbds::runtime::RuntimeKernel kernel(std::move(ds), std::move(gba));

    emugbds::runtime::BootConfig config;
    config.mode_hint = emugbds::core::ModeHint::DS;
    config.slot2_rom_path = slot2;
    config.ds_boot_mode = emugbds::core::DsBootMode::DsFirmware;
    config.trace_transition = false;

    std::string error;
    t.Expect(kernel.Boot(config, error), "runtime kernel boots in DS mode with Slot-2 ROM");
    t.Expect(kernel.active_mode() == emugbds::core::EmuMode::DS, "runtime starts in DS mode");

    emugbds::runtime::TickResult tick{};
    error.clear();
    t.Expect(kernel.Tick(tick, error), "runtime tick 1 succeeds");
    t.Expect(tick.status == emugbds::runtime::TickStatus::FrameAdvanced, "runtime tick 1 is frame advance");

    error.clear();
    t.Expect(kernel.Tick(tick, error), "runtime tick 2 succeeds");
    t.Expect(tick.status == emugbds::runtime::TickStatus::Transitioned, "runtime tick 2 reports transition");
    t.Expect(kernel.active_mode() == emugbds::core::EmuMode::GBA, "runtime switches to GBA mode");
    t.Expect(kernel.last_transition().has_value(), "runtime stores last transition");
    emugbds::runtime::OutputBundle output{};
    kernel.PollOutputs(output);
    t.Expect(!output.video.has_value() && !output.audio.has_value() && !tick.output.video.has_value() && !tick.output.audio.has_value(),
        "the switch frame hands out no video or audio from the DS core it freed");
}

void TestRuntimeKernelRejectsMissingGbaRom(TestContext& t) {
    auto ds = std::make_unique<emugbds::cores::InHouseDsCoreAdapter>();
    auto gba = std::make_unique<emugbds::cores::InHouseGbaCoreAdapter>();
    emugbds::runtime::RuntimeKernel kernel(std::move(ds), std::move(gba));

    emugbds::runtime::BootConfig config;
    config.mode_hint = emugbds::core::ModeHint::GBA;

    std::string error;
    t.Expect(!kernel.Boot(config, error), "runtime rejects GBA mode without ROM path");
    t.Expect(!error.empty(), "runtime missing GBA ROM reports error string");
}

void TestRuntimeKernelInjectInputToGba(TestContext& t) {
    const auto dir = MakeTempRoot() / "runtime-input";
    std::filesystem::create_directories(dir);
    const auto gba_rom = dir / "input.gba";
    WriteFile(gba_rom, BuildSyntheticGbaRom());

    auto ds = std::make_unique<emugbds::cores::InHouseDsCoreAdapter>();
    auto gba = std::make_unique<emugbds::cores::InHouseGbaCoreAdapter>();
    emugbds::cores::InHouseGbaCoreAdapter* gba_raw = gba.get();
    emugbds::runtime::RuntimeKernel kernel(std::move(ds), std::move(gba));

    emugbds::runtime::BootConfig config;
    config.mode_hint = emugbds::core::ModeHint::GBA;
    config.gba_rom_path = gba_rom;

    std::string error;
    t.Expect(kernel.Boot(config, error), "runtime input kernel boots in GBA mode");
    t.Expect(gba_raw->keyinput_state() == 0x03FFu, "runtime input initial key state is released");

    emugbds::runtime::InputSnapshot input{};
    input.gba_press_mask = emugbds::input::GbaKeyMask(emugbds::input::GbaKey::A);
    error.clear();
    t.Expect(kernel.InjectInput(input, error), "runtime inject input accepts GBA press");
    t.Expect(gba_raw->keyinput_state() == 0x03FEu, "runtime inject input propagates press mask");

    input = {};
    error.clear();
    t.Expect(kernel.InjectInput(input, error), "runtime inject input accepts empty snapshot");
    t.Expect(gba_raw->keyinput_state() == 0x03FEu, "runtime empty input leaves key state unchanged");

    input = {};
    input.gba_release_mask = emugbds::input::GbaKeyMask(emugbds::input::GbaKey::A);
    error.clear();
    t.Expect(kernel.InjectInput(input, error), "runtime inject input accepts release mask");
    t.Expect(gba_raw->keyinput_state() == 0x03FFu, "runtime inject input propagates release mask");
}

void TestRuntimeKernelProvidesGbaVideo(TestContext& t) {
    const auto dir = MakeTempRoot() / "runtime-video";
    std::filesystem::create_directories(dir);
    const auto gba_rom = dir / "video.gba";
    WriteFile(gba_rom, BuildSyntheticGbaRom());

    auto ds = std::make_unique<emugbds::cores::InHouseDsCoreAdapter>();
    auto gba = std::make_unique<emugbds::cores::InHouseGbaCoreAdapter>();
    emugbds::runtime::RuntimeKernel kernel(std::move(ds), std::move(gba));

    emugbds::runtime::BootConfig config;
    config.mode_hint = emugbds::core::ModeHint::GBA;
    config.gba_rom_path = gba_rom;

    std::string error;
    t.Expect(kernel.Boot(config, error), "runtime video kernel boots in GBA mode");

    emugbds::runtime::TickResult tick{};
    error.clear();
    t.Expect(kernel.Tick(tick, error), "runtime video tick succeeds");

    emugbds::runtime::OutputBundle output{};
    t.Expect(kernel.PollOutputs(output), "runtime video poll outputs succeeds");
    t.Expect(output.active_mode == emugbds::core::EmuMode::GBA, "runtime video output mode is GBA");
    t.Expect(output.video.has_value(), "runtime video frame is present");
    if (output.video.has_value()) {
        t.Expect(output.video->pixels != nullptr, "runtime video frame pointer is non-null");
        t.Expect(output.video->width == 240u, "runtime video width matches expected GBA width");
        t.Expect(output.video->height == 160u, "runtime video height matches expected GBA height");
    }
}

void TestFrontendSettings(TestContext& t) {
    using emugbds::frontend::DsLayout;
    using emugbds::frontend::Settings;
    const auto dir = MakeTempRoot() / "frontend-settings";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const auto path = dir / "emugbds.ini";
    std::string error;

    Settings missing;
    t.Expect(missing.Load(path, error), "a missing settings file loads");
    t.Expect(missing.gba_scale == 3 && missing.ds_scale == 2 && missing.keys[0] == "Z" && missing.keys[3] == "Return",
        "a missing settings file keeps the defaults");

    Settings settings;
    for (int i = 0; i < 10; ++i) {
        settings.AddRecentRom("rom" + std::to_string(i) + ".gba");
    }
    settings.AddRecentRom("rom5.gba");
    t.Expect(settings.recent_roms.size() == Settings::kMaxRecentRoms && settings.recent_roms[0] == "rom5.gba" &&
        settings.recent_roms[1] == "rom9.gba" && std::count(settings.recent_roms.begin(), settings.recent_roms.end(),
        std::string("rom5.gba")) == 1, "recent ROMs are most recent first, without duplicates, and capped");

    settings.gba_bios = "D:/bios/gba bios.bin";
    settings.nds_firmware = "fw.bin";
    settings.last_directory = "D:/roms";
    settings.ds_scale = 4;
    settings.ds_layout = DsLayout::Horizontal;
    settings.fast_forward_speed = 0;
    settings.gba_via_ds_firmware = true;
    settings.keys[3] = "Space";
    settings.pad[0] = "a";
    settings.volume = 35;
    settings.muted = true;
    settings.pause_on_focus_loss = true;
    settings.slot2_carts["D:/roms/dp.nds"] = "D:/roms/emerald.gba";
    t.Expect(settings.Save(path, error), "settings save");
    t.Expect(!std::filesystem::exists(dir / "emugbds.ini.tmp"), "saving leaves no temporary file");
    Settings reloaded;
    t.Expect(reloaded.Load(path, error), "saved settings load");
    t.Expect(reloaded.gba_bios == settings.gba_bios && reloaded.nds_firmware == "fw.bin" &&
        reloaded.nds_bios7.empty() && reloaded.last_directory == "D:/roms" &&
        reloaded.recent_roms == settings.recent_roms && reloaded.ds_scale == 4 &&
        reloaded.ds_layout == DsLayout::Horizontal && reloaded.fast_forward_speed == 0 &&
        reloaded.gba_via_ds_firmware && reloaded.keys == settings.keys && reloaded.pad == settings.pad &&
        reloaded.volume == 35 && reloaded.muted && reloaded.pause_on_focus_loss &&
        reloaded.slot2_carts == settings.slot2_carts, "every setting survives a save and load");

    {
        std::ofstream edited(path, std::ios::trunc);
        edited << "gba_scale=99\nds_scale=x\nds_layout=diagonal\nfast_forward_speed=-1\nkey.A=\n"
               << "not a setting\n# key.B=W\nkey.B=Q\r\nkey.Nope=Z\n";
    }
    Settings hand_edited;
    t.Expect(hand_edited.Load(path, error), "a hand-edited settings file loads");
    t.Expect(hand_edited.gba_scale == 3 && hand_edited.ds_scale == 2 && hand_edited.ds_layout == DsLayout::Vertical &&
        hand_edited.fast_forward_speed == 4 && hand_edited.keys[0] == "Z",
        "out-of-range, malformed, and empty values keep the defaults");
    t.Expect(hand_edited.keys[1] == "Q", "a CRLF line still sets its key");
    std::filesystem::remove_all(dir);
}

// Built-in DS firmware: valid header/wifi/AP/user-settings CRCs per GBATEK, direct boot
// copies user settings to 27FFC80h, touch calibration maps pixels 1:1, channel table loads,
// MAC delta recomputes CRC, and writes never touch disk.
void TestIndsDefaultFirmware(TestContext& t) {
    const auto dir = MakeTempRoot() / "inds-default-firmware";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);

    const auto read16 = [](const std::vector<uint8_t>& buf, size_t at) -> uint16_t {
        return static_cast<uint16_t>(buf[at] | (buf[at + 1u] << 8u));
    };
    const auto crc16 = [](uint16_t init, const uint8_t* data, size_t len) -> uint16_t {
        uint32_t crc = init;
        for (size_t i = 0u; i < len; ++i) {
            crc ^= data[i];
            for (int bit = 0; bit < 8; ++bit) {
                crc = (crc >> 1u) ^ ((crc & 1u) != 0u ? 0xA001u : 0u);
            }
        }
        return static_cast<uint16_t>(crc);
    };

    const auto nds = dir / "boot.nds";
    const uint32_t spin = EncodeBranchRelativeWords(-2);
    WriteFile(nds, BuildDualCpuNdsRom({spin}, {spin}));

    emugbds::inds::Core core;
    std::string error;
    t.Expect(core.Configure(std::nullopt, std::nullopt, std::nullopt, emugbds::core::DsBootMode::Direct, false, error) &&
             core.Initialize(error) && core.LoadPrimaryRom(nds, error),
        "inds core direct-boots with no BIOS or firmware file");

    const auto& bus = core.memory();
    const auto& fw = bus.firmware_image();
    t.Expect(!bus.HasFirmware(), "built-in firmware does not masquerade as a real firmware dump");
    t.Expect(bus.firmware_save_path().empty(), "built-in firmware has no on-disk save path");
    t.Expect(fw.size() == emugbds::inds::kDefaultFirmwareSize, "built-in firmware is 256 KiB");
    t.Expect(static_cast<uint32_t>(read16(fw, 0x20u)) * 8u == 0x3FE00u, "header [020h]*8 points to user settings at 3FE00h");

    // Wifi calibration CRC16 (init 0000h over [02Ch..02Ch+config_length)).
    const uint16_t cfg_len = read16(fw, 0x2Cu);
    t.Expect(cfg_len == 0x0138u, "wifi config length is 0138h");
    t.Expect(read16(fw, 0x2Au) == crc16(0x0000u, &fw[0x2Cu], cfg_len),
        "wifi calibration CRC16 matches GBATEK (initial 0)");
    t.Expect(fw[0x40u] == 2u && fw[0x41u] == 0x18u && fw[0x42u] == 0x0Cu,
        "wifi calibration uses Type2 RF9008 configuration");
    t.Expect((fw[0x36u] & 1u) == 0u && (fw[0x36u] | fw[0x37u] | fw[0x38u] | fw[0x39u] | fw[0x3Au] | fw[0x3Bu]) != 0u,
        "wifi calibration has a valid unicast MAC address");

    // Three Wifi AP slots: not configured (E7h=FFh, EFh=00h) with valid CRC16 (init 0000h over 00h..FDh).
    for (size_t base : {size_t{0x3FA00u}, size_t{0x3FB00u}, size_t{0x3FC00u}}) {
        t.Expect(fw[base + 0xE7u] == 0xFFu && fw[base + 0xEFu] == 0x00u,
            "wifi AP slot is marked not configured per GBATEK");
        t.Expect(read16(fw, base + 0xFEu) == crc16(0x0000u, &fw[base], 0xFEu),
            "wifi AP slot CRC16 matches GBATEK (initial 0)");
    }

    // Two User Settings copies: valid CRC16 (init FFFFh over 00h..6Fh), counters 0 and 1,
    // nickname "emuGBDS", English, valid colour and birthday.
    for (size_t base : {size_t{0x3FE00u}, size_t{0x3FF00u}}) {
        t.Expect(read16(fw, base + 0x00u) == 5u, "user settings version is 5");
        t.Expect(fw[base + 0x02u] <= 15u, "user settings favorite colour is in 0..15");
        t.Expect(fw[base + 0x03u] >= 1u && fw[base + 0x03u] <= 12u && fw[base + 0x04u] >= 1u && fw[base + 0x04u] <= 31u,
            "user settings birthday is valid");
        t.Expect(read16(fw, base + 0x1Au) == 7u, "user settings nickname length is 7");
        std::string nick;
        for (size_t i = 0u; i < 7u; ++i) {
            nick.push_back(static_cast<char>(read16(fw, base + 0x06u + i * 2u)));
        }
        t.Expect(nick == "emuGBDS", "user settings nickname is emuGBDS");
        t.Expect((read16(fw, base + 0x64u) & 7u) == 1u, "user settings language is English");
        t.Expect(read16(fw, base + 0x72u) == crc16(0xFFFFu, &fw[base], 0x70u),
            "user settings CRC16 matches GBATEK (initial FFFFh)");
    }
    const uint16_t count0 = read16(fw, 0x3FE70u);
    const uint16_t count1 = read16(fw, 0x3FF70u);
    t.Expect(((count1 - count0) & 0x7Fu) == 1u, "user settings copy 1 has update counter count0 + 1");

    // Direct boot copies current user settings to 027FFC80h and records flash address at 027FF868h.
    bool ram_matches = true;
    for (uint32_t i = 0u; i < 0x70u; ++i) {
        if (bus.DebugRead8(false, 0x027FFC80u + i) != fw[0x3FF00u + i]) {
            ram_matches = false;
            break;
        }
    }
    t.Expect(ram_matches, "direct boot copies built-in user settings to 027FFC80h");
    const uint32_t ram_user_addr =
        static_cast<uint32_t>(bus.DebugRead8(true, 0x027FF868u)) |
        (static_cast<uint32_t>(bus.DebugRead8(true, 0x027FF869u)) << 8u) |
        (static_cast<uint32_t>(bus.DebugRead8(true, 0x027FF86Au)) << 16u) |
        (static_cast<uint32_t>(bus.DebugRead8(true, 0x027FF86Bu)) << 24u);
    t.Expect(ram_user_addr == 0x3FE00u, "direct boot writes user settings flash offset to 027FF868h");

    // Touch calibration maps every pixel 1:1 through SetTouch and stays in valid 12-bit ADC range.
    auto& arm7 = const_cast<emugbds::inds::MemoryBus&>(bus).arm7();
    auto read_touch_adc = [&](uint8_t control) -> uint16_t {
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
    const int32_t adc1_x = read16(fw, 0x3FF58u);
    const int32_t adc1_y = read16(fw, 0x3FF5Au);
    const int32_t scr1_x = fw[0x3FF5Cu];
    const int32_t scr1_y = fw[0x3FF5Du];
    const int32_t adc2_x = read16(fw, 0x3FF5Eu);
    const int32_t adc2_y = read16(fw, 0x3FF60u);
    const int32_t scr2_x = fw[0x3FF62u];
    const int32_t scr2_y = fw[0x3FF63u];
    bool touch_ok = true;
    for (const auto& [px, py] : std::array<std::pair<uint32_t, uint32_t>, 5>{{{0u, 0u}, {32u, 24u}, {128u, 96u}, {224u, 168u}, {255u, 191u}}}) {
        core.SetTouch(true, px, py);
        const int32_t ax = read_touch_adc(0xD1u);
        const int32_t ay = read_touch_adc(0x91u);
        const int32_t rx = (ax - adc1_x) * (scr2_x - scr1_x) / (adc2_x - adc1_x) + scr1_x;
        const int32_t ry = (ay - adc1_y) * (scr2_y - scr1_y) / (adc2_y - adc1_y) + scr1_y;
        if (ax <= 0 || ax >= 4095 || ay <= 0 || ay >= 4095 || rx != static_cast<int32_t>(px) || ry != static_cast<int32_t>(py)) {
            touch_ok = false;
        }
    }
    t.Expect(touch_ok, "built-in touch calibration maps pixels 1:1 across the screen");

    // Wifi channel table loaded from built-in firmware: tuning RF[5]/RF[6] selects channels 1..14.
    auto& mutable_bus = const_cast<emugbds::inds::MemoryBus&>(bus);
    auto& wifi = mutable_bus.io().wifi();
    wifi.WriteWord(0x04808184u, fw[0x41u] & 0x3Fu, 0xFFFFu); // W_RF_CNT: Type2 24-bit
    bool channels_ok = true;
    for (uint32_t ch = 1u; ch <= 14u; ++ch) {
        const size_t at = 0xF2u + (ch - 1u) * 6u;
        for (size_t k = 0u; k < 2u; ++k) {
            const uint32_t v = fw[at + k * 3u] | (fw[at + k * 3u + 1u] << 8u) | (fw[at + k * 3u + 2u] << 16u);
            wifi.WriteWord(0x0480817Eu, v & 0xFFFFu, 0xFFFFu);
            wifi.WriteWord(0x0480817Cu, (v >> 16u) & 0xFFu, 0xFFFFu);
        }
        if (wifi.Channel() != ch) {
            channels_ok = false;
        }
    }
    t.Expect(channels_ok, "wifi channel table from built-in firmware tunes all 14 channels");

    // SPI MAC delta patching still recomputes a valid wifi config CRC on the built-in image.
    mutable_bus.io().spi().set_mac_delta(3u);
    auto spi_read = [&](uint32_t addr, size_t count) {
        auto exchange = [&](uint16_t spicnt, uint8_t out) {
            arm7.Write16(0x040001C0u, spicnt);
            arm7.Write16(0x040001C2u, out);
            return static_cast<uint8_t>(arm7.Read16(0x040001C2u));
        };
        constexpr uint16_t kHold = 0x8000u | 0x0100u | 0x0800u;
        constexpr uint16_t kLast = 0x8000u | 0x0100u;
        exchange(kHold, 0x03u);
        exchange(kHold, static_cast<uint8_t>(addr >> 16u));
        exchange(kHold, static_cast<uint8_t>(addr >> 8u));
        exchange(kHold, static_cast<uint8_t>(addr));
        std::vector<uint8_t> out(count);
        for (size_t i = 0u; i < count; ++i) {
            out[i] = exchange(i + 1u == count ? kLast : kHold, 0u);
        }
        return out;
    };
    const std::vector<uint8_t> patched = spi_read(0x2Au, 2u + cfg_len);
    const uint16_t patched_crc = static_cast<uint16_t>(patched[0] | (patched[1] << 8u));
    t.Expect(patched[2u + (0x3Bu - 0x2Cu)] == static_cast<uint8_t>(fw[0x3Bu] + 3u),
        "SPI MAC delta offsets the built-in MAC address");
    t.Expect(patched_crc == crc16(0x0000u, &patched[2], cfg_len),
        "SPI MAC delta recomputes the built-in wifi config CRC16");

    // Writes to the built-in firmware stay in memory; FlushSave creates no firmware .sav on disk.
    t.Expect(core.FlushSave(error), "FlushSave succeeds with built-in firmware");
    bool any_fw_sav = false;
    for (const auto& entry : std::filesystem::directory_iterator(dir)) {
        if (entry.path().filename().string().find("firmware") != std::string::npos) {
            any_fw_sav = true;
        }
    }
    t.Expect(!any_fw_sav, "built-in firmware never writes a firmware .sav to disk");

    std::filesystem::remove_all(dir);
}

int RunUnitTests() {
    struct NamedTest {
        const char* name;
        void (*fn)(TestContext&);
    };

    const std::array<NamedTest, 88> tests = {{
        {"frontend_settings", &TestFrontendSettings},
        {"arm_v5_clz_and_saturation", &TestArmV5ClzAndSaturation},
        {"arm_v5_halfword_multiplies", &TestArmV5HalfwordMultiplies},
        {"arm_v5_branches_and_interworking", &TestArmV5BranchesAndInterworking},
        {"arm_memory_additions", &TestArmMemoryAdditions},
        {"cpu_cycle_timing", &TestCpuCycleTiming},
        {"arm_v5_coprocessor_transfers", &TestArmV5CoprocessorTransfers},
        {"ingba_memory_bus", &TestIngbaMemoryBus},
        {"ingba_backup", &TestIngbaBackup},
        {"ingba_cart_rtc", &TestIngbaCartRtc},
        {"ingba_core_run_frame", &TestIngbaCoreRunFrame},
        {"ingba_direct_boot_state", &TestIngbaDirectBootState},
        {"arm_v4_edge_cases_and_pipeline", &TestArmV4EdgeCasesAndPipeline},
        {"ingba_cpu_fiq_banking", &TestIngbaCpuFiqBanking},
        {"ingba_fiq_user_bank_transfers", &TestIngbaFiqUserBankTransfers},
        {"ingba_irq_wakes_halt", &TestIngbaIrqWakesHalt},
        {"ingba_halt_wakes_with_masked_irq", &TestIngbaHaltWakesWithMaskedIrq},
        {"ingba_apu_fifo_mixing", &TestIngbaApuFifoMixing},
        {"ingba_apu_psg", &TestIngbaApuPsg},
        {"ingba_sound_dma_refills_fifo", &TestIngbaSoundDmaRefillsFifo},
        {"ingba_dma_latches_count_on_enable", &TestIngbaDmaLatchesCountOnEnable},
        {"ingba_timer_wakes_halt_promptly", &TestIngbaTimerWakesHaltPromptly},
        {"ingba_vcount_target_write_mid_line", &TestIngbaVCountTargetWriteMidLine},
        {"ingba_blend_changes_per_scanline", &TestIngbaBlendChangesPerScanline},
        {"ingba_irq_returns_to_thumb", &TestIngbaIrqReturnsToThumb},
        {"ingba_multiply_instruction", &TestIngbaMultiplyInstruction},
        {"ingba_block_transfer_instruction", &TestIngbaBlockTransferInstruction},
        {"ingba_arm_halfword_transfer", &TestIngbaArmHalfwordTransfer},
        {"ingba_swi_cpuset_instruction", &TestIngbaSwiCpuSetInstruction},
        {"ingba_unsupported_swi_class_counter", &TestIngbaUnsupportedSwiClassCounter},
        {"ingba_swi_lz77_uncomp_wram", &TestIngbaSwiLz77UnCompWram},
        {"ingba_swi_rl_uncomp_wram", &TestIngbaSwiRlUnCompWram},
        {"ingba_swi_bgaffineset", &TestIngbaSwiBgAffineSet},
        {"ingba_input_masks", &TestIngbaInputMasks},
        {"ingba_thumb_alu_and_branch", &TestIngbaThumbAluAndBranch},
        {"ingba_thumb_load_store", &TestIngbaThumbLoadStore},
        {"ingba_thumb_bl_interworking", &TestIngbaThumbBlInterworking},
        {"ingba_thumb_bl_suffix_uses_lr", &TestIngbaThumbBlSuffixUsesLr},
        {"ingba_load_rotation_and_ldm_base", &TestIngbaLoadRotationAndLdmBase},
        {"ingba_thumb_register_shift_by_zero", &TestIngbaThumbRegisterShiftByZero},
        {"ingba_video_mode3_render", &TestIngbaVideoMode3Render},
        {"ingba_video_mode4_render", &TestIngbaVideoMode4Render},
        {"ingba_video_obj_render", &TestIngbaVideoObjRender},
        {"ingba_video_mode2_render", &TestIngbaVideoMode2Render},
        {"inds_memory_bus", &TestIndsMemoryBus},
        {"inds_cp15_and_tcm", &TestIndsCp15AndTcm},
        {"inds_wramcnt", &TestIndsWramcnt},
        {"inds_direct_boot_runs_both_cpus", &TestIndsDirectBootRunsBothCpus},
        {"inds_timers", &TestIndsTimers},
        {"inds_ipc", &TestIndsIpc},
        {"inds_io_interrupts_and_dma", &TestIndsIoInterruptsAndDma},
        {"inds_irq_wakes_halted_arm9", &TestIndsIrqWakesHaltedArm9},
        {"inds_hle_bios_swis", &TestIndsHleBiosSwis},
        {"inds_hle_bios_irq_and_intrwait", &TestIndsHleBiosIrqAndIntrWait},
        {"inds_default_firmware", &TestIndsDefaultFirmware},
        {"inds_empty_card_slot", &TestIndsEmptyCardSlot},
        {"inds_spi_devices", &TestIndsSpiDevices},
        {"inds_vram_banking", &TestIndsVramBanking},
        {"inds_cartridge_reads", &TestIndsCartridgeReads},
        {"inds_card_key1_boot", &TestIndsCardKey1Boot},
        {"inds_display_capture", &TestIndsDisplayCapture},
        {"inds_gpu3d", &TestIndsGpu3d},
        {"inds_gpu3d_effects", &TestIndsGpu3dEffects},
        {"inds_engine2d_mosaic", &TestIndsEngine2dMosaic},
        {"inds_main_memory_display", &TestIndsMainMemoryDisplay},
        {"inds_microphone", &TestIndsMicrophone},
        {"inds_wifi", &TestIndsWifi},
        {"inds_wifi_link", &TestIndsWifiLink},
        {"save_ownership", &TestSaveOwnership},
        {"firmware_and_slot2_save_in_memory", &TestFirmwareAndSlot2SaveInMemory},
        {"inds_backup_memory", &TestIndsBackupMemory},
        {"save_states", &TestSaveStates},
        {"inds_card_infrared", &TestIndsCardInfrared},
        {"inds_geometry_and_wifi_stubs", &TestIndsGeometryAndWifiStubs},
        {"inds_sound", &TestIndsSound},
        {"inds_slot2_cartridge", &TestIndsSlot2Cartridge},
        {"inds_math_unit", &TestIndsMathUnit},
        {"inds_rtc", &TestIndsRtc},
        {"inds_haltcnt_gba_mode_transition", &TestIndsHaltcntGbaModeTransition},
        {"inds_core_firmware_slot2_transition", &TestIndsCoreFirmwareSlot2Transition},
        {"inds_core_real_firmware_boot", &TestIndsCoreRealFirmwareBoot},
        {"inds_keys_and_touch", &TestIndsKeysAndTouch},
        {"inds_engine2d_rendering", &TestIndsEngine2dRendering},
        {"inds_core_direct_nds_boot", &TestIndsCoreDirectNdsBoot},
        {"runtime_kernel_inject_input_to_gba", &TestRuntimeKernelInjectInputToGba},
        {"runtime_kernel_provides_gba_video", &TestRuntimeKernelProvidesGbaVideo},
        {"runtime_kernel_slot2_switch", &TestRuntimeKernelSlot2Switch},
        {"runtime_kernel_reject_missing_gba_rom", &TestRuntimeKernelRejectsMissingGbaRom},
    }};

    int total_failures = 0;
    for (const auto& test : tests) {
        std::cout << "[TEST] " << test.name << "\n";
        TestContext context;
        test.fn(context);
        if (context.failures == 0) {
            std::cout << "  PASS\n";
        } else {
            std::cout << "  FAIL (" << context.failures << ")\n";
            total_failures += context.failures;
        }
    }

    if (total_failures == 0) {
        std::cout << "All tests passed.\n";
        return 0;
    }

    std::cerr << "Test failures: " << total_failures << "\n";
    return 1;
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 3 && std::string_view(argv[1]) == "--emit-fixtures") {
        EmitFixtures(std::filesystem::path(argv[2]));
        std::cout << "Wrote fixtures to " << argv[2] << "\n";
        return 0;
    }
    return RunUnitTests();
}
