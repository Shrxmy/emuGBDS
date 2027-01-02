#include "TestSupport.h"

#include "emugbds/core/ConsoleClock.h"

#include <atomic>
#include <chrono>
#include <thread>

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
        bus.Elapse(3u);
        bus.RunDma();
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
    bus.Elapse(2u);
    t.Expect(bus.Read16(0x04000100u) == 0xFFFEu, "ingba a timer begins to count two cycles after the write");
    bus.Elapse(1u);
    t.Expect(bus.Read16(0x04000100u) == 0xFFFFu, "ingba timer advances at its configured rate");
    bus.Elapse(1u);
    t.Expect(bus.Read16(0x04000100u) == 0xFFFEu, "ingba timer reloads after overflow");
    t.Expect((bus.Read16(0x04000202u) & 0x0008u) != 0u, "ingba timer overflow requests its IRQ");
    emugbds::ingba::MemoryBus timer_bus;
    t.Expect(timer_bus.CyclesUntilTimerOverflow() == 0xFFFFFFFFu, "ingba stopped timers never overflow");
    timer_bus.Write16(0x04000100u, 0xFFF0u);
    timer_bus.Write16(0x04000102u, 0x0081u); // Enabled, prescaler 64.
    t.Expect(timer_bus.CyclesUntilTimerOverflow() == 1024u, "ingba timer overflow bound covers the prescaler");
    timer_bus.Elapse(24u);
    t.Expect(timer_bus.CyclesUntilTimerOverflow() == 1000u, "ingba timer overflow bound includes prescaler phase");
    timer_bus.Write16(0x04000106u, 0x0081u);
    timer_bus.Elapse(40u);
    t.Expect(timer_bus.Read16(0x04000104u) == 1u, "ingba one prescaler serves all timers: starting one does not restart it");
    bus.SetCpuInBios(false);
    bus.Write8(0x04000301u, 0x00u);
    t.Expect(!bus.ConsumeHaltRequest(), "ingba HALTCNT is out of reach for code outside the BIOS");
    bus.SetCpuInBios(true);
    bus.Write8(0x04000301u, 0x00u);
    bus.SetCpuInBios(false);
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
    bus.Write16(0x04000000u, 3u); // a bitmap mode, where the first half of that mirror is not there
    bus.Write16(0x06018000u, 0x4444u);
    bus.Write8(0x06018000u, 0x44u);
    bus.Write16(0x0601C000u, 0x5555u);
    t.Expect(bus.Read16(0x06018000u) == 0u && bus.Read16(0x06010000u) == 0x2222u && bus.Read16(0x06014000u) == 0x5555u,
        "ingba bitmap modes answer only in the second half of the upper mirror");
    bus.Write16(0x04000000u, 0u);

    bus.Write16(0x07000000u, 0x1234u);
    bus.Write8(0x07000001u, 0xAAu);
    t.Expect(bus.Read16(0x07000000u) == 0x1234u, "ingba OAM ignores byte writes");

    bus.Write32(0x02000000u, 0x12345678u);
    bus.Write32(0x040000D4u, 0x02000000u); // DMA3 source
    bus.Write32(0x040000D8u, 0x06000000u); // DMA3 destination
    bus.Write16(0x040000DCu, 1u);          // word count
    bus.Write16(0x040000DEu, 0xC400u);     // immediate + 32-bit + IRQ + enable
    t.Expect(bus.Read32(0x06000000u) != 0x12345678u, "ingba an immediate DMA begins a few cycles later");
    bus.Elapse(3u);
    bus.RunDma();
    t.Expect(bus.Read32(0x06000000u) == 0x12345678u, "ingba immediate DMA3 copies source word into VRAM");
    t.Expect((bus.Read16(0x04000202u) & 0x0800u) != 0u, "ingba DMA3 completion requests its IRQ");
    t.Expect((bus.Read16(0x040000DEu) & 0x8000u) == 0u, "ingba immediate DMA3 clears enable bit after transfer");
}

// The solar sensor the way GBATEK reads it ("GBA Cart Solar Sensor"), on the pins it shares with the clock chip.
void TestIngbaSolarSensor(TestContext& t) {
    const auto dir = MakeTempRoot() / "ingba-solar";
    std::filesystem::create_directories(dir);
    std::vector<uint8_t> rom = BuildSyntheticGbaRom();
    WriteFile(dir / "plain.gba", rom);
    rom[0xACu] = 'U'; // the game code's first letter
    WriteFile(dir / "solar.gba", rom);
    std::string error;
    emugbds::ingba::Core core;
    t.Expect(core.Initialize(error) && core.LoadRom(dir / "solar.gba", error), "a solar cartridge loads: " + error);
    auto& bus = const_cast<emugbds::ingba::MemoryBus&>(core.bus());
    constexpr uint32_t kData = 0x080000C4u;
    const auto start = [&](emugbds::ingba::MemoryBus& on) {
        on.Write16(0x080000C8u, 1u);
        on.Write16(0x080000C6u, 7u); // the flag, bit 3, is the only input
        on.Write16(kData, 2u);       // reset
        on.Write16(kData, 0u);
    };
    const auto go_on = [&](emugbds::ingba::MemoryBus& on, uint32_t limit = 256u) {
        uint32_t count = 0u;
        for (; count < limit && (on.Read16(kData) & 8u) == 0u; ++count) {
            on.Write16(kData, 1u);
            on.Write16(kData, 0u);
        }
        return count;
    };
    const auto read = [&] {
        start(bus);
        return go_on(bus);
    };
    t.Expect(bus.HasSolarSensor() && read() == 0xE9u, "in the dark the flag comes after E8h counts"); // GBATEK's reading
    core.set_sunlight(100u);
    t.Expect(read() == 0x51u, "in full sun after 50h");
    core.set_sunlight(50u);
    const uint32_t half = read();
    t.Expect(half > 0x51u && half < 0xE9u && read() == half, "and in between for less light, every time the same");
    core.set_sunlight(1000u);
    t.Expect(read() == 0x51u, "there is no more than full sun");

    // The clock chip's select line is pin 2. Talking to it leaves the clock right, and the next reading starts at zero.
    const auto clock_control = [&] {
        uint8_t byte = 0u;
        bus.Write16(kData, 1u);
        for (uint32_t i = 0u; i < 8u; ++i) {
            const uint16_t sio = ((0xC6u >> i) & 1u) != 0u ? 2u : 0u;
            bus.Write16(kData, static_cast<uint16_t>(4u | sio));
            bus.Write16(kData, static_cast<uint16_t>(5u | sio));
        }
        bus.Write16(0x080000C6u, 5u);
        for (uint32_t i = 0u; i < 8u; ++i) {
            bus.Write16(kData, 4u);
            bus.Write16(kData, 5u);
            byte = static_cast<uint8_t>(byte | (((bus.Read16(kData) >> 1u) & 1u) << i));
        }
        bus.Write16(0x080000C6u, 7u);
        bus.Write16(kData, 1u);
        return byte;
    };
    start(bus);
    go_on(bus, 20u);
    t.Expect(clock_control() == 0x40u && read() == 0x51u && clock_control() == 0x40u, "clock and sensor share the pins");

    // A state keeps the count, not the light.
    core.set_sunlight(0u);
    start(bus);
    go_on(bus, 0x30u);
    std::vector<uint8_t> state;
    t.Expect(core.SaveState(state, error) && go_on(bus) == 0xE9u - 0x30u, "a state in the middle of a reading");
    core.set_sunlight(100u);
    t.Expect(core.LoadState(state, error) && go_on(bus) == 0x51u - 0x30u, "goes on where it was, in the light of now: " + error);

    emugbds::ingba::MemoryBus plain;
    t.Expect(plain.LoadRom(dir / "plain.gba", error), "a cartridge without one");
    plain.set_sunlight(100u);
    start(plain);
    t.Expect(!plain.HasSolarSensor() && go_on(plain) == 256u, "never raises the flag");

    // Every cartridge known to have one: Boktai, Boktai 2 and the Japanese Boktai 3 (IDs from mGBA's overrides.c by endrift).
    // Then ones with other chips on the same pins: WarioWare Twisted (gyro), Pokemon Ruby (clock), Drill Dozer (rumble).
    for (const char* id : {"U3IJ", "U3IE", "U3IP", "U32J", "U32E", "U32P", "U33J", "RZWE", "AXVE", "V49E"}) {
        std::copy_n(id, 4u, rom.begin() + 0xAC);
        WriteFile(dir / "id.gba", rom);
        emugbds::ingba::MemoryBus cart;
        t.Expect(cart.LoadRom(dir / "id.gba", error), std::string(id) + " loads: " + error);
        cart.set_sunlight(100u);
        start(cart);
        t.Expect(go_on(cart) == (id[0] == 'U' ? 0x51u : 256u), std::string(id) + (id[0] == 'U' ? " sees the sun" : " has no light sensor"));
    }
}

// What the game sets its clock to counts from then on, also for the next session.
void TestIngbaCartRtcWrites(TestContext& t) {
    const auto dir = MakeTempRoot() / "ingba-rtc-writes";
    std::filesystem::create_directories(dir);
    std::filesystem::remove(dir / "set.rtc");
    WriteFile(dir / "set.gba", BuildSyntheticGbaRom());
    static constexpr uint8_t kSck = 1u, kSio = 2u, kCs = 4u;
    using emugbds::ingba::CartRtc;
    const auto send = [](CartRtc& rtc, const std::vector<uint8_t>& bytes) {
        rtc.WritePins(kSck);
        rtc.WritePins(kCs | kSck);
        for (const uint32_t byte : bytes) {
            for (uint32_t i = 0u; i < 8u; ++i) {
                const uint8_t sio = ((byte >> i) & 1u) != 0u ? kSio : uint8_t{0u};
                rtc.WritePins(kCs | sio);
                rtc.WritePins(kCs | kSck | sio);
            }
        }
    };
    const auto read = [&](CartRtc& rtc, uint8_t command, uint32_t count) {
        std::vector<uint8_t> bytes(count);
        send(rtc, {command});
        for (uint8_t& byte : bytes) {
            for (uint32_t i = 0u; i < 8u; ++i) {
                rtc.WritePins(kCs);
                rtc.WritePins(kCs | kSck);
                byte = static_cast<uint8_t>(byte | ((rtc.sio() ? 1u : 0u) << i));
            }
        }
        rtc.WritePins(kSck);
        return bytes;
    };
    using Bytes = std::vector<uint8_t>;
    constexpr std::time_t noon = 1767268800; // 2026-01-01 12:00, a Thursday
    emugbds::core::fixed_console_time = noon;
    std::string error;
    {
        emugbds::ingba::Core core;
        t.Expect(core.Initialize(error) && core.LoadRom(dir / "set.gba", error), "the clock's cartridge loads: " + error);
        CartRtc& rtc = const_cast<emugbds::ingba::MemoryBus&>(core.bus()).rtc();
        t.Expect(read(rtc, 0xA6u, 7u) == Bytes{0x26u, 0x01u, 0x01u, 3u, 0x92u, 0u, 0u}, "a new cartridge shows the host's time");
        send(rtc, {0x26u, 0x04u, 0x02u, 0x28u, 5u, 0x23u, 0x59u, 0x58u}); // date and time
        rtc.WritePins(kSck);
        t.Expect(read(rtc, 0xA6u, 7u) == Bytes{0x04u, 0x02u, 0x28u, 5u, 0xA3u, 0x59u, 0x58u}, "the clock shows what the game set");
        emugbds::core::fixed_console_time = noon + 2;
        t.Expect(read(rtc, 0xA6u, 7u) == Bytes{0x04u, 0x02u, 0x29u, 6u, 0u, 0u, 0u}, "and runs on from there, over a leap day");
        send(rtc, {0x66u, 0x86u, 0x15u, 0x30u}); // time only
        t.Expect(read(rtc, 0xA6u, 7u) == Bytes{0x04u, 0x02u, 0x29u, 6u, 0x06u, 0x15u, 0x30u}, "24-hour mode takes no notice of the PM flag");
        t.Expect(core.FlushSave(error), "the clock is written with the save: " + error);
    }
    emugbds::ingba::Core core;
    t.Expect(core.Initialize(error) && core.LoadRom(dir / "set.gba", error), "the next session: " + error);
    auto& bus = const_cast<emugbds::ingba::MemoryBus&>(core.bus());
    CartRtc& rtc = bus.rtc();
    t.Expect(read(rtc, 0xE6u, 3u) == Bytes{0x06u, 0x15u, 0x30u}, "goes on with the game's clock");

    // A state brings its own clock. What the game set last is in the file first, and stays there.
    const auto set_time = [&](uint8_t hour) {
        send(rtc, {0x66u, hour, 0u, 0u});
        rtc.WritePins(kSck);
    };
    const auto hour_on_disk = [&] {
        CartRtc other;
        other.Load(dir / "set.rtc");
        return read(other, 0xE6u, 3u)[0];
    };
    std::vector<uint8_t> state;
    set_time(0x08u);
    t.Expect(core.SaveState(state, error), "a state with the clock at 8: " + error);
    set_time(0x09u);
    t.Expect(core.LoadState(state, error) && read(rtc, 0xE6u, 3u)[0] == 0x08u, "the state's clock is back: " + error);
    t.Expect(hour_on_disk() == 0x09u && core.FlushSave(error) && hour_on_disk() == 0x09u, "the file keeps the newest time");
    set_time(0x10u);
    t.Expect(core.FlushSave(error) && hour_on_disk() == 0x10u, "until the game sets the clock again");
    set_time(0x11u);
    std::filesystem::remove(dir / "set.rtc");
    std::filesystem::create_directories(dir / "set.rtc" / "in the way");
    t.Expect(!core.LoadState(state, error) && read(rtc, 0xE6u, 3u)[0] == 0x11u && rtc.changed(), "a time that cannot be written stops the load");
    std::filesystem::remove_all(dir / "set.rtc");
    t.Expect(core.FlushSave(error) && hour_on_disk() == 0x11u, "and is not lost: " + error);

    // Two centuries is the most any PC can be off, in a state as in the file.
    const auto clock_of = [](int64_t offset, uint8_t weekday) {
        std::vector<uint8_t> bytes(sizeof(offset));
        std::memcpy(bytes.data(), &offset, sizeof(offset));
        bytes.push_back(weekday);
        return bytes;
    };
    const auto loads = [](const std::vector<uint8_t>& bytes) {
        emugbds::core::SettableClock clock;
        auto stream = emugbds::core::StateStream::Reader(bytes);
        clock.SyncState(stream);
        return stream.ok();
    };
    constexpr int64_t kDay = 86400;
    t.Expect(loads(clock_of(-9000 * kDay, 6u)) && !loads(clock_of(80000 * kDay, 0u)) && !loads(clock_of(INT64_MIN, 0u)) &&
        !loads(clock_of(INT64_MAX, 0u)) && !loads(clock_of(0, 7u)), "a state's clock is checked");
    send(rtc, {0x26u, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu}); // no date at all
    t.Expect(core.SaveState(state, error) && core.LoadState(state, error), "whatever the game sets can be loaded again: " + error);
    send(rtc, {0x66u, 0x06u, 0x15u, 0x30u});

    // The minute interrupt: the chip holds its pin low for 30 seconds and the cartridge inverts it, so it comes at half past.
    const auto interrupt = [&] {
        bus.Write16(0x04000202u, 0x2000u);
        t.Expect(core.RunFrame(error), "a frame: " + error);
        return (bus.Read16(0x04000202u) & 0x2000u) != 0u;
    };
    t.Expect(!interrupt(), "no interrupt unless asked for");
    send(rtc, {0x46u, 0x48u}); // control: 24 hours, once a minute
    emugbds::core::fixed_console_time = noon + 2 + 30;
    t.Expect(!interrupt(), "none at the full minute");
    emugbds::core::fixed_console_time = noon + 2 + 60;
    t.Expect(interrupt() && !interrupt(), "one 30 seconds later");
    emugbds::core::fixed_console_time = noon + 2 + 120;
    t.Expect(!interrupt(), "a whole minute between two frames shows no edge");
    send(rtc, {0x36u}); // force IRQ
    t.Expect(interrupt() && !interrupt(), "the game can ask for one at any time");
    send(rtc, {0x06u}); // force reset
    t.Expect(read(rtc, 0xC6u, 1u) == Bytes{0u} && read(rtc, 0xA6u, 7u) == Bytes{0u, 1u, 1u, 0u, 0u, 0u, 0u}, "a reset starts at 2000-01-01");
    emugbds::core::fixed_console_time = 0;
}


// WarioWare: Twisted!'s gyro and the tilt sensor of Yoshi's Universal Gravitation, read the way GBATEK shows.
void TestIngbaMotionSensors(TestContext& t) {
    const auto dir = MakeTempRoot() / "ingba-motion";
    std::filesystem::create_directories(dir);
    std::vector<uint8_t> rom = BuildSyntheticGbaRom();
    std::string error;
    const auto load = [&](emugbds::ingba::MemoryBus& bus, uint8_t letter) {
        rom[0xACu] = letter;
        WriteFile(dir / "motion.gba", rom);
        t.Expect(bus.LoadRom(dir / "motion.gba", error), "the sensor's cartridge loads: " + error);
    };
    const auto gyro = [](emugbds::ingba::MemoryBus& bus) {
        constexpr uint32_t kData = 0x080000C4u;
        bus.Write16(0x080000C8u, 1u);
        bus.Write16(0x080000C6u, 0x0Bu);
        bus.Write16(kData, 3u);
        bus.Write16(kData, 2u);
        uint32_t value = 0u;
        for (int i = 0; i < 16; ++i) {
            value = value * 2u + ((bus.Read16(kData) >> 2u) & 1u);
            bus.Write16(kData, 0u);
            bus.Write16(kData, 2u);
        }
        return value;
    };
    emugbds::ingba::MemoryBus twisted;
    load(twisted, 'R');
    t.Expect(gyro(twisted) == 0x6C0u, "the gyro at rest"); // GBATEK's readings, here and below
    twisted.set_motion(100, 0);
    t.Expect(gyro(twisted) == 0x9E3u, "a jerk clockwise");
    twisted.set_motion(-300, 0);
    t.Expect(gyro(twisted) == 0x39Du && gyro(twisted) == 0x39Du, "and the other way, no farther than it can tell");

    const auto tilt = [](emugbds::ingba::MemoryBus& bus) {
        bus.Write8(0x0E008000u, 0x55u);
        bus.Write8(0x0E008100u, 0xAAu);
        return std::array<uint32_t, 2u>{(bus.Read8(0x0E008300u) & 15u) * 256u + bus.Read8(0x0E008200u),
            (bus.Read8(0x0E008500u) & 15u) * 256u + bus.Read8(0x0E008400u)};
    };
    emugbds::ingba::MemoryBus yoshi;
    load(yoshi, 'K');
    t.Expect(tilt(yoshi) == std::array<uint32_t, 2u>{0x392u, 0x3A0u} && (yoshi.Read8(0x0E008300u) & 0x80u) != 0u, "a level console");
    yoshi.set_motion(50, -100);
    t.Expect(yoshi.Read8(0x0E008200u) == 0x92u, "a reading stays until the next one is asked for");
    t.Expect(tilt(yoshi) == std::array<uint32_t, 2u>{0x392u + 0x70u, 0x3A0u - 0xE0u}, "then it follows the console");
    yoshi.set_motion(0, 0);
    yoshi.Write8(0x0E008100u, 0xAAu);
    t.Expect(yoshi.Read8(0x0E008200u) == 0x02u, "only both writes start one");

    // The motor is on bit 3 of the same port, and neither chip notices the other.
    twisted.set_motion(100, 0);
    twisted.Write16(0x080000C4u, 8u);
    t.Expect(twisted.rumble_active(), "bit 3 starts the motor");
    twisted.Write16(0x080000C6u, 3u);
    t.Expect(!twisted.rumble_active(), "but not as an input");
    twisted.Write16(0x080000C6u, 0x0Bu);
    twisted.Write16(0x080000C4u, 0x0Bu);
    twisted.Write16(0x080000C4u, 0x0Au);
    uint32_t reading = 0u;
    for (int i = 0; i < 16; ++i) {
        reading = reading * 2u + ((twisted.Read16(0x080000C4u) >> 2u) & 1u);
        twisted.Write16(0x080000C4u, 8u);
        twisted.Write16(0x080000C4u, 0x0Au);
    }
    t.Expect(reading == 0x9E3u && twisted.rumble_active(), "the gyro is read while the motor runs");
    twisted.Write16(0x080000C4u, 2u);
    t.Expect(!twisted.rumble_active() && twisted.rumble_latched(), "clearing the bit stops live rumble but keeps the frame latch");
    twisted.ResetRumbleLatch();
    t.Expect(!twisted.rumble_latched(), "resetting the frame latch clears it for the next frame");
    emugbds::ingba::MemoryBus sunny;
    load(sunny, 'U');
    sunny.Write16(0x080000C6u, 0x0Fu);
    sunny.Write16(0x080000C4u, 8u);
    t.Expect(!sunny.rumble_active() && !sunny.rumble_latched(), "on a solar cartridge that pin is the sensor's");

    emugbds::ingba::MemoryBus plain;
    load(plain, 'A');
    plain.set_motion(100, 100);
    t.Expect(tilt(plain) == std::array<uint32_t, 2u>{0xFFFu, 0xFFFu} && (gyro(plain) & 0xFFFu) != 0x9E3u, "other cartridges have neither");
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

// The serial port with nothing plugged in. What the registers read is from mGBA's test suite, which has it from a console.
void TestIngbaSerialPort(TestContext& t) {
    const auto core = RunGbaProgram(t, "serial", BuildProgramGbaRom({EncodeBranchRelativeWords(-2)}));
    auto& bus = const_cast<emugbds::ingba::MemoryBus&>(core->bus());
    struct Mode {
        const char* name;
        uint16_t siocnt, rcnt;            // which select it
        uint16_t reads_siocnt, reads_rcnt; // after everything was set
        uint16_t reads_data;               // 400012Ah
        bool data32;
    };
    for (const Mode& m : {Mode{"8-bit", 0x0000u, 0x0000u, 0x4F8Fu, 0x01FDu, 0xFFFFu, false}, {"32-bit", 0x1000u, 0x0000u, 0x5F8Fu, 0x01FDu, 0xFFFFu, true},
             {"multi-player", 0x2000u, 0x0000u, 0x6F8Fu, 0x01FFu, 0xFFFFu, false}, {"UART", 0x3000u, 0x0000u, 0x7FAFu, 0x01FFu, 0u, false},
             {"general-purpose", 0x0000u, 0x8000u, 0x4F8Fu, 0x81FFu, 0xFFFFu, false}, {"JOY bus", 0x0000u, 0xC000u, 0x4F8Fu, 0xC1FCu, 0xFFFFu, false}}) {
        const std::string name = std::string(m.name) + " mode: ";
        bus.Write16(0x04000134u, static_cast<uint16_t>(m.rcnt | 0x3FFFu));
        bus.Write16(0x04000128u, static_cast<uint16_t>(m.siocnt | 0xCFFFu));
        for (const uint32_t address : {0x04000120u, 0x04000122u, 0x04000124u, 0x04000126u, 0x0400012Au, 0x04000140u, 0x04000150u, 0x04000154u}) {
            bus.Write16(address, 0xFFFFu);
        }
        t.Expect(bus.Read16(0x04000128u) == m.reads_siocnt && bus.Read16(0x04000134u) == m.reads_rcnt, name + "SIOCNT and RCNT");
        t.Expect(bus.Read16(0x04000120u) == (m.data32 ? 0xFFFFu : 0u) && bus.Read16(0x04000124u) == 0u, name + "the received data");
        t.Expect(bus.Read16(0x0400012Au) == m.reads_data, name + "the data to send");
        t.Expect(bus.Read16(0x04000140u) == 0x40u && bus.Read16(0x04000150u) == 0u && bus.Read16(0x04000154u) == 0u, name + "the JOY bus registers");
        bus.Write32(0x04000120u, 0u);
        bus.Write16(0x04000128u, 0u);
    }

    // The GBA's own clock sends without a partner, and nothing holds the data line down.
    bus.Write16(0x04000134u, 0u);
    t.Expect(bus.Read16(0x04000134u) == 0x0005u, "SO is low until SIOCNT bit 3 says otherwise");
    for (const auto& [siocnt, cycles] : {std::pair<uint16_t, uint32_t>{0x4001u, 8u * 64u}, {0x4003u, 8u * 8u}, {0x5001u, 32u * 64u}, {0x5003u, 32u * 8u}}) {
        const std::string name = "a transfer of " + std::to_string(cycles) + " cycles ";
        bus.Write16(0x04000202u, 0xFFFFu);
        bus.Write16(0x04000128u, siocnt);
        bus.Write32(0x04000120u, 0x12345678u);
        bus.Write16(0x0400012Au, 0x0055u);
        bus.Write16(0x04000128u, static_cast<uint16_t>(siocnt | 0x80u));
        bus.Elapse(cycles + 5u);
        t.Expect((bus.Read16(0x04000128u) & 0x80u) != 0u && (bus.Read16(0x04000202u) & 0x80u) == 0u, name + "is not over early");
        std::vector<uint8_t> state;
        std::string error;
        t.Expect(core->SaveState(state, error), name + "is saved: " + error);
        for (const bool loaded : {false, true}) {
            t.Expect(!loaded || core->LoadState(state, error), name + "goes on from a state: " + error);
            bus.Elapse(1u);
            t.Expect((bus.Read16(0x04000128u) & 0x80u) == 0u && (bus.Read16(0x04000202u) & 0x80u) != 0u, name + "ends with an interrupt");
            t.Expect((siocnt & 0x1000u) != 0u ? bus.Read32(0x04000120u) == 0xFFFFFFFFu : bus.Read16(0x0400012Au) == 0x00FFu, name + "brings in ones");
        }
    }
    bus.Write16(0x04000202u, 0xFFFFu);
    bus.Write16(0x04000128u, 0x1003u);
    bus.Write16(0x04000128u, 0x1083u);
    bus.Elapse(1000u);
    t.Expect((bus.Read16(0x04000128u) & 0x80u) == 0u && (bus.Read16(0x04000202u) & 0x80u) == 0u, "SIOCNT bit 14 is what asks for the interrupt");
    bus.Write16(0x04000128u, 0x5000u);
    bus.Write16(0x04000128u, 0x5080u);
    bus.Elapse(280896u);
    t.Expect((bus.Read16(0x04000128u) & 0x80u) != 0u && (bus.Read16(0x04000202u) & 0x80u) == 0u, "one that waits for the other console's clock waits");
}

// Up to four consoles on one Multi-Player cable, in one thread.
struct MultiplayerHub {
    struct End final : emugbds::ingba::MultiplayerLink {
        MultiplayerHub* hub = nullptr;
        std::vector<emugbds::ingba::MultiplayerPacket> inbox;
        bool here = false;
        uint8_t mode = 2u;
        void SelectMode(uint8_t value) override { mode = value; }
        emugbds::ingba::MultiplayerSeat Exchange(const std::vector<emugbds::ingba::MultiplayerPacket>& sent,
                                                 std::vector<emugbds::ingba::MultiplayerPacket>& received) override {
            here = true;
            received = std::exchange(inbox, {});
            emugbds::ingba::MultiplayerSeat seat{0u, 0u};
            for (End& end : hub->ends) {
                if (&end == this) {
                    seat.id = seat.count;
                    seat.slot = static_cast<uint8_t>(&end - hub->ends.data());
                } else if (end.here && end.mode == mode) {
                    end.inbox.insert(end.inbox.end(), sent.begin(), sent.end());
                }
                seat.count = static_cast<uint8_t>(seat.count + (end.here && end.mode == mode ? 1u : 0u));
            }
            return seat;
        }
        void Leave() override {
            here = false;
            inbox.clear();
        }
    };
    std::array<End, 4u> ends;
    MultiplayerHub() {
        for (End& end : ends) {
            end.hub = this;
        }
    }
};

struct SerialPair {
    MultiplayerHub hub;
    std::array<std::unique_ptr<emugbds::ingba::Core>, 2> cores;
    std::array<emugbds::ingba::MemoryBus*, 2> bus{};
    explicit SerialPair(TestContext& t) {
        for (size_t i = 0; i < 2; ++i) {
            cores[i] = RunGbaProgram(t, "serial-pair", BuildProgramGbaRom({EncodeBranchRelativeWords(-2)}));
            bus[i] = const_cast<emugbds::ingba::MemoryBus*>(&cores[i]->bus());
            cores[i]->SetLink(&hub.ends[i]);
            bus[i]->Write16(0x04000134u, 0u);
        }
    }
    ~SerialPair() { for (auto& core : cores) core->SetLink(nullptr); }
    void Run(uint32_t cycles) {
        while (cycles != 0u) {
            const uint32_t step = std::min(cycles, 64u);
            for (auto* b : bus) b->Elapse(step);
            cycles -= step;
        }
    }
    uint32_t RfuWord(size_t i, uint32_t word, bool external = false) {
        bus[i]->Write32(0x04000120u, word);
        bus[i]->Write16(0x04000128u, external ? 0x5082u : 0x5083u);
        Run(320u);
        return bus[i]->Read32(0x04000120u);
    }
    std::vector<uint32_t> Command(TestContext& t, size_t i, uint8_t command, std::vector<uint32_t> parameters = {}) {
        t.Expect(RfuWord(i, 0x99660000u | (static_cast<uint32_t>(parameters.size()) << 8u) | command) == 0x80000000u, "RFU command accepted");
        for (auto p : parameters) t.Expect(RfuWord(i, p) == 0x80000000u, "RFU parameter accepted");
        const uint32_t ack = RfuWord(i, 0x80000000u);
        t.Expect((ack & 0xFFFF00FFu) == (0x99660080u | command), "RFU command acknowledgment");
        std::vector<uint32_t> reply;
        for (uint32_t n = (ack >> 8u) & 0xFFu; n != 0u; --n) reply.push_back(RfuWord(i, 0x80000000u));
        return reply;
    }
};

void TestIngbaNormalLink(TestContext& t) {
    SerialPair pair(t);
    constexpr uint32_t control = 0x04000128u, data8 = 0x0400012Au, data32 = 0x04000120u, flags = 0x04000202u;
    for (const uint16_t mode : {0u, 0x1000u}) {
        for (size_t master : {0u, 1u}) {
            const size_t slave = 1u - master;
            pair.bus[master]->Write16(control, static_cast<uint16_t>(mode | 0x4003u));
            pair.bus[slave]->Write16(control, static_cast<uint16_t>(mode | 0x4000u)); // slave baud ignored
            if (mode != 0u || master != 0u) pair.Run(8192u); // the first transfer must discover a newly attached peer
            bool all = true;
            for (uint32_t n = 0; n < 64u; ++n) {
                const std::array<uint32_t, 2> words{0x12345600u + n, 0xA5C380FFu - n};
                for (size_t i = 0; i < 2; ++i) {
                    pair.bus[i]->Write16(flags, 0xFFFFu);
                    if (mode != 0u) pair.bus[i]->Write32(data32, words[i]);
                    else pair.bus[i]->Write16(data8, static_cast<uint16_t>(words[i] & 0xFFu));
                }
                pair.bus[slave]->Write16(control, static_cast<uint16_t>(mode | 0x4080u));
                pair.bus[master]->Write16(control, static_cast<uint16_t>(mode | 0x4083u));
                pair.Run(16384u);
                for (size_t i = 0; i < 2; ++i) {
                    const uint32_t got = mode != 0u ? pair.bus[i]->Read32(data32) : pair.bus[i]->Read16(data8);
                    all = all && got == (mode != 0u ? words[1u - i] : words[1u - i] & 0xFFu) &&
                        (pair.bus[i]->Read16(control) & 0x80u) == 0u && (pair.bus[i]->Read16(flags) & 0x80u) != 0u;
                }
            }
            t.Expect(all, "Normal link consecutive values/Start/IRQ: mode " + std::to_string(mode) + ", master " + std::to_string(master));
        }
    }
    pair.bus[0]->Write16(control, 0x4003u);
    pair.bus[1]->Write16(control, 0x4002u);
    pair.Run(8192u);
    t.Expect((pair.bus[0]->Read16(control) & 4u) == 0u, "Normal SI sees the other console's idle SO low");
    pair.bus[1]->Write16(control, 0x400Au);
    pair.Run(8192u);
    t.Expect((pair.bus[0]->Read16(control) & 4u) != 0u && (pair.bus[0]->Read16(0x04000134u) & 4u) != 0u,
        "Normal SIOCNT and RCNT follow the peer's SO high");
    pair.bus[1]->Write16(control, 0x4002u);
    pair.bus[0]->Write16(data8, 0xAAu);
    pair.bus[1]->Write16(data8, 0xBBu);
    pair.bus[1]->Write16(control, 0x4082u);
    pair.bus[0]->Write16(control, 0x4083u);
    for (uint32_t n = 0; n < 256u && (pair.bus[1]->Read16(control) & 0x80u) != 0u; ++n) pair.Run(64u);
    pair.bus[1]->Write16(flags, 0xFFFFu);
    pair.bus[1]->Write16(data8, 0xCCu);
    pair.bus[1]->Write16(control, 0x4082u);
    pair.Run(8192u);
    t.Expect(pair.bus[0]->Read16(data8) == 0xBBu && (pair.bus[1]->Read16(control) & 0x80u) != 0u &&
        (pair.bus[1]->Read16(flags) & 0x80u) == 0u, "retries cannot consume a rearmed slave's next word or repeat its IRQ");
    for (size_t i = 0; i < 2; ++i) {
        pair.bus[i]->Write16(control, i == 0u ? 0x1003u : 0x1000u);
        pair.bus[i]->Write16(flags, 0xFFFFu);
        pair.bus[i]->Write32(data32, i == 0u ? 0x12345678u : 0x89ABCDEFu);
    }
    pair.Run(8192u);
    pair.bus[1]->Write16(control, 0x1080u);
    pair.bus[0]->Write16(control, 0x1083u);
    pair.Run(16384u);
    t.Expect(pair.bus[0]->Read32(data32) == 0x89ABCDEFu && pair.bus[1]->Read32(data32) == 0x12345678u &&
        ((pair.bus[0]->Read16(flags) | pair.bus[1]->Read16(flags)) & 0x80u) == 0u, "Normal link honors IRQ disabled");
    pair.cores[1]->SetLink(nullptr);
    pair.bus[0]->Write16(control, 0x0003u);
    pair.bus[0]->Write16(control, 0x0083u);
    pair.Run(65536u);
    t.Expect((pair.bus[0]->Read16(control) & 0x80u) == 0u && (pair.bus[0]->Read16(data8) & 0xFFu) == 0xFFu, "disconnected master returns ones with a bounded wait");
    pair.bus[0]->Write16(control, 0x4000u);
    pair.bus[0]->Write16(flags, 0xFFFFu);
    pair.bus[0]->Write16(control, 0x4080u);
    pair.Run(65536u);
    t.Expect((pair.bus[0]->Read16(control) & 0x80u) != 0u && (pair.bus[0]->Read16(flags) & 0x80u) == 0u, "disconnected external-clock slave waits without IRQ");
}

void TestIngbaUartLink(TestContext& t) {
    SerialPair pair(t);
    constexpr uint32_t control = 0x04000128u, data = 0x0400012Au, flags = 0x04000202u;
    for (auto* b : pair.bus) b->Write16(control, 0x7C83u); // TX/RX, 8-bit, IRQ, fastest baud
    pair.Run(8192u);
    pair.bus[0]->Write16(data, 0xA5u);
    t.Expect((pair.bus[0]->Read16(control) & 0x10u) != 0u, "UART transmit register full while shifting");
    pair.bus[1]->Write16(data, 0x5Au);
    pair.Run(8192u);
    for (size_t i = 0; i < 2; ++i) {
        t.Expect((pair.bus[i]->Read16(control) & 0x30u) == 0u && (pair.bus[i]->Read16(flags) & 0x80u) != 0u, "UART received byte clears RX empty, TX is ready and serial IRQ is set");
        t.Expect(pair.bus[i]->Read16(data) == (i == 0u ? 0x5Au : 0xA5u) && (pair.bus[i]->Read16(control) & 0x20u) != 0u, "UART data read consumes one byte");
    }
    for (auto* b : pair.bus) { b->Write16(control, 0x3D03u); b->Write16(flags, 0xFFFFu); } // FIFO, 7-bit, no IRQ
    for (uint16_t i = 0; i < 5; ++i) pair.bus[0]->Write16(data, static_cast<uint16_t>(0xF0u + i));
    pair.Run(32768u);
    t.Expect((pair.bus[1]->Read16(control) & 0x40u) != 0u && (pair.bus[1]->Read16(control) & 0x40u) == 0u, "UART overrun is bounded and error clears on control read");
    bool ordered = true;
    for (uint16_t i = 0; i < 4; ++i) {
        const uint16_t value = pair.bus[1]->Read16(data);
        t.Expect(value == 0x70u + i, "UART FIFO byte " + std::to_string(i) + " = " + std::to_string(value));
        ordered = ordered && value == 0x70u + i;
    }
    t.Expect(ordered && (pair.bus[1]->Read16(control) & 0x20u) != 0u && (pair.bus[1]->Read16(flags) & 0x80u) == 0u, "UART FIFO preserves order, masks to seven bits and honors IRQ disable");
    pair.bus[1]->Write16(control, 0x3403u); // RX disabled
    pair.bus[0]->Write16(data, 0x66u);
    pair.Run(8192u);
    t.Expect((pair.bus[1]->Read16(control) & 0x20u) != 0u, "UART ignores incoming bytes when receiver disabled");
    pair.Run(8192u);
    pair.bus[0]->Write16(control, 0x3C87u); // use CTS
    pair.bus[0]->Write16(data, 0xD5u);
    pair.Run(16384u);
    t.Expect((pair.bus[0]->Read16(control) & 0x10u) != 0u && (pair.bus[1]->Read16(control) & 0x20u) != 0u,
        "UART CTS keeps a queued byte until peer receiver is ready");
    pair.bus[1]->Write16(control, 0x3883u);
    pair.Run(16384u);
    t.Expect(pair.bus[1]->Read16(data) == 0xD5u && (pair.bus[0]->Read16(control) & 0x10u) == 0u,
        "UART CTS resumes transmission after receive-enable");
    pair.bus[0]->Write8(data + 1u, 0xFFu);
    pair.Run(8192u);
    t.Expect((pair.bus[1]->Read16(control) & 0x20u) != 0u, "UART unused high byte cannot enqueue a transmit byte");
}

void TestIngbaWirelessAdapter(TestContext& t) {
    SerialPair pair(t);
    for (size_t i = 0; i < 2; ++i) {
        pair.bus[i]->SetWirelessAdapter(true);
        pair.bus[i]->Write16(0x04000128u, 0x5003u);
        pair.Run(8192u);
        // Wake sequence must tolerate repeated 80A2 writes like retail games send.
        for (const uint16_t rcnt : {0x8000u, 0x80A0u, 0x80A2u, 0x80A2u, 0x80A0u}) {
            pair.bus[i]->Write16(0x04000134u, rcnt);
            if (rcnt == 0x80A2u) pair.Run(8192u);
        }
        pair.bus[i]->Write16(0x04000128u, 0x5003u);
        pair.bus[i]->Write16(0x04000134u, 0u);
        t.Expect((pair.bus[i]->Read16(0x04000128u) & 4u) != 0u, "RFU SI is high while SO is low");
        pair.bus[i]->Write16(0x04000128u, 0x500Bu);
        t.Expect((pair.bus[i]->Read16(0x04000128u) & 4u) == 0u, "RFU SI goes low when SO is driven high");
        pair.bus[i]->Write16(0x04000128u, 0x5003u);
        constexpr uint32_t login[] = {0x0000494Eu, 0xB6B1494Eu, 0xB6B1544Eu, 0xABB1544Eu, 0xABB14E45u, 0xB1BA4E45u, 0xB1BA4F44u, 0xB0BB4F44u, 0xB0BB8001u};
        uint16_t previous = 0;
        for (const auto word : login) {
            const uint32_t got = pair.RfuWord(i, word);
            t.Expect((got >> 16u) == (word & 0xFFFFu) && static_cast<uint16_t>(got) == static_cast<uint16_t>(~previous), "RFU login complements previous halfword and returns adapter key/ID");
            previous = static_cast<uint16_t>(word);
        }
        pair.Command(t, i, 0x10u);
        pair.Command(t, i, 0x17u, {0x003C0420u});
    }
    const auto status = pair.Command(t, 0, 0x13u);
    t.Expect(status.size() == 1u && (status[0] >> 16u) == 0x61F1u, "RFU adapter system status has its own identifier");
    const std::vector<uint32_t> broadcast{0x00001234u, 0x454D4147u, 0x414E2045u, 0x0000454Du, 0x52455355u, 0x00000031u};
    pair.Command(t, 0, 0x16u, broadcast);
    pair.Command(t, 0, 0x19u);
    pair.Command(t, 1, 0x1Cu);
    pair.Run(131072u);
    const auto directory = pair.Command(t, 1, 0x1Du);
    t.Expect(directory.size() == 7u && std::equal(broadcast.begin(), broadcast.end(), directory.begin() + (directory.empty() ? 0 : 1)), "RFU client scan discovers host game/user broadcast");
    if (directory.size() == 7u) {
        pair.Command(t, 1, 0x1Fu, {directory[0]});
        pair.Run(16384u);
        const auto connected = pair.Command(t, 1, 0x20u);
        t.Expect(connected.size() == 1u && (connected[0] & 0xFF0000u) == 0u, "RFU selection connects client to advertising host");
        const auto clients = pair.Command(t, 0, 0x1Au);
        t.Expect(clients.size() == 1u && clients[0] != directory[0], "RFU host sees connected client identifier");
        for (size_t sender : {0u, 1u}) {
            const std::vector<uint32_t> packet{8u, 0x12345678u + static_cast<uint32_t>(sender), 0xA5F00D5Au};
            pair.Command(t, sender, 0x24u, packet);
            pair.Run(16384u);
            t.Expect(pair.Command(t, 1u - sender, 0x26u) == packet, "RFU data packet crosses air in either direction");
            t.Expect(pair.Command(t, 1u - sender, 0x26u).empty(), "RFU received packet consumed exactly once");
        }
        pair.Command(t, 1, 0x25u, {4u, 0xCAFEBABEu});
        t.Expect(pair.RfuWord(1, 0x80000000u, true) == 0x99660028u, "RFU external clock notification completes with IRQ");
        pair.Run(16384u);
        t.Expect(pair.Command(t, 0, 0x26u) == std::vector<uint32_t>({4u, 0xCAFEBABEu}), "RFU clock handoff also carries payload");
        pair.Command(t, 1, 0x30u, {1u});
        pair.Run(16384u);
        t.Expect(pair.Command(t, 0, 0x1Au).empty(), "RFU disconnect removes client");
    }
    // No new fields in the state layout: a v22 or v23 core state still loads with the selected accessory.
    pair.cores[0]->SetWirelessAdapter(true);
    std::vector<uint8_t> state;
    std::string error;
    t.Expect(pair.cores[0]->SaveState(state, error), "RFU state saved: " + error);
    for (uint32_t version : {22u, 23u}) {
        auto old = state;
        WriteLe32(old, 4u, version);
        uint64_t hash = 0xCBF29CE484222325u;
        for (size_t j = 0; j < old.size() - 8u; ++j) hash = (hash ^ old[j]) * 0x100000001B3u;
        std::memcpy(old.data() + old.size() - 8u, &hash, 8u);
        t.Expect(pair.cores[0]->LoadState(old, error), "v22/v23 state loads with RFU: " + error);
    }
    pair.cores[0]->SetLink(nullptr);
    pair.cores[0]->SetWirelessAdapter(true);
    pair.bus[0]->Write16(0x04000128u, 0x5003u);
    for (const uint32_t word : {0x0000494Eu, 0xB6B1494Eu, 0xB6B1544Eu, 0xABB1544Eu, 0xABB14E45u,
             0xB1BA4E45u, 0xB1BA4F44u, 0xB0BB4F44u, 0xB0BB8001u}) {
        pair.bus[0]->Write32(0x04000120u, word);
        pair.bus[0]->Write16(0x04000128u, 0x5083u);
        pair.bus[0]->Elapse(320u);
    }
    pair.bus[0]->Write32(0x04000120u, 0x99660010u);
    pair.bus[0]->Write16(0x04000128u, 0x5083u);
    pair.bus[0]->Elapse(261u);
    t.Expect((pair.bus[0]->Read16(0x04000128u) & 0x80u) != 0u, "selected offline RFU transfer does not complete early");
    pair.bus[0]->Elapse(1u);
    t.Expect(pair.bus[0]->Read32(0x04000120u) == 0x80000000u && (pair.bus[0]->Read16(0x04000128u) & 0x80u) == 0u,
        "selected RFU answers local commands even when Multiplayer is disabled");
}

void TestIngbaMultiplayer(TestContext& t) {
    constexpr uint32_t kMulti = 0x04000120u, kSioCnt = 0x04000128u, kSend = 0x0400012Au, kRcnt = 0x04000134u, kIf = 0x04000202u;
    MultiplayerHub hub;
    std::array<std::unique_ptr<emugbds::ingba::Core>, 4u> gba;
    std::array<emugbds::ingba::MemoryBus*, 4u> bus{};
    for (size_t i = 0u; i < gba.size(); ++i) {
        gba[i] = RunGbaProgram(t, "multiplayer", BuildProgramGbaRom({EncodeBranchRelativeWords(-2)}));
        bus[i] = const_cast<emugbds::ingba::MemoryBus*>(&gba[i]->bus());
        bus[i]->Write16(kRcnt, 0u);
    }
    const auto run = [&](uint32_t cycles) {
        for (; cycles != 0u; cycles -= 64u) {
            for (auto* b : bus) {
                b->Elapse(64u);
            }
        }
    };
    const auto multi = [&](size_t i) { return bus[i]->Read32(kMulti) | (uint64_t{bus[i]->Read32(kMulti + 4u)} << 32u); };
    const auto busy = [&](size_t i) { return (bus[i]->Read16(kSioCnt) & 0x80u) != 0u; };
    const auto irq = [&](size_t i) { return (bus[i]->Read16(kIf) & 0x80u) != 0u; };
    const auto start = [&](uint16_t siocnt, std::initializer_list<uint16_t> words) {
        size_t i = 0u;
        for (const uint16_t word : words) {
            bus[i]->Write16(kSend, word);
            bus[i++]->Write16(kIf, 0xFFFFu);
        }
        bus[0]->Write16(kSioCnt, static_cast<uint16_t>(siocnt | 0x80u));
    };

    // A cable with nobody at the other end is no cable.
    gba[0]->SetLink(&hub.ends[0]);
    bus[0]->Write16(kSioCnt, 0x6003u);
    run(8192u);
    t.Expect(bus[0]->Read16(kSioCnt) == 0x600Fu && bus[0]->Read16(kRcnt) == 0x000Fu, "alone: the registers of an empty port");
    start(0x6003u, {0x1111u});
    run(280896u);
    t.Expect(busy(0u) && !irq(0u), "alone: a transfer never ends");
    bus[0]->Write16(kSioCnt, 0x6003u);

    gba[1]->SetLink(&hub.ends[1]);
    run(8192u);
    t.Expect(bus[0]->Read16(kSioCnt) == 0x600Fu, "a console in another mode is not there");
    bus[1]->Write16(kSioCnt, 0x6003u);
    run(8192u);
    t.Expect(bus[0]->Read16(kSioCnt) == 0x600Bu && bus[1]->Read16(kSioCnt) == 0x601Fu, "the parent is player 0, the child player 1, and both are ready");
    t.Expect(bus[0]->Read16(kRcnt) == 0x000Bu && bus[1]->Read16(kRcnt) == 0x000Fu, "RCNT shows SI too");

    start(0x6003u, {0xA5A5u, 0x3C3Cu});
    t.Expect(busy(0u) && multi(0u) == ~uint64_t{0}, "the received words are FFFFh while it runs");
    run(4096u);
    t.Expect(busy(0u) && busy(1u) && !irq(0u) && !irq(1u), "both consoles are busy");
    run(4096u);
    t.Expect(multi(0u) == 0xFFFFFFFF3C3CA5A5ull && multi(1u) == multi(0u), "both get both words, and FFFFh for the empty seats");
    t.Expect(!busy(0u) && !busy(1u) && irq(0u) && irq(1u), "both get the interrupt");

    bus[1]->Write16(kSioCnt, 0x2003u);
    start(0x2003u, {1u, 2u});
    run(8192u);
    t.Expect(multi(1u) == 0xFFFFFFFF00020001ull && !irq(0u) && !irq(1u), "SIOCNT bit 14 is what asks for the interrupt");
    bus[1]->Write16(kSioCnt, 0x6083u);
    run(8192u);
    t.Expect(!busy(1u) && !busy(0u) && !irq(0u), "a child cannot start");

    // One after the other, as fast as the game sees the last one end; the child has its next word ready a little later.
    bool all = true;
    bus[1]->Write16(kSend, 0x8000u);
    for (uint32_t i = 0u; i < 256u; ++i) {
        bus[0]->Write16(kSend, static_cast<uint16_t>(i));
        bus[0]->Write16(kSioCnt, 0x6083u);
        bus[1]->Write16(kIf, 0xFFFFu);
        bool answered = false;
        for (uint32_t wait = 0u; wait < 1024u && (busy(0u) || !answered); ++wait) {
            run(64u);
            if (!answered && irq(1u)) {
                answered = true;
                all = all && multi(1u) == (0xFFFFFFFF80000000ull | (i << 16u) | i);
                bus[1]->Write16(kSend, static_cast<uint16_t>(0x8001u + i));
            }
        }
        all = all && answered && !busy(0u) && multi(0u) == (0xFFFFFFFF80000000ull | (i << 16u) | i);
    }
    t.Expect(all, "256 transfers in a row lose and repeat nothing");

    // A state from the middle: the parent sends its word again.
    start(0x6003u, {0x1234u, 0x5678u});
    run(1024u);
    std::vector<uint8_t> state;
    std::string error;
    t.Expect(gba[0]->SaveState(state, error) && gba[0]->LoadState(state, error), "a state during a transfer: " + error);
    run(65536u);
    t.Expect(!busy(0u) && !busy(1u) && multi(0u) == 0xFFFFFFFF56781234ull && multi(1u) == multi(0u), "goes on with it");

    for (size_t i = 2u; i < 4u; ++i) {
        gba[i]->SetLink(&hub.ends[i]);
        bus[i]->Write16(kSioCnt, 0x6003u);
    }
    run(8192u);
    t.Expect(bus[2]->Read16(kSioCnt) == 0x602Fu && bus[3]->Read16(kSioCnt) == 0x603Fu, "players 2 and 3");
    start(0x6003u, {0x000Au, 0x000Bu, 0x000Cu, 0x000Du});
    run(16384u);
    t.Expect(multi(0u) == 0x000D000C000B000Aull && multi(1u) == multi(0u) && multi(2u) == multi(0u) && multi(3u) == multi(0u) &&
        irq(0u) && irq(1u) && irq(2u) && irq(3u), "four consoles share four words");

    start(0x6000u, {1u, 2u, 3u, 4u});
    run(8192u);
    for (size_t i = 1u; i < 4u; ++i) {
        gba[i]->SetLink(nullptr);
    }
    run(8192u);
    t.Expect(!busy(0u) && irq(0u) && bus[0]->Read16(kSioCnt) == 0x600Cu, "pulling the cable ends the transfer");
    bus[1]->Write16(kSioCnt, 0x6083u);
    run(65536u);
    t.Expect(bus[1]->Read16(kSioCnt) == 0x608Fu, "without a cable all is as before");
    gba[0]->SetLink(nullptr); // the hub goes first
}

#ifdef _WIN32
void TestIngbaSerialWindows(TestContext& t) {
    const auto dir = MakeTempRoot() / "ingba-serial-windows";
    const auto rom = BuildProgramGbaRom({EncodeBranchRelativeWords(-2)});
    WriteFile(dir / "a.gba", rom);
    WriteFile(dir / "b.gba", rom);
    std::array<emugbds::cores::InHouseGbaCoreAdapter, 2> gba;
    std::array<emugbds::ingba::MemoryBus*, 2> bus{};
    std::string error;
    bool booted = true;
    for (size_t i = 0; i < 2; ++i) {
        emugbds::core::BootRequest request;
        request.local_wireless = true;
        request.lan_peer_ip = "127.0.0.1";
        request.lan_player_slot = static_cast<int>(i + 1u);
        booted = booted && gba[i].Configure(request, error) && gba[i].LoadPrimaryRom(dir / (i == 0u ? "a.gba" : "b.gba"), error);
        if (booted) bus[i] = const_cast<emugbds::ingba::MemoryBus*>(&gba[i].core().bus());
    }
    t.Expect(booted, "serial loopback adapters boot: " + error);
    if (!booted) return;
    std::array<std::atomic<uint32_t>, 2> progress{};
    std::atomic<bool> abort{false};
    std::array<bool, 2> normal{true, true}, uart{true, true}, rfu{true, true};
    const auto window = [&](size_t i) {
        auto& b = *bus[i];
        uint32_t stage = 0;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        const auto alive = [&] {
            if (std::chrono::steady_clock::now() >= deadline) abort = true;
            return !abort.load();
        };
        const auto barrier = [&] {
            progress[i] = ++stage;
            while (alive() && progress[1u - i] < stage) b.Elapse(64u);
        };
        b.Write16(0x04000134u, 0u);
        for (const uint16_t mode : {0u, 0x1000u}) {
            b.Write16(0x04000128u, static_cast<uint16_t>(mode | 0x4002u | (i == 0u ? 1u : 0u)));
            barrier();
            for (uint32_t tick = 0; tick < 128u && alive(); ++tick) b.Elapse(2048u);
            for (uint32_t n = 0; n < 16u && alive(); ++n) {
                const uint32_t own = (i == 0u ? 0x12345600u : 0xFEDCBA80u) + n;
                b.Write16(0x04000202u, 0xFFFFu);
                if (mode != 0u) b.Write32(0x04000120u, own);
                else b.Write16(0x0400012Au, static_cast<uint16_t>(own & 0xFFu));
                if (i != 0u) b.Write16(0x04000128u, static_cast<uint16_t>(mode | 0x4082u));
                barrier();
                if (i == 0u) b.Write16(0x04000128u, static_cast<uint16_t>(mode | 0x4083u));
                while (alive() && (b.Read16(0x04000128u) & 0x80u) != 0u) b.Elapse(64u);
                const uint32_t expected = (i == 0u ? 0xFEDCBA80u : 0x12345600u) + n;
                const uint32_t received = mode != 0u ? b.Read32(0x04000120u) : b.Read16(0x0400012Au);
                normal[i] = normal[i] && received == (mode != 0u ? expected : expected & 0xFFu) && (b.Read16(0x04000202u) & 0x80u) != 0u;
                barrier();
            }
        }
        b.Write16(0x04000128u, 0x7C83u);
        barrier();
        for (uint32_t tick = 0; tick < 64u && alive(); ++tick) b.Elapse(2048u);
        b.Write16(0x04000202u, 0xFFFFu);
        barrier();
        b.Write16(0x0400012Au, static_cast<uint16_t>(i == 0u ? 0xA5u : 0x5Au));
        while (alive() && (b.Read16(0x04000128u) & 0x20u) != 0u) b.Elapse(64u);
        uart[i] = b.Read16(0x0400012Au) == (i == 0u ? 0x5Au : 0xA5u) && (b.Read16(0x04000202u) & 0x80u) != 0u;
        barrier();
        // The same real socket pair also carries RFU advertisements, connection requests and packet payloads.
        b.SetWirelessAdapter(true);
        for (const uint16_t value : {0x8000u, 0x80A0u, 0x80A2u, 0x80A0u}) b.Write16(0x04000134u, value);
        b.Write16(0x04000128u, 0x5003u);
        b.Write16(0x04000134u, 0u);
        const auto transfer = [&](uint32_t word) {
            b.Write32(0x04000120u, word);
            b.Write16(0x04000128u, 0x5083u);
            b.Elapse(320u);
            return b.Read32(0x04000120u);
        };
        const auto command = [&](uint8_t cmd, const std::vector<uint32_t>& params) {
            rfu[i] = rfu[i] && transfer(0x99660000u | (static_cast<uint32_t>(params.size()) << 8u) | cmd) == 0x80000000u;
            for (auto word : params) transfer(word);
            const uint32_t ack = transfer(0x80000000u);
            rfu[i] = rfu[i] && (ack & 0xFFFF00FFu) == (0x99660080u | cmd);
            std::vector<uint32_t> result;
            for (uint32_t n = (ack >> 8u) & 0xFFu; n != 0u; --n) result.push_back(transfer(0x80000000u));
            return result;
        };
        for (const uint32_t word : {0x0000494Eu, 0xB6B1494Eu, 0xB6B1544Eu, 0xABB1544Eu, 0xABB14E45u,
                 0xB1BA4E45u, 0xB1BA4F44u, 0xB0BB4F44u, 0xB0BB8001u}) transfer(word);
        command(0x10u, {});
        barrier();
        if (i == 0u) {
            command(0x16u, {0x1234u, 1u, 2u, 3u, 4u, 5u});
            command(0x19u, {});
        } else command(0x1Cu, {});
        barrier();
        for (uint32_t tick = 0; tick < 128u && alive(); ++tick) b.Elapse(2048u);
        if (i == 1u) {
            const auto directory = command(0x1Du, {});
            rfu[i] = rfu[i] && directory.size() == 7u && directory[1] == 0x1234u;
            if (!directory.empty()) command(0x1Fu, {directory[0]});
        }
        barrier();
        for (uint32_t tick = 0; tick < 32u && alive(); ++tick) b.Elapse(2048u);
        const auto status = command(0x20u, {});
        rfu[i] = rfu[i] && status.size() == 1u && (status[0] & 0xFF0000u) == 0u;
        command(0x24u, {4u, 0xA0B0C000u + static_cast<uint32_t>(i)});
        barrier();
        for (uint32_t tick = 0; tick < 32u && alive(); ++tick) b.Elapse(2048u);
        rfu[i] = rfu[i] && command(0x26u, {}) == std::vector<uint32_t>({4u, 0xA0B0C000u + static_cast<uint32_t>(1u - i)});
        barrier();
    };
    std::thread other(window, 1u);
    window(0u);
    other.join();
    t.Expect(!abort && normal[0] && normal[1], "Normal 8/32-bit words and IRQs cross real loopback sockets in both directions");
    t.Expect(!abort && uart[0] && uart[1], "UART bytes and receive IRQs cross real loopback sockets");
    t.Expect(!abort && rfu[0] && rfu[1], "RFU host discovery, connection and two-way data cross real loopback sockets");
    for (auto& core : gba) core.Shutdown();
    std::filesystem::remove_all(dir);
}

// Two windows: both adapters on their own thread, joined by the real sockets.
void TestIngbaMultiplayerWindows(TestContext& t) {
    // The parent counts up whenever the child has answered with the complement of its word. Both keep their progress at 2000000h.
    const std::vector<uint8_t> rom = BuildProgramGbaRom({
        0xE3A00301u, 0xE2800E12u,              // r0 = 4000120h
        0xE28060E2u, 0xE3A07402u,              // r6 = 4000202h (IF), r7 = 2000000h
        0xE3A01000u, 0xE1C011B4u,              // RCNT = 0
        0xE3A01A06u, 0xE2811003u, 0xE281A080u, // r1 = 6003h, r10 = 6083h
        0xE3A04001u, 0xE3A08080u,              // r4 = 1, r8 = 80h
        0xE3E09000u, 0xE1A09829u,              // r9 = FFFFh
        0xE1C010B8u,                           // SIOCNT = r1
        0xE1D010B8u, 0xE201203Cu, 0xE352000Cu, 0x0AFFFFFBu, // until SIOCNT shows another console
        0xE3110004u, 0x1A00000Bu,              // SI high: go to the child
        0xE1C040BAu, 0xE1C680B0u, 0xE1C0A0B8u, // parent: SIOMLT_SEND = r4, clear IF, start
        0xE1D610B0u, 0xE3110080u, 0x0AFFFFFCu, // until the interrupt
        0xE1D020B2u, 0xE0825004u, 0xE1550009u, 0x02844001u, // if SIOMULTI1 + r4 == FFFFh, ++r4
        0xE5874000u, 0xEAFFFFF3u,              // keep it, and again
        0xE1D610B0u, 0xE3110080u, 0x0AFFFFFCu, 0xE1C680B0u, // child: until the interrupt, clear IF
        0xE1D020B0u, 0xE0293002u, 0xE1C030BAu, // SIOMLT_SEND = ~SIOMULTI0
        0xE5872000u, 0xE5905004u, 0xE5875004u, 0xEAFFFFF4u}); // keep it and SIOMULTI2-3, and again
    const auto dir = MakeTempRoot() / "ingba-multiplayer";
    WriteFile(dir / "a.gba", rom);
    WriteFile(dir / "b.gba", rom);
    // Whoever is first is the parent; with the players given, window 1 is, whichever starts first.
    for (const std::array<int, 2u> players : {std::array<int, 2u>{0, 0}, std::array<int, 2u>{2, 1}}) {
    std::array<bool, 2u> booted{};
    std::array<std::atomic<bool>, 2u> done{};
    std::array<uint32_t, 2u> siocnt{}, words{}, empty_seats{};
    const auto window = [&](size_t i) {
        emugbds::cores::InHouseGbaCoreAdapter gba;
        emugbds::core::BootRequest request;
        request.local_wireless = true;
        request.lan_peer_ip = "127.0.0.1";
        request.lan_player_slot = players[i];
        std::string error;
        booted[i] = gba.Configure(request, error) && gba.LoadPrimaryRom(dir / (i == 0u ? "a.gba" : "b.gba"), error);
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (booted[i] && !(done[0] && done[1]) && std::chrono::steady_clock::now() < end && gba.RunFrame(error)) {
            const auto& bus = gba.core().bus();
            words[i] = bus.Read32(0x02000000u);
            if (!done[i] && words[i] >= 1000u && words[i] < 0xFFFFu) {
                siocnt[i] = bus.Read16(0x04000128u) & 0x7F7Fu; // without the busy bit
                empty_seats[i] = bus.Read32(0x02000004u);
                done[i] = true;
            }
        }
    };
    std::thread other(window, 1u);
    window(0u);
    other.join();
    const size_t parent = (siocnt[0] & 0x30u) == 0u ? 0u : 1u; // the window that got the first port
    t.Expect(booted[0] && booted[1] && done[0] && done[1], "two windows swap words over the loopback link: " +
        std::to_string(words[0]) + " and " + std::to_string(words[1]));
    t.Expect(siocnt[parent] == 0x600Bu && siocnt[1u - parent] == 0x601Fu, "they get two seats: " +
        std::to_string(siocnt[0]) + " and " + std::to_string(siocnt[1]));
    t.Expect(empty_seats[1u - parent] == 0xFFFFFFFFu, "and the other two seats are empty");
    t.Expect(players[0] == 0 || parent == 1u, "player 1 is the parent");
    }
    std::filesystem::remove_all(dir);
}
#endif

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
        bus.Elapse(6u);  // The empty FIFO asks for data,
        t.Expect(bus.dma_ready(), "ingba an empty FIFO starts its DMA");
        bus.Write16(0x04000102u, 0u);
        bus.RunDma();
        bus.Write16(0x04000102u, 0x0080u); // plays the first byte
        bus.Elapse(2u);
        bus.Write16(0x04000102u, 0u);      // and stops: the sample point still has it.
        bus.Elapse(512u);
        bus.SyncTimers();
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
    bus.Elapse(1024u); // one long step: bytes play at 502 and 1002, samples are taken at 512 and 1024
    bus.SyncTimers();
    const std::vector<int16_t>& samples = bus.apu().samples();
    t.Expect(samples.size() == 4u && samples[0] == 1 * 4 * 64 && samples[2] == 2 * 4 * 64,
        "ingba sound samples inside a long step get the FIFO byte of their time");

    bus.Write16(0x04000102u, 0u);
    bus.Write16(0x04000100u, 0u);
    bus.Write16(0x04000102u, 0x0084u);
    bus.Elapse(102u);
    t.Expect(bus.Read16(0x04000100u) == 100u, "ingba timer 0 counts the clock even with its unused count-up bit set");

    bus.Write16(0x04000102u, 0u);
    bus.Write16(0x04000100u, 0xFFFFu);
    bus.Write16(0x04000102u, 0x0083u); // 1024 cycles per count
    bus.Elapse(400u);
    bus.Write16(0x04000200u, 0x0008u);
    bus.Write8(0x04000102u, 0xC0u); // now every cycle
    t.Expect(bus.CyclesUntilTimerOverflow() == 2u, "ingba a faster prescaler overflows on its own schedule");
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
        store(0x04000102u, 0x0080u); // timer 0 runs
        WriteWordLe(rom, pc, EncodeSwi(swi));
        WriteWordLe(rom, pc + 4u, EncodeMovImm(5u, 1u));
        WriteWordLe(rom, pc + 8u, EncodeBranchRelativeWords(-2));
        const auto core = RunGbaProgram(t, swi == 2u ? "halt" : "stop", rom, 3);
        t.Expect(core->cpu().r[5] == (swi == 2u ? 1u : 0u), "ingba V-Blank ends HALT but not STOP");
        std::string error;
        std::vector<uint8_t> state;
        t.Expect(core->SaveState(state, error) && core->LoadState(state, error) && core->RunFrame(error) &&
            core->cpu().r[5] == (swi == 2u ? 1u : 0u), "ingba a save state keeps STOP");
        if (swi == 3u) { // the LCD, timers and sound stand still, but time passes for the listener
            const uint16_t line = core->bus().Read16(0x04000006u);
            const uint16_t timer = core->bus().Read16(0x04000100u);
            t.Expect(core->RunFrame(error) && core->bus().Read16(0x04000006u) == line &&
                core->bus().Read16(0x04000100u) == timer && timer != 0u, "ingba STOP stops the LCD and timers");
            const auto& samples = core->bus().apu().samples();
            t.Expect(samples.size() == 548u * 2u && std::all_of(samples.begin(), samples.end(),
                [](int16_t sample) { return sample == 0; }), "ingba STOP is silent for a frame");
        }
        core->ApplyInputMasks(1u, 0u);
        t.Expect(core->RunFrame(error) && core->cpu().r[5] == 1u, "ingba a key ends STOP");
        t.Expect(core->bus().Read16(0x04000006u) == 0u, "ingba the picture goes on where STOP left it");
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
    bus.Elapse(3u);
    bus.RunDma();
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
        {"ingba_cart_rtc_writes", &TestIngbaCartRtcWrites},
        {"ingba_motion_sensors", &TestIngbaMotionSensors},
        {"ingba_solar_sensor", &TestIngbaSolarSensor},
        {"ingba_core_run_frame", &TestIngbaCoreRunFrame},
        {"ingba_direct_boot_state", &TestIngbaDirectBootState},
        {"ingba_irq_wakes_halt", &TestIngbaIrqWakesHalt},
        {"ingba_halt_wakes_with_masked_irq", &TestIngbaHaltWakesWithMaskedIrq},
        {"ingba_serial_port", &TestIngbaSerialPort},
        {"ingba_multiplayer", &TestIngbaMultiplayer},
        {"ingba_normal_link", &TestIngbaNormalLink},
        {"ingba_uart_link", &TestIngbaUartLink},
        {"ingba_wireless_adapter", &TestIngbaWirelessAdapter},
#ifdef _WIN32
        {"ingba_multiplayer_windows", &TestIngbaMultiplayerWindows},
        {"ingba_serial_windows", &TestIngbaSerialWindows},
#endif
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
