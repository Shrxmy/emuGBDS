#include "TestSupport.h"
#include "emugbds/ingb/Core.h"
#include "emugbds/core/ConsoleClock.h"

namespace emugbds::tests {
namespace {
using ingb::MemoryBus;
constexpr uint32_t white = 0xFFFFFFFFu, light = 0xFFAAAAAAu, dark = 0xFF555555u, black = 0xFF000000u;

std::vector<uint8_t> Rom(uint8_t type = 0, unsigned size = 0, uint8_t ram = 0) {
    std::vector<uint8_t> bytes(size_t{0x8000} << size);
    for (size_t bank = 0; bank < bytes.size() / 0x4000; ++bank) {
        bytes[bank * 0x4000] = static_cast<uint8_t>(bank);
        bytes[bank * 0x4000 + 1] = static_cast<uint8_t>(bank >> 8);
    }
    bytes[0x147] = type; bytes[0x148] = static_cast<uint8_t>(size); bytes[0x149] = ram;
    bytes[0x100] = 0x18; bytes[0x101] = 0xFE;
    return bytes;
}
void Tick(MemoryBus& bus, unsigned cycles) { while (cycles-- != 0) { bus.TickM(); } }
void Tile(MemoryBus& bus, unsigned tile, uint8_t lo, uint8_t hi) {
    for (unsigned y = 0; y < 8; ++y) {
        bus.Write8(static_cast<uint16_t>(0x8000 + tile * 16 + y * 2), lo);
        bus.Write8(static_cast<uint16_t>(0x8001 + tile * 16 + y * 2), hi);
    }
}
void Sprite(MemoryBus& bus, unsigned i, uint8_t x, uint8_t y, uint8_t tile, uint8_t flags = 0) {
    const auto base = static_cast<uint16_t>(0xFE00 + i * 4);
    bus.Write8(base, y); bus.Write8(base + 1, x); bus.Write8(base + 2, tile); bus.Write8(base + 3, flags);
}
void Prepare(MemoryBus& bus) {
    bus.Reset(); bus.Write8(0xFF47, 0xE4); bus.Write8(0xFF48, 0xE4); bus.Write8(0xFF49, 0x1B);
}
void Timing(TestContext& t) {
    MemoryBus bus; Prepare(bus);
    bus.Write8(0xFF41, 0x68); bus.Write8(0xFF40, 0x91);
    t.Expect((bus.Read8(0xFF41) & 7) == 6 && (bus.Read8(0xFF0F) & 2), "LCD begins in OAM scan with coincidence IRQ");
    bus.Write8(0xFF0F, 0); Tick(bus, 20);
    t.Expect((bus.Read8(0xFF41) & 3) == 3 && (bus.Read8(0xFF0F) & 2) == 0, "LYC holds STAT high across mode transition");
    Tick(bus, 43);
    t.Expect((bus.Read8(0xFF41) & 3) == 0 && (bus.Read8(0xFF0F) & 2) == 0, "HBlank begins at dot 252 without duplicate IRQ");
    Tick(bus, 51); t.Expect(bus.Read8(0xFF44) == 1 && (bus.Read8(0xFF41) & 3) == 2, "456 dots per scanline");
    bus.Write8(0xFF0F, 0); Tick(bus, 20); Tick(bus, 43);
    t.Expect((bus.Read8(0xFF0F) & 2) != 0, "STAT rises after mode 3 lowered the shared line");
    Tick(bus, 51 + 142 * 114);
    t.Expect(bus.Read8(0xFF44) == 144 && (bus.Read8(0xFF41) & 3) == 1 && (bus.Read8(0xFF0F) & 1), "line 144 requests VBlank");
    Tick(bus, 10 * 114); t.Expect(bus.Read8(0xFF44) == 0, "154 lines wrap to zero");
    bus.Write8(0xFF44, 99); t.Expect(bus.Read8(0xFF44) == 0, "LY is read-only");
    bus.Write8(0xFF40, 0); Tick(bus, 1000);
    t.Expect(bus.Read8(0xFF44) == 0 && (bus.Read8(0xFF41) & 3) == 0 && bus.ppu().frame()[0] == white, "LCD off resets and clears screen");
    bus.Write8(0xFF40, 0x91); Tick(bus, 19); t.Expect((bus.Read8(0xFF41) & 3) == 2, "LCD re-enable restarts a complete OAM phase");
    bus.Write8(0xFF41, 0x40); bus.Write8(0xFF45, 1); bus.Write8(0xFF0F, 0); bus.Write8(0xFF45, 0);
    t.Expect((bus.Read8(0xFF0F) & 2) != 0, "LYC writes update STAT immediately");
    bus.Write8(0xFF40, 0); bus.Write8(0xFF41, 0x10); bus.Write8(0xFF0F, 0);
    bus.Write8(0xFF40, 0x91); Tick(bus, 144 * 114);
    t.Expect((bus.Read8(0xFF0F) & 3) == 3, "mode 1 STAT source rises alongside VBlank IRQ");
    bus.Write8(0xFF0F, 0); Tick(bus, 114);
    t.Expect((bus.Read8(0xFF0F) & 2) == 0, "consecutive VBlank lines do not retrigger STAT");
}
void Background(TestContext& t) {
    MemoryBus bus; Prepare(bus); Tile(bus, 1, 0x80, 0); bus.Write8(0x9800, 1); bus.Write8(0xFF40, 0x91); Tick(bus, 63);
    t.Expect(bus.ppu().frame()[0] == light && bus.ppu().frame()[1] == white, "unsigned tiles decode low bitplane");
    bus.Write8(0xFF40, 0); Tile(bus, 255, 0, 0xFF); bus.Write8(0x9C00, 0xFF); bus.Write8(0xFF40, 0x89); Tick(bus, 63);
    t.Expect(bus.ppu().frame()[0] == dark, "signed tiles use 9000 origin and alternate map");
    bus.Write8(0xFF40, 0); Tile(bus, 2, 0xFF, 0xFF); bus.Write8(0x9FFF, 2); bus.Write8(0xFF43, 255); bus.Write8(0xFF42, 255);
    bus.Write8(0xFF40, 0x99); Tick(bus, 63);
    t.Expect(bus.ppu().frame()[0] == black && bus.ppu().frame()[1] == white, "scroll wraps at both map edges");
    bus.Write8(0xFF40, 0); bus.Write8(0xFF40, 0x98); Tick(bus, 63);
    t.Expect(bus.ppu().frame()[0] == white, "DMG LCDC bit zero disables BG");
}
void Window(TestContext& t) {
    MemoryBus bus; Prepare(bus); bus.Write8(0x9C00, 1); bus.Write8(0x8010, 0xFF); bus.Write8(0x8013, 0xFF);
    bus.Write8(0xFF4B, 7); bus.Write8(0xFF4A, 0); bus.Write8(0xFF40, 0xF1); Tick(bus, 63);
    t.Expect(bus.ppu().frame()[0] == light, "window starts at WX minus seven");
    bus.Write8(0xFF4B, 167); Tick(bus, 114); bus.Write8(0xFF4B, 7); Tick(bus, 114);
    t.Expect(bus.ppu().frame()[320] == dark, "offscreen window pauses its line counter");
    bus.Write8(0xFF40, 0); bus.Write8(0xFF40, 0xF1); Tick(bus, 63);
    t.Expect(bus.ppu().frame()[0] == light, "LCD off resets window counter");
    bus.Write8(0xFF4B, 166); Tick(bus, 114);
    t.Expect(bus.ppu().frame()[160] == white && bus.ppu().frame()[319] == dark, "window clips at right edge");
    bus.Write8(0xFF4B, 0); Tick(bus, 154 * 114 - (114 + 63)); Tick(bus, 63);
    t.Expect(bus.ppu().frame()[0] == light, "VBlank resets window counter and negative window X clips safely");
}
void Objects(TestContext& t) {
    MemoryBus bus; Prepare(bus); Tile(bus, 1, 0xFF, 0); Tile(bus, 2, 0, 0xFF);
    Sprite(bus, 0, 10, 16, 1); Sprite(bus, 1, 8, 16, 2); bus.Write8(0xFF40, 0x93); Tick(bus, 63);
    t.Expect(bus.ppu().frame()[2] == dark, "smaller sprite X wins regardless of OAM index");
    bus.Write8(0xFF40, 0); Sprite(bus, 0, 8, 16, 1); bus.Write8(0xFF40, 0x93); Tick(bus, 63);
    t.Expect(bus.ppu().frame()[0] == light, "equal X resolves to earlier OAM index");
    bus.Write8(0xFF40, 0); bus.Write8(0x9800, 1); Sprite(bus, 0, 8, 16, 2, 0x80); Sprite(bus, 1, 8, 16, 2);
    bus.Write8(0xFF40, 0x93); Tick(bus, 63);
    t.Expect(bus.ppu().frame()[0] == light, "BG hides winning OBJ without revealing lower OBJ");
    bus.Write8(0xFF40, 0); bus.Write8(0x9800, 0); Tile(bus, 2, 0x80, 0); Sprite(bus, 0, 8, 16, 3, 0x30); Sprite(bus, 1, 0, 0, 0);
    bus.Write8(0xFF40, 0x97); Tick(bus, 63);
    t.Expect(bus.ppu().frame()[0] == white && bus.ppu().frame()[7] == dark, "8x16 ignores odd tile bit and applies X flip and OBP1");
    bus.Write8(0xFF40, 0); Tile(bus, 3, 0, 0xFF); Sprite(bus, 0, 8, 16, 2, 0x40); bus.Write8(0xFF40, 0x97); Tick(bus, 63);
    t.Expect(bus.ppu().frame()[0] == dark, "8x16 Y flip reaches bottom tile");
    bus.Write8(0xFF40, 0);
    for (unsigned i = 0; i < 10; ++i) { Sprite(bus, i, 0, 16, 1); }
    Sprite(bus, 10, 8, 16, 1); bus.Write8(0xFF40, 0x93); Tick(bus, 63);
    t.Expect(bus.ppu().frame()[0] == white, "ten OAM matches exhaust selection even when X is hidden");
}
void Mappers(TestContext& t) {
    ingb::Cartridge cart; std::string error;
    t.Expect(cart.Load(Rom(6, 3), error) && cart.ram().size() == 512, "MBC2 allocates built-in RAM with zero RAM header");
    cart.Write8(0x0000, 0x0A); cart.Write8(0xA123, 0xAB);
    t.Expect(cart.Read8(0xBF23) == 0xFB, "MBC2 mirrors 512 nibbles and reads high bits set");
    cart.Write8(0x2100, 3); t.Expect(cart.Read8(0x4000) == 3, "MBC2 bit eight selects ROM register");
    cart.Write8(0x2000, 0); t.Expect(cart.Read8(0xA123) == 0xFF && cart.Read8(0x4000) == 3, "MBC2 low bit-eight address disables RAM rather than changing bank");
    cart.Write8(0x0100, 0); t.Expect(cart.Read8(0x4000) == 1, "MBC2 bank zero translates to one");
    cart.Write8(0, 10);
    auto mbc2_writer = core::StateStream::Writer(); cart.SyncState(mbc2_writer);
    cart.Write8(0xA123, 0); auto mbc2_reader = core::StateStream::Reader(mbc2_writer.data()); cart.SyncState(mbc2_reader);
    t.Expect(mbc2_reader.ok() && cart.Read8(0xA123) == 0xFB, "MBC2 state embeds its built-in RAM");
    t.Expect(cart.Load(Rom(0x13, 3, 3), error), "MBC3 loads"); cart.Write8(0, 10); cart.Write8(0x2000, 7);
    t.Expect(cart.Read8(0x4000) == 7, "MBC3 seven-bit ROM banking"); cart.Write8(0x2000, 0); t.Expect(cart.Read8(0x4000) == 1, "MBC3 bank zero translates");
    cart.Write8(0x4000, 3); cart.Write8(0xA000, 42); cart.Write8(0x4000, 0); t.Expect(cart.Read8(0xA000) == 255, "MBC3 RAM banks are independent");
    cart.Write8(0x4000, 3); t.Expect(cart.Read8(0xA000) == 42, "MBC3 selected RAM persists");
    t.Expect(cart.Load(Rom(0x1B, 8, 4), error), "MBC5 loads 512 banks"); cart.Write8(0x2000, 0); cart.Write8(0x3000, 1);
    t.Expect(cart.Read8(0x4000) == 0 && cart.Read8(0x4001) == 1, "MBC5 ninth ROM bank bit");
    cart.Write8(0x3000, 0); t.Expect(cart.Read8(0x4000) == 0 && cart.Read8(0x4001) == 0, "MBC5 bank zero remains valid");
    cart.Write8(0, 10); cart.Write8(0x4000, 15); cart.Write8(0xA000, 99); cart.Write8(0x4000, 7);
    t.Expect(cart.Read8(0xA000) == 255, "MBC5 retains fourth RAM bank bit");
    cart.Write8(0x4000, 15); t.Expect(cart.Read8(0xA000) == 99, "MBC5 RAM bank fifteen");
    t.Expect(cart.Load(Rom(0x1E, 0, 3), error), "rumble MBC5 loads"); cart.Write8(0, 10); cart.Write8(0x4000, 8); cart.Write8(0xA000, 71);
    t.Expect(cart.rumble_active(), "rumble bit activates motor"); cart.Write8(0x4000, 0);
    t.Expect(!cart.rumble_active() && cart.Read8(0xA000) == 71, "rumble bit is excluded from RAM bank");
}
void Rtc(TestContext& t) {
    const auto previous_time = core::fixed_console_time; core::fixed_console_time = 1800000000;
    const auto path = MakeTempRoot() / "gb-rtc" / "clock.gb"; WriteFile(path, Rom(0x10, 0, 3));
    ingb::Cartridge cart; std::string error; t.Expect(cart.Load(path, error), "RTC cartridge loads"); cart.Write8(0, 10);
    const auto write = [&](uint8_t reg, uint8_t value) { cart.Write8(0x4000, reg); cart.Write8(0xA000, value); };
    const auto read = [&](uint8_t reg) { cart.Write8(0x4000, reg); return cart.Read8(0xA000); };
    write(12, 0x40); write(8, 59); write(9, 58); write(10, 23); write(11, 255); write(12, 0xC1);
    cart.Write8(0x6000, 0); cart.Write8(0x6000, 1); write(8, 12);
    t.Expect(read(8) == 59 && read(12) == 0xC1, "RTC latch freezes all five registers including halt and carry");
    cart.Write8(0x6000, 1); t.Expect(read(8) == 59, "latching requires zero then one");
    cart.Write8(0x6000, 0); cart.Write8(0x6000, 1); t.Expect(read(8) == 12, "new latch captures written seconds");
    t.Expect(cart.Flush(error), "RTC and RAM flush");
    ingb::Cartridge restored; t.Expect(restored.Load(path, error), "RTC file reloads"); restored.Write8(0, 10); restored.Write8(0x4000, 8);
    t.Expect(restored.Read8(0xA000) == 12 && std::filesystem::exists(path.parent_path() / "clock.rtc"), "halted seconds survive rtc persistence");
    auto writer = core::StateStream::Writer(); cart.SyncState(writer); const auto state = writer.data();
    write(8, 1); cart.Write8(0x4000, 0); cart.Write8(0xA000, 77);
    auto reader = core::StateStream::Reader(state); cart.SyncState(reader);
    t.Expect(reader.ok() && cart.file().rewound(), "mapper state restores RAM with battery rewind protection");
    t.Expect(read(8) == 12, "RTC latched state round-trips");
    core::fixed_console_time += 120;
    cart.Write8(0x6000, 0); cart.Write8(0x6000, 1);
    t.Expect(read(8) == 12 && read(9) == 58, "halt freezes RTC while host time advances");
    write(8, 59); write(9, 59); write(10, 23); write(11, 255); write(12, 1);
    core::fixed_console_time += 2;
    cart.Write8(0x6000, 0); cart.Write8(0x6000, 1);
    t.Expect(read(8) == 1 && read(9) == 0 && read(10) == 0 && read(11) == 0 && read(12) == 0x80, "RTC wraps day 511 with sticky carry");
    write(12, 0); cart.Write8(0x6000, 0); cart.Write8(0x6000, 1);
    t.Expect(read(12) == 0, "software can clear RTC carry");
    t.Expect(cart.Flush(error), "running RTC flushes after carry clear");
    core::fixed_console_time += 125;
    ingb::Cartridge running; t.Expect(running.Load(path, error), "running RTC reloads after offline interval");
    running.Write8(0, 10); running.Write8(0x4000, 8);
    t.Expect(running.Read8(0xA000) == 6, "running RTC includes elapsed offline seconds");
    running.Write8(0x4000, 9); t.Expect(running.Read8(0xA000) == 2, "running RTC includes elapsed offline minutes");
    core::fixed_console_time = previous_time;
}
void CoreBoot(TestContext& t) {
    ingb::Core gb; std::string error; auto rom = Rom(); t.Expect(gb.LoadRom(rom, error), "core loads synthetic ROM");
    t.Expect(gb.cpu().pc == 0x100 && gb.cpu().sp == 0xFFFE && gb.cpu().a == 1 && gb.cpu().f == 0xB0 && gb.cpu().c == 0x13 && gb.cpu().e == 0xD8 && gb.cpu().h == 1 && gb.cpu().l == 0x4D, "DMG direct boot register values");
    t.Expect(gb.bus().Read8(0xFF40) == 0x91 && gb.bus().Read8(0xFF47) == 0xFC && gb.bus().Read8(0xFF04) == 0xAB, "post-boot IO");
    t.Expect(gb.RunFrame(error) && gb.bus().m_cycles() >= 17556, "frame advances a full dot budget");
    const auto state = gb.SaveState(); gb.RunFrame(error); const auto next = gb.SaveState();
    t.Expect(gb.LoadState(state, error) && gb.SaveState() == state, "state restores byte-for-byte");
    auto damaged = state; damaged[damaged.size() / 2] ^= 1;
    t.Expect(!gb.LoadState(damaged, error) && gb.SaveState() == state, "damaged state fails without mutating core");
    gb.RunFrame(error); t.Expect(gb.SaveState() == next, "resuming state repeats deterministic frame");
    gb.SetModel(ingb::GbModel::Mgb); gb.Reset(); t.Expect(gb.cpu().a == 0xFF, "MGB post-boot AF");
    rom[0x143] = 0x80; gb.SetModel(ingb::GbModel::Auto); gb.LoadRom(rom, error); t.Expect(gb.model() == ingb::GbModel::Cgb, "auto recognizes CGB flag");
    std::vector<uint8_t> boot(256); boot[0] = 0xC3; boot[1] = 0xFC; boot[2] = 0; boot[0xFC] = 0x3E; boot[0xFD] = 1; boot[0xFE] = 0xE0; boot[0xFF] = 0x50;
    gb.LoadBootRom(boot, error); gb.Reset(); t.Expect(gb.cpu().pc == 0 && gb.bus().boot_mapped(), "boot ROM starts CPU at zero");
    t.Expect(gb.RunFrame(error) && !gb.bus().boot_mapped() && gb.cpu().pc == 0x100, "boot ROM unmaps permanently through FF50");
    gb.bus().Write8(0xFF50, 0); t.Expect(!gb.bus().boot_mapped(), "zero cannot remap boot ROM");
    gb.LoadBootRom(std::vector<uint8_t>{}, error); rom = Rom(); rom[0x100] = 0x10; rom[0x101] = 0; gb.LoadRom(rom, error);
    t.Expect(gb.RunFrame(error) && gb.cpu().stopped() && gb.RunFrame(error), "STOP safely returns frames while hardware clock is frozen");
}
}
std::vector<NamedTest> GbTests() {
    return {{"GB PPU timing and STAT", Timing}, {"GB backgrounds", Background}, {"GB window counter", Window},
        {"GB objects", Objects}, {"GB cartridge mappers", Mappers}, {"GB RTC and persistence", Rtc}, {"GB core boot and state", CoreBoot}};
}
} // namespace emugbds::tests
