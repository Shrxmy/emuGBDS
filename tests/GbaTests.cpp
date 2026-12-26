#include "TestSupport.h"

namespace emugbds::tests {
namespace {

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
    const auto detect = [](const std::vector<uint8_t>& bytes) { return Backup::Detect(emugbds::core::RomImage(bytes)); };
    t.Expect(detect(rom) == BackupType::None, "a ROM without an ID string has no save chip");
    t.Expect(detect(with_id("SRAM_V113")) == BackupType::Sram &&
        detect(with_id("SRAM_F_V102")) == BackupType::Sram &&
        detect(with_id("EEPROM_V124")) == BackupType::Eeprom &&
        detect(with_id("FLASH_V126")) == BackupType::Flash64K &&
        detect(with_id("FLASH512_V131")) == BackupType::Flash64K &&
        detect(with_id("FLASH1M_V103")) == BackupType::Flash128K,
        "GBATEK's backup ID strings select the save chip");
    t.Expect(detect(with_id("SRAM_V113", 0x401u)) == BackupType::None, "ID strings must be word aligned");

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
        t.Expect(bus.backup().file().dirty() && bus.backup().Flush(error) && std::filesystem::file_size(dir / "sram.sav") == 0x8000u &&
            !std::filesystem::exists(dir / "sram.sav.tmp"), "SRAM is written to a 32 KiB save file");
    }
    {
        emugbds::ingba::MemoryBus bus;
        t.Expect(bus.LoadRom(dir / "sram.gba", error) && bus.Read8(0x0E000010u) == 0x42u && !bus.backup().file().dirty(),
            "the save file loads back with the ROM");
        const auto vault = dir / "sram.sav.vault";
        t.Expect(!std::filesystem::exists(vault), "a first save has no previous version");
        std::filesystem::copy_file(dir / "sram.sav", dir / "sessions.sav");
        for (uint8_t i = 0; i < 7; ++i) {
            Backup chip;
            t.Expect(chip.Load(BackupType::Sram, dir / "sessions.sav", error), "open a new play session");
            chip.Write8(0x10u, 0x80u);
            t.Expect(chip.Flush(error), "first write backs up the previous session");
            chip.Write8(0x10u, i);
            t.Expect(chip.Flush(error) && !chip.file().archive_failed(), "later autosaves keep the same backup");
        }
        for (int i = 1; i <= 5; ++i) {
            Backup restored;
            t.Expect(restored.Load(BackupType::Sram, dir / "sessions.sav.vault" / ("previous-" + std::to_string(i) + ".sav"), error) &&
                restored.Read8(0x10u) == 6 - i, "each backup loads with the previous session's last byte");
        }
        t.Expect(!std::filesystem::exists(dir / "sessions.sav.vault" / "previous-6.sav"), "only five prior sessions are retained");
        WriteFile(dir / "blocked.sav.vault", {1u});
        Backup blocked;
        const auto path = dir / "blocked.sav";
        WriteFile(path, std::vector<uint8_t>(0x8000u, 0u));
        t.Expect(blocked.Load(BackupType::Sram, path, error), "open a save with an unavailable vault");
        blocked.Write8(0u, 11u);
        t.Expect(blocked.Flush(error) && blocked.file().archive_failed() && blocked.Load(BackupType::Sram, path, error) &&
            blocked.Read8(0u) == 11u, "an unavailable archive does not prevent normal saves");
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

    // A transfer CS cuts short: a command must not leave bits behind, a parameter byte must not count.
    const auto send = [&](uint32_t bits, uint32_t count) {
        bus.Write16(kData, kSck);
        bus.Write16(kData, kCs | kSck);
        for (uint32_t i = 0u; i < count; ++i) {
            const uint16_t sio = ((bits >> i) & 1u) != 0u ? kSio : 0u;
            bus.Write16(kData, kCs | sio);
            bus.Write16(kData, kCs | kSck | sio);
        }
        bus.Write16(kData, kSck);
    };
    send(0x5u, 4u);
    t.Expect(transfer(0xC6u, 1u) == std::vector<uint8_t>{0x00u}, "a command cut short does not disturb the next one");
    send(0x4046u, 15u);
    t.Expect(transfer(0xC6u, 1u) == std::vector<uint8_t>{0x00u}, "half a control byte changes nothing");
    send(0x4046u, 16u);
    t.Expect(transfer(0xC6u, 1u) == std::vector<uint8_t>{0x40u}, "a whole control byte is stored");
    bus.Write32(kData, 0x00050002u);
    t.Expect(bus.Read16(0x080000C6u) == 5u, "a word store reaches the GPIO data and direction registers");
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
    // The BIOS preserves r0-r3 around the handler, so it reports in r4 and r5, and returns with BX LR.
    WriteWordLe(rom, 0x44u, EncodeLdrhImm(5u, 1u, 2u)); // Observe IF before acknowledging it.
    WriteWordLe(rom, 0x48u, EncodeMovImm(0u, 1u));
    WriteWordLe(rom, 0x4Cu, EncodeStrhImm(0u, 1u, 2u)); // IF is write-one-to-clear.
    WriteWordLe(rom, 0x50u, EncodeMovImm(4u, 0x77u));
    WriteWordLe(rom, 0x54u, EncodeArmBx(14u));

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

    t.Expect(core.cpu().r[4] == 0x77u, "VBlank IRQ handler executes after HALT");
    t.Expect(core.cpu().r[5] == 0x0001u, "IRQ handler observes IF before acknowledging it");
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

    Apu frozen;
    frozen.Reset();
    frozen.WritePsg(0x04000079u, 0xF0u);
    frozen.WritePsg(0x0400007Cu, 0x08u);     // 7-bit, r=0, s=0: 32 cycles per step
    frozen.WritePsg(0x0400007Du, 0x80u);
    run(frozen, 0x8877u, 1u);
    frozen.WritePsg(0x0400007Cu, 0xE8u);     // s=14
    left = run(frozen, 0x8877u, 2048u);
    t.Expect(std::none_of(left.begin() + 2, left.end(),
        [&](int16_t value) { return (value > 0) != (left[1] > 0) && value != 0; }), "noise shift 14 stops the generator");

    // Channel 1's sweep looks one step ahead, at the trigger and after every change.
    const auto sweep = [](uint8_t nr10, uint16_t frequency) {
        Apu apu;
        apu.Reset();
        apu.WritePsg(0x04000060u, nr10);
        apu.WritePsg(0x04000062u, 0x80u);
        apu.WritePsg(0x04000063u, 0xF0u);
        apu.WritePsg(0x04000064u, static_cast<uint8_t>(frequency));
        apu.WritePsg(0x04000065u, static_cast<uint8_t>(0x80u | (frequency >> 8u)));
        return apu;
    };
    t.Expect(sweep(0x01u, 1400u).active_channels() == 0u, "a sweep that would pass 2047 silences channel 1 at the trigger");
    t.Expect(sweep(0x00u, 1400u).active_channels() == 1u && sweep(0x09u, 1400u).active_channels() == 1u,
        "without a shift, or going down, the trigger goes through");
    Apu rising = sweep(0x11u, 1000u);        // 1000 -> 1500 at the first sweep clock, and 2250 is too much
    t.Expect(rising.active_channels() == 1u, "a sweep with room left starts");
    run(rising, 0x1177u, 64u * 4u);
    t.Expect(rising.active_channels() == 0u, "the check after a sweep step stops the channel at once");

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

    const auto play_first_sample = [&]() {
        bus.apu().ClearSamples();
        bus.Write16(0x04000102u, 0x0080u);
        bus.AdvanceTimers(1u);   // Empty FIFO asks for data.
        bus.AdvanceTimers(1u);   // First byte plays; 15 left, so DMA refills again.
        bus.Write16(0x04000102u, 0u); // The timer stops: the sample point still has the first byte.
        bus.AdvanceTimers(510u);
        return bus.apu().samples().empty() ? -1 : bus.apu().samples()[0];
    };
    t.Expect(play_first_sample() == 1 * 4 * 64, "ingba sound DMA feeds the FIFO and the sample holds its first byte");
    t.Expect(bus.Io32(0x040000BCu) == 0x02000000u, "ingba DMA leaves the programmed source register unchanged");
    t.Expect((bus.Read16(0x040000C6u) & 0x8000u) != 0u, "ingba sound DMA stays enabled in repeat mode");

    // Sound engines restart their buffer by toggling enable without rewriting SAD.
    bus.Write16(0x040000C6u, 0x3600u);
    bus.Write16(0x04000082u, 0x4304u | 0x0800u); // Also reset FIFO A.
    t.Expect(bus.Read16(0x04000082u) == 0x4304u, "ingba SOUNDCNT_H FIFO reset bit is not stored");
    bus.Write16(0x040000C6u, 0xB600u);
    t.Expect(play_first_sample() == 1 * 4 * 64, "ingba re-enabling sound DMA restarts from the programmed source");
}

void TestIngbaTimerEdges(TestContext& t) {
    emugbds::ingba::MemoryBus bus;
    bus.Write16(0x04000084u, 0x0080u);
    bus.Write16(0x04000082u, 0x0304u); // FIFO A on timer 0
    for (uint32_t i = 0u; i < 4u; ++i) {
        bus.Write8(0x040000A0u + i, static_cast<uint8_t>(i + 1u));
    }
    bus.Write16(0x04000100u, 0x10000u - 500u);
    bus.Write16(0x04000102u, 0x0080u);
    bus.AdvanceTimers(1024u); // one long step: bytes play at 500 and 1000, samples are taken at 512 and 1024
    const std::vector<int16_t>& samples = bus.apu().samples();
    t.Expect(samples.size() == 4u && samples[0] == 1 * 4 * 64 && samples[2] == 2 * 4 * 64,
        "ingba sound samples inside a long step get the FIFO byte of their time");

    bus.Write16(0x04000102u, 0u);
    bus.Write16(0x04000100u, 0u);
    bus.Write16(0x04000102u, 0x0084u);
    bus.AdvanceTimers(100u);
    t.Expect(bus.Read16(0x04000100u) == 100u, "ingba timer 0 counts the clock even with its unused count-up bit set");

    bus.Write16(0x04000102u, 0u);
    bus.Write16(0x04000100u, 0xFFFFu);
    bus.Write16(0x04000102u, 0x0083u); // 1024 cycles per count
    bus.AdvanceTimers(1000u);
    bus.Write16(0x04000200u, 0x0008u);
    bus.Write8(0x04000102u, 0xC0u); // now every cycle
    t.Expect(bus.CyclesUntilTimerOverflow() == 1u, "ingba a faster prescaler overflows on its own schedule");
}

// STOP ends with a key, not with V-Blank (GBATEK SWI 03h); HALT ends with either.
void TestIngbaStop(TestContext& t) {
    for (const uint8_t swi : {uint8_t{0x02u}, uint8_t{0x03u}}) {
        std::vector<uint8_t> rom = BuildSyntheticGbaRom();
        uint32_t pc = 0u;
        const auto store = [&](uint32_t address, uint32_t value) {
            const uint32_t literals = 0x100u + pc;
            WriteWordLe(rom, literals, address);
            WriteWordLe(rom, literals + 4u, value);
            WriteWordLe(rom, pc, EncodeLdrLiteralAt(1u, pc, literals));
            WriteWordLe(rom, pc + 4u, EncodeLdrLiteralAt(0u, pc + 4u, literals + 4u));
            WriteWordLe(rom, pc + 8u, EncodeStrhImm(0u, 1u, 0u));
            pc += 12u;
        };
        store(0x04000200u, 0x1001u); // IE: keypad, V-Blank
        store(0x04000004u, 0x0008u);
        store(0x04000132u, 0x4001u); // KEYCNT: A
        WriteWordLe(rom, pc, EncodeSwi(swi));
        WriteWordLe(rom, pc + 4u, EncodeMovImm(5u, 1u));
        WriteWordLe(rom, pc + 8u, EncodeBranchRelativeWords(-2));
        const auto core = RunGbaProgram(t, swi == 2u ? "halt" : "stop", rom, 3);
        t.Expect(core->cpu().r[5] == (swi == 2u ? 1u : 0u), "ingba V-Blank ends HALT but not STOP");
        std::string error;
        std::vector<uint8_t> state;
        t.Expect(core->SaveState(state, error) && core->LoadState(state, error) && core->RunFrame(error) &&
            core->cpu().r[5] == (swi == 2u ? 1u : 0u), "ingba a save state keeps STOP");
        core->ApplyInputMasks(1u, 0u);
        t.Expect(core->RunFrame(error) && core->cpu().r[5] == 1u, "ingba a key ends STOP");
    }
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

} // namespace

std::vector<NamedTest> GbaTests() {
    return {
        {"ingba_memory_bus", &TestIngbaMemoryBus},
        {"ingba_backup", &TestIngbaBackup},
        {"ingba_cart_rtc", &TestIngbaCartRtc},
        {"ingba_core_run_frame", &TestIngbaCoreRunFrame},
        {"ingba_direct_boot_state", &TestIngbaDirectBootState},
        {"ingba_irq_wakes_halt", &TestIngbaIrqWakesHalt},
        {"ingba_halt_wakes_with_masked_irq", &TestIngbaHaltWakesWithMaskedIrq},
        {"ingba_apu_fifo_mixing", &TestIngbaApuFifoMixing},
        {"ingba_apu_psg", &TestIngbaApuPsg},
        {"ingba_sound_dma_refills_fifo", &TestIngbaSoundDmaRefillsFifo},
        {"ingba_timer_edges", &TestIngbaTimerEdges},
        {"ingba_stop", &TestIngbaStop},
        {"ingba_dma_latches_count_on_enable", &TestIngbaDmaLatchesCountOnEnable},
        {"ingba_timer_wakes_halt_promptly", &TestIngbaTimerWakesHaltPromptly},
        {"ingba_input_masks", &TestIngbaInputMasks},
    };
}

} // namespace emugbds::tests
