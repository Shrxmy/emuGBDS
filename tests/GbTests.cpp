#include "TestSupport.h"
#include "emugbds/ingb/Core.h"
#include "emugbds/core/ConsoleClock.h"
#include "emugbds/core/CheatEngine.h"
#include "emugbds/cores/InHouseGbCoreAdapter.h"
#include <atomic>
#include <chrono>
#include <set>
#include <thread>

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
    ingb::Core gb; gb.LoadRom(Rom(0x1E, 0, 3), error); gb.bus().Write8(0x4000, 9);
    const bool on = gb.rumble_active(); gb.bus().Write8(0x4000, 1);
    t.Expect(on && !gb.rumble_active(), "the core passes the motor on");
    gb.LoadRom(Rom(0x1B, 0, 3), error); gb.bus().Write8(0x4000, 8);
    t.Expect(!gb.rumble_active(), "on an MBC5 without a motor the same bit is a RAM bank");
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

    // Embedded 48-byte (64-bit timestamp) and 44-byte (32-bit timestamp) mGBA/VBA/SameBoy RTC footers.
    auto append32 = [](std::vector<uint8_t>& out, uint32_t v) {
        out.push_back(static_cast<uint8_t>(v)); out.push_back(static_cast<uint8_t>(v >> 8));
        out.push_back(static_cast<uint8_t>(v >> 16)); out.push_back(static_cast<uint8_t>(v >> 24));
    };
    const auto dir = MakeTempRoot() / "gb-rtc-footer";
    const auto rom64 = dir / "crystal64.gbc";
    const auto sav64 = dir / "crystal64.sav";
    WriteFile(rom64, Rom(0x10, 0, 3));
    std::vector<uint8_t> save64(0x8000, 0xAA);
    save64[0] = 0x42;
    const int64_t saved_ts = 1800000000;
    for (uint32_t v : {50u, 59u, 23u, 255u, 1u}) { append32(save64, v); } // 10s before day-512 carry
    for (uint32_t v : {11u, 22u, 3u, 4u, 0u}) { append32(save64, v); }    // latched snapshot
    append32(save64, static_cast<uint32_t>(saved_ts & 0xFFFFFFFFu));
    append32(save64, static_cast<uint32_t>(static_cast<uint64_t>(saved_ts) >> 32));
    WriteFile(sav64, save64);
    core::fixed_console_time = saved_ts + 25;
    ingb::Cartridge c64;
    t.Expect(c64.Load(rom64, error), "48-byte MBC3 RTC save loads");
    c64.Write8(0, 10);
    t.Expect(c64.Read8(0xA000) == 0x42 && !c64.file().dirty(), "48-byte save loads SRAM without marking dirty");
    c64.Write8(0x4000, 8); t.Expect(c64.Read8(0xA000) == 11, "48-byte save restores latched seconds");
    c64.Write8(0x6000, 0); c64.Write8(0x6000, 1);
    c64.Write8(0x4000, 8); t.Expect(c64.Read8(0xA000) == 15, "48-byte save advances offline seconds across wrap");
    c64.Write8(0x4000, 12); t.Expect(c64.Read8(0xA000) == 0x80, "48-byte save sets carry bit on 512-day wrap");
    c64.Write8(0x4000, 0); c64.Write8(0xA000, 0x99);
    core::fixed_console_time = saved_ts + 40;
    t.Expect(c64.Flush(error), "48-byte MBC3 save flushes");
    t.Expect(std::filesystem::file_size(sav64) == 0x8000 + 48 && !std::filesystem::exists(dir / "crystal64.rtc"),
        "48-byte save preserves footer size without creating an extra .rtc sidecar");
    core::fixed_console_time = saved_ts + 50;
    ingb::Cartridge c64_reload;
    t.Expect(c64_reload.Load(rom64, error), "flushed 48-byte save reloads");
    c64_reload.Write8(0, 10);
    t.Expect(c64_reload.Read8(0xA000) == 0x99, "flushed 48-byte save keeps SRAM");
    c64_reload.Write8(0x6000, 0); c64_reload.Write8(0x6000, 1);
    c64_reload.Write8(0x4000, 8); t.Expect(c64_reload.Read8(0xA000) == 40, "flushed 48-byte timestamp advances on reload");

    const auto rom32 = dir / "gold32.gbc";
    const auto sav32 = dir / "gold32.sav";
    WriteFile(rom32, Rom(0x10, 0, 3));
    std::vector<uint8_t> save32(0x8000, 0x55);
    for (uint32_t v : {5u, 10u, 2u, 1u, 0u}) { append32(save32, v); }
    for (uint32_t v : {5u, 10u, 2u, 1u, 0u}) { append32(save32, v); }
    append32(save32, static_cast<uint32_t>(saved_ts));
    WriteFile(sav32, save32);
    core::fixed_console_time = saved_ts + 7;
    ingb::Cartridge c32;
    t.Expect(c32.Load(rom32, error), "44-byte MBC3 RTC save loads");
    c32.Write8(0, 10); c32.Write8(0x6000, 0); c32.Write8(0x6000, 1);
    c32.Write8(0x4000, 8); t.Expect(c32.Read8(0xA000) == 12, "44-byte save advances offline seconds");
    c32.Write8(0x4000, 8); c32.Write8(0xA000, 33);
    t.Expect(c32.file().dirty() && c32.Flush(error) && std::filesystem::file_size(sav32) == 0x8000 + 44,
        "44-byte save flushes on RTC write and preserves 44-byte footer");

    t.Expect(!ingb::Cartridge::ValidSaveSize(false, 0x8000, 0x8000 + 48) &&
        !ingb::Cartridge::ValidSaveSize(true, 0x8000, 0x8000 + 12), "invalid GB save sizes are rejected");
    core::fixed_console_time = previous_time;
}
void CgbBanksAndDma(TestContext& t) {
    MemoryBus bus; bus.Reset();
    bus.Write8(0xFF70, 7); bus.Write8(0xFF4F, 1);
    t.Expect(bus.Read8(0xFF70) == 0xFF && bus.Read8(0xFF4F) == 0xFF, "DMG ignores bank registers");
    bus.SetCgb(true, false);
    for (unsigned bank = 1; bank < 8; ++bank) {
        bus.Write8(0xFF70, static_cast<uint8_t>(bank)); bus.Write8(0xD123, static_cast<uint8_t>(bank * 3));
    }
    bus.Write8(0xC123, 91);
    for (unsigned bank = 1; bank < 8; ++bank) {
        bus.Write8(0xFF70, static_cast<uint8_t>(bank));
        t.Expect(bus.Read8(0xD123) == bank * 3 && bus.Read8(0xF123) == bank * 3 && bus.Read8(0xE123) == 91, "WRAM and echo follow selected bank");
    }
    bus.Write8(0xFF70, 0); t.Expect(bus.Read8(0xD123) == 3 && bus.Read8(0xFF70) == 0xF9, "SVBK zero selects bank one");
    bus.Write8(0x8000, 17); bus.Write8(0xFF4F, 1); bus.Write8(0x8000, 29);
    t.Expect(bus.Read8(0xFF4F) == 0xFF && bus.Read8(0x8000) == 29, "VBK selects second VRAM bank");
    bus.Write8(0xFF4F, 0); t.Expect(bus.Read8(0x8000) == 17 && bus.Read8(0xFF4F) == 0xFE, "VRAM banks independent");
    for (unsigned i = 0; i < 64; ++i) { bus.Write8(static_cast<uint16_t>(0xC200 + i), static_cast<uint8_t>(i + 1)); }
    const auto setup = [&] { bus.Write8(0xFF51, 0xC2); bus.Write8(0xFF52, 7); bus.Write8(0xFF53, 0xE0); bus.Write8(0xFF54, 0x87); };
    setup(); bus.Write8(0xFF4F, 1); auto before = bus.dots(); bus.Write8(0xFF55, 1);
    t.Expect(bus.Read8(0x8080) == 1 && bus.Read8(0x809F) == 32 && bus.Read8(0xFF55) == 0xFF && bus.dots() - before == 64, "GDMA masks addresses and copies two blocks in 64 dots");
    bus.Write8(0xFF4F, 0); t.Expect(bus.Read8(0x8080) == 0, "GDMA targets active VRAM bank");
    setup(); bus.Write8(0xFF40, 0x91); bus.Write8(0xFF55, 0x82);
    t.Expect(bus.Read8(0x8080) == 0 && bus.Read8(0xFF55) == 2, "HDMA waits for HBlank");
    Tick(bus, 63);
    t.Expect(bus.Read8(0x808F) == 16 && bus.Read8(0x8090) == 0 && bus.Read8(0xFF55) == 1, "one HDMA block per HBlank edge");
    bus.Write8(0xFF55, 0); Tick(bus, 114);
    t.Expect(bus.Read8(0xFF55) == 0x81 && bus.Read8(0x8090) == 0, "HDMA cancellation preserves remaining count");
    bus.Write8(0xFF55, 0x81); Tick(bus, 114 * 2);
    t.Expect(bus.Read8(0xFF55) == 0xFF && bus.Read8(0x80AF) == 48, "HDMA resumes from next source and destination");
    bus.Write8(0xFF40, 0); bus.Write8(0xFF4D, 1); bus.SwitchSpeed(); setup();
    before = bus.m_cycles(); bus.Write8(0xFF55, 0);
    t.Expect(bus.m_cycles() - before == 16, "double-speed GDMA takes sixteen CPU M-cycles per block");
}

void CgbSpeed(TestContext& t) {
    ingb::Core gb; std::string error; auto rom = Rom(); rom[0x143] = 0x80;
    rom[0x100] = 0x10; rom[0x101] = 0; rom[0x102] = 0x18; rom[0x103] = 0xFE;
    gb.LoadRom(rom, error); auto& bus = gb.bus();
    t.Expect(gb.cpu().a == 0x11 && gb.cpu().f == 0x80 && gb.cpu().c == 0 && gb.cpu().d == 0xFF && gb.cpu().e == 0x56 && gb.cpu().h == 0 && gb.cpu().l == 0x0D, "CGB direct-boot registers");
    bus.Write8(0xFF4D, 1); gb.cpu().Step(bus);
    t.Expect(bus.Read8(0xFF4D) == 0xFE && !gb.cpu().stopped() && bus.Read8(0xFF04) == 0, "armed STOP changes speed, clears arm and DIV without sleep");
    for (unsigned i = 1; i <= 4; ++i) {
        t.Expect(gb.RunFrame(error) && bus.dots() >= i * 70224 && bus.dots() - i * 70224 < 12, "double-speed frame follows 70224-dot cumulative budget");
        t.Expect(gb.samples().size() / 2 >= 548 && gb.samples().size() / 2 <= 549, "APU sample clock unaffected by double speed");
    }
    t.Expect(bus.m_cycles() > 140000, "double-speed CPU receives twice the cycles");
    bus.Write8(0xFF4D, 1); gb.cpu().pc = 0x100; gb.cpu().Step(bus);
    t.Expect(bus.Read8(0xFF4D) == 0x7E && !gb.cpu().stopped(), "STOP switches back to normal speed");
    // Switch at dot 82, so subsequent four-dot cycles cross old PPU phase boundaries.
    MemoryBus phase; phase.Reset(); phase.SetCgb(true, false); phase.Write8(0xFF40, 0x91);
    phase.Write8(0xFF4D, 1); phase.SwitchSpeed(); Tick(phase, 41);
    phase.Write8(0xFF4D, 1); phase.SwitchSpeed(); Tick(phase, 94);
    t.Expect(phase.Read8(0xFF44) == 1 && phase.ppu().mode() == 2, "mid-line speed switch preserves PPU transitions");
    phase.Write8(0xFF04, 0); Tick(phase, 64);
    t.Expect(phase.Read8(0xFF04) == 1, "normal-speed divider counts CPU T-cycles");
    phase.Write8(0xFF4D, 1); phase.SwitchSpeed(); phase.Write8(0xFF04, 0);
    const auto dma_start = phase.dots();
    for (unsigned i = 0; i < 160; ++i) { phase.Write8(static_cast<uint16_t>(0xC000 + i), static_cast<uint8_t>(i)); }
    phase.Write8(0xFF46, 0xC0); Tick(phase, 160);
    t.Expect(!phase.dma_active() && phase.Read8(0xFE9F) == 159 && phase.dots() - dma_start == 320 && phase.Read8(0xFF04) == 2, "double-speed OAM DMA and timers tick twice per PPU clock");
    auto mid = Rom(); mid[0x143] = 0x80;
    const uint8_t code[] = {0x06, 100, 0x05, 0x20, 0xFD, 0x3E, 1, 0xE0, 0x4D, 0x10, 0, 0x18, 0xFE};
    std::copy(std::begin(code), std::end(code), mid.begin() + 0x100);
    gb.LoadRom(mid, error);
    t.Expect(gb.RunFrame(error) && gb.bus().double_speed() && gb.bus().dots() >= 70224 && gb.bus().dots() < 70236, "mid-frame STOP retains exact frame-dot budget");
    gb.bus().Write8(0xFF70, 7); gb.bus().Write8(0xD123, 0x57);
    gb.bus().Write8(0xFF4F, 1); gb.bus().Write8(0x8123, 0x96);
    gb.bus().Write8(0xFF68, 0x83); gb.bus().Write8(0xFF69, 0x42);
    gb.bus().Write8(0xFF51, 0xC0); gb.bus().Write8(0xFF52, 0); gb.bus().Write8(0xFF53, 0); gb.bus().Write8(0xFF54, 0);
    gb.bus().Write8(0xFF55, 0x83);
    const auto saved = gb.SaveState(); gb.RunFrame(error); const auto next = gb.SaveState(); const auto audio = gb.samples();
    t.Expect(gb.LoadState(saved, error) && gb.SaveState() == saved, "CGB and APU state restores byte-for-byte");
    gb.RunFrame(error); t.Expect(gb.SaveState() == next && gb.samples() == audio, "CGB and APU replay deterministically");
}

void Palette(MemoryBus& bus, bool obj, unsigned palette, unsigned color, uint16_t rgb) {
    const uint16_t index = obj ? 0xFF6A : 0xFF68;
    bus.Write8(index, static_cast<uint8_t>(0x80 | palette * 8 | color * 2));
    bus.Write8(index + 1, static_cast<uint8_t>(rgb)); bus.Write8(index + 1, static_cast<uint8_t>(rgb >> 8));
}
void CgbPixels(TestContext& t) {
    constexpr uint32_t red = 0xFF0000FF, green = 0xFF00FF00, blue = 0xFFFF0000;
    MemoryBus bus; Prepare(bus); bus.SetCgb(true, false);
    bus.Write8(0xFF68, 0xBF); bus.Write8(0xFF69, 0x12);
    t.Expect(bus.Read8(0xFF68) == 0xC0, "BG palette index wraps with auto-increment");
    bus.Write8(0xFF68, 63); t.Expect(bus.Read8(0xFF69) == 0x12, "BG palette data reads selected byte");
    bus.Write8(0xFF6A, 0xBF); bus.Write8(0xFF6B, 0x34);
    t.Expect(bus.Read8(0xFF6A) == 0xC0, "OBJ palette auto-increment wraps independently");
    Palette(bus, false, 3, 1, 0x001F); Palette(bus, true, 2, 2, 0x03E0); Palette(bus, true, 1, 1, 0x7C00);
    bus.Write8(0x9800, 1); bus.Write8(0xFF4F, 1); bus.Write8(0x9800, 0x6B);
    bus.Write8(0x801E, 1); bus.Write8(0xFF4F, 0); bus.Write8(0xFF40, 0x91); Tick(bus, 63);
    t.Expect(bus.ppu().frame()[0] == red && bus.ppu().frame()[7] == white, "BG attributes select palette, tile bank, X and Y flip");
    bus.Write8(0xFF40, 0); bus.Write8(0xFF4F, 1); bus.Write8(0x9800, 0xEB); Tile(bus, 2, 0, 0xFF);
    bus.Write8(0xFF4F, 0); Sprite(bus, 0, 8, 16, 2, 0x0A); bus.Write8(0xFF40, 0x93); Tick(bus, 63);
    t.Expect(bus.ppu().frame()[0] == red && bus.ppu().frame()[1] == green, "BG priority hides banked OBJ only over nonzero BG");
    bus.Write8(0xFF40, 0); bus.Write8(0xFF40, 0x92); Tick(bus, 63);
    t.Expect(bus.ppu().frame()[0] == green, "LCDC master priority zero lets OBJ win while BG still renders");
    bus.Write8(0xFF40, 0); Tile(bus, 3, 0xFF, 0); Sprite(bus, 0, 10, 16, 3, 1); Sprite(bus, 1, 8, 16, 2, 0x0A);
    bus.Write8(0xFF40, 0x92); Tick(bus, 63);
    t.Expect(bus.ppu().frame()[2] == blue, "CGB OBJ priority follows OAM order");
    bus.Write8(0xFF40, 0); bus.Write8(0xFF6C, 1); bus.Write8(0xFF40, 0x92); Tick(bus, 63);
    t.Expect(bus.ppu().frame()[2] == green && bus.Read8(0xFF6C) == 0xFF, "OPRI enables coordinate priority");
    bus.Write8(0xFF40, 0); bus.SetCgb(true, true); bus.Write8(0xFF47, 0x0C); bus.Write8(0xFF48, 0x08); bus.Write8(0xFF49, 0x08);
    Palette(bus, false, 0, 3, 0x001F); Palette(bus, true, 0, 2, 0x03E0); Palette(bus, true, 1, 2, 0x7C00);
    Tile(bus, 1, 0xFF, 0); Sprite(bus, 0, 8, 16, 1, 0x10); Sprite(bus, 1, 0, 0, 0);
    bus.Write8(0xFF40, 0x93); Tick(bus, 63);
    t.Expect(bus.ppu().frame()[0] == blue && bus.ppu().frame()[8] == white, "compatibility mode maps OBP1 through CGB OBJ palette one");
    bus.Write8(0xFF40, 0); bus.Write8(0xFF40, 0x91); Tick(bus, 63);
    t.Expect(bus.ppu().frame()[0] == red, "compatibility BG ignores attributes and maps BGP through palette zero");
    std::vector<uint8_t> boot(2304); std::string error; bus.LoadBootRom(boot, error); bus.Write8(0xFF4C, 4);
    t.Expect(bus.Read8(0xFF4C) == 0xFF, "boot ROM can select compatibility mode with KEY0");
    bus.Write8(0xFF50, 1); bus.Write8(0xFF4C, 0);
    t.Expect(bus.Read8(0xFF4C) == 0xFF, "KEY0 locks after boot unmaps");
}

void Advance(ingb::Apu& apu, unsigned dots) { while (dots-- != 0) { apu.TickDot(); } }
void Pulse(ingb::Apu& apu) {
    apu.Write8(0xFF26, 0x80); apu.Write8(0xFF24, 0x77); apu.Write8(0xFF25, 0x22);
    apu.Write8(0xFF16, 0x80); apu.Write8(0xFF17, 0xF1); apu.Write8(0xFF18, 0x80); apu.Write8(0xFF19, 0x87);
}
void GbAudio(TestContext& t) {
    ingb::Apu apu; apu.Reset();
    apu.Write8(0xFF30, 0xAB); apu.Write8(0xFF12, 0xF3);
    t.Expect(apu.Read8(0xFF26) == 0x70 && apu.Read8(0xFF12) == 0, "powered-off APU blocks sound writes");
    Pulse(apu);
    t.Expect(apu.Read8(0xFF26) == 0xF2 && apu.Read8(0xFF13) == 0xFF && apu.Read8(0xFF16) == 0xBF && apu.Read8(0xFF19) == 0xBF, "APU unused-bit masks and live channel flags");
    Advance(apu, 70224);
    t.Expect(apu.samples().size() == 1096 && std::any_of(apu.samples().begin(), apu.samples().end(), [](int16_t v) { return v != 0; }), "APU emits 548 nonzero stereo pairs in first frame");
    t.Expect(apu.samples()[0] == apu.samples()[1], "center panning gives equal stereo samples");
    apu.Write8(0xFF26, 0); t.Expect(apu.Read8(0xFF30) == 0xAB && apu.Read8(0xFF24) == 0 && apu.Read8(0xFF26) == 0x70, "power off clears control and preserves wave RAM");
    apu.Reset(); Pulse(apu); apu.Write8(0xFF25, 0x20); Advance(apu, 4096);
    bool left = false, right = false;
    for (size_t i = 0; i < apu.samples().size(); i += 2) { left |= apu.samples()[i] != 0; right |= apu.samples()[i + 1] != 0; }
    t.Expect(left && !right, "NR51 routes channel two to left only");
    apu.Reset(); Pulse(apu); apu.Write8(0xFF25, 2); Advance(apu, 4096);
    left = false; right = false;
    for (size_t i = 0; i < apu.samples().size(); i += 2) { left |= apu.samples()[i] != 0; right |= apu.samples()[i + 1] != 0; }
    t.Expect(!left && right, "NR51 routes channel two to right only");
    apu.Reset(); Pulse(apu); apu.Write8(0xFF16, 63); apu.Write8(0xFF19, 0xC7); Advance(apu, 8192);
    t.Expect((apu.Read8(0xFF26) & 2) == 0, "pulse length expires at first 256-Hz clock");
    apu.Reset(); apu.Write8(0xFF26, 0x80); apu.Write8(0xFF12, 0xF0); apu.Write8(0xFF10, 0x11); apu.Write8(0xFF13, 0xF8); apu.Write8(0xFF14, 0x87);
    t.Expect((apu.Read8(0xFF26) & 1) == 0, "sweep trigger overflow disables channel one");
    apu.Write8(0xFF13, 0); apu.Write8(0xFF14, 0x83);
    t.Expect((apu.Read8(0xFF26) & 1) != 0, "nonoverflowing sweep starts");
    Advance(apu, 8192 * 3); t.Expect((apu.Read8(0xFF26) & 1) != 0, "first sweep keeps frequency in range");
    Advance(apu, 8192 * 4); t.Expect((apu.Read8(0xFF26) & 1) == 0, "second sweep overflow check disables channel");
    apu.Reset(); Pulse(apu); apu.Write8(0xFF17, 0x19); apu.Write8(0xFF19, 0x87);
    auto writer = core::StateStream::Writer(); apu.SyncState(writer); Advance(apu, 65536);
    apu.ClearSamples(); Advance(apu, 8192); const auto enveloped = apu.samples();
    auto reader = core::StateStream::Reader(writer.data()); apu.SyncState(reader);
    apu.ClearSamples(); Advance(apu, 8192);
    const auto energy = [](const std::vector<int16_t>& samples) { int64_t total = 0; for (int v : samples) { total += std::abs(v); } return total; };
    const auto amplitude = [](const std::vector<int16_t>& samples) { const auto range = std::minmax_element(samples.begin(), samples.end()); return *range.second - *range.first; };
    t.Expect(reader.ok() && amplitude(enveloped) > amplitude(apu.samples()), "64-Hz increasing envelope raises pulse amplitude");
    std::array<int64_t, 4> wave_energy{};
    for (unsigned shift = 0; shift < 4; ++shift) {
        apu.Reset(); apu.Write8(0xFF26, 0x80); apu.Write8(0xFF24, 0x77); apu.Write8(0xFF25, 0x44);
        for (unsigned i = 0; i < 16; ++i) { apu.Write8(static_cast<uint16_t>(0xFF30 + i), static_cast<uint8_t>(i * 17)); }
        t.Expect(apu.Read8(0xFF3F) == 0xFF, "wave RAM keeps packed sample nibbles");
        apu.Write8(0xFF1A, 0x80); apu.Write8(0xFF1C, static_cast<uint8_t>(shift << 5)); apu.Write8(0xFF1D, 0xF0); apu.Write8(0xFF1E, 0x87);
        Advance(apu, 262144); apu.ClearSamples(); Advance(apu, 32768); wave_energy[shift] = amplitude(apu.samples());
    }
    t.Expect(wave_energy[1] > wave_energy[2] && wave_energy[2] > wave_energy[3] && wave_energy[3] > wave_energy[0], "wave output shifts select mute, full, half and quarter volume");
    std::vector<int16_t> wide;
    for (unsigned width = 0; width < 2; ++width) {
        apu.Reset(); apu.Write8(0xFF26, 0x80); apu.Write8(0xFF24, 0x77); apu.Write8(0xFF25, 0x88);
        apu.Write8(0xFF21, 0xF0); apu.Write8(0xFF22, width == 0 ? 0 : 8); apu.Write8(0xFF23, 0x80); Advance(apu, 32768);
        t.Expect((apu.Read8(0xFF26) & 8) != 0 && energy(apu.samples()) != 0, "noise LFSR produces active nonzero output");
        if (width == 0) { wide = apu.samples(); } else { t.Expect(wide != apu.samples(), "7-bit and 15-bit noise sequences differ"); }
    }
    apu.Write8(0xFF21, 0); t.Expect((apu.Read8(0xFF26) & 8) == 0, "disabling DAC silences live channel");
    apu.Reset(); apu.Write8(0xFF26, 0x80); apu.Write8(0xFF1A, 0x80); apu.Write8(0xFF1B, 255); apu.Write8(0xFF1E, 0xC0);
    t.Expect((apu.Read8(0xFF26) & 4) != 0, "wave trigger enables DAC-backed channel");
    Advance(apu, 8192); t.Expect((apu.Read8(0xFF26) & 4) == 0, "wave 256-step length expires");
    apu.Write8(0xFF1E, 0x80); apu.Write8(0xFF1A, 0);
    t.Expect((apu.Read8(0xFF26) & 4) == 0, "wave DAC disable clears channel status");
    apu.Reset(); apu.Write8(0xFF26, 0x80); apu.Write8(0xFF20, 63); apu.Write8(0xFF21, 0xF0); apu.Write8(0xFF23, 0xC0);
    Advance(apu, 8192); t.Expect((apu.Read8(0xFF26) & 8) == 0, "noise length shares the 256-Hz clock");
    MemoryBus normal, fast; normal.Reset(); fast.Reset(); normal.SetCgb(true, false); fast.SetCgb(true, false);
    Pulse(normal.apu()); Pulse(fast.apu()); fast.Write8(0xFF4D, 1); fast.SwitchSpeed();
    Tick(normal, 17556); Tick(fast, 35112);
    auto normal_state = core::StateStream::Writer(), fast_state = core::StateStream::Writer();
    normal.apu().SyncState(normal_state); fast.apu().SyncState(fast_state);
    t.Expect(normal_state.data() == fast_state.data(), "all APU clocks and stereo output remain identical across CPU speeds");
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

// Hands packets over at once; the consoles are stepped side by side.
struct CableHub {
    struct End final : ingb::SerialLink {
        End* other = nullptr;
        std::vector<ingb::SerialPacket> inbox;
        bool here = false;
        bool Exchange(const std::vector<ingb::SerialPacket>& sent, std::vector<ingb::SerialPacket>& received) override {
            here = true;
            if (other->here) { other->inbox.insert(other->inbox.end(), sent.begin(), sent.end()); }
            received = std::move(inbox); inbox.clear();
            return other->here;
        }
        void Leave() override { here = false; inbox.clear(); }
    };
    std::array<End, 2> ends;
    CableHub() { ends[0].other = &ends[1]; ends[1].other = &ends[0]; }
};
void LinkCable(TestContext& t) {
    CableHub hub; std::array<ingb::Core, 2> gb; std::string error;
    auto rom = Rom(); rom[0x143] = 0x80;
    for (unsigned i = 0; i < 2; ++i) { gb[i].LoadRom(rom, error); gb[i].SetLink(&hub.ends[i]); }
    auto& a = gb[0].bus(); auto& b = gb[1].bus();
    const auto run = [&](unsigned cycles) { while (cycles-- != 0) { a.TickM(); b.TickM(); } };
    const auto send = [](MemoryBus& bus, uint8_t value, uint8_t control) {
        bus.Write8(0xFF0F, 0); bus.Write8(0xFF01, value); bus.Write8(0xFF02, control);
    };
    const auto got = [](MemoryBus& bus, uint8_t value) {
        return bus.Read8(0xFF01) == value && (bus.Read8(0xFF02) & 0x80) == 0 && (bus.Read8(0xFF0F) & 8) != 0;
    };
    send(b, 0x3C, 0x80); send(a, 0x55, 0x80); run(4000);
    t.Expect(b.Read8(0xFF01) == 0x3C && (b.Read8(0xFF02) & 0x80) && (b.Read8(0xFF0F) & 8) == 0, "two external clocks wait for each other");
    send(a, 0xA5, 0x81); run(1023);
    t.Expect((a.Read8(0xFF02) & 0x80) != 0 && (a.Read8(0xFF0F) & 8) == 0, "an answered byte still takes its eight bits");
    run(1); t.Expect(got(a, 0x3C) && got(b, 0xA5), "master and slave swap bytes and both get the serial interrupt");
    bool all = true;
    for (unsigned i = 0; i < 256; ++i) { // the roles change every time
        auto& master = i % 2 != 0 ? a : b; auto& slave = i % 2 != 0 ? b : a;
        send(slave, static_cast<uint8_t>(i), 0x80); send(master, static_cast<uint8_t>(~i), i % 3 == 0 ? 0x83 : 0x81); run(2048);
        all = all && got(master, static_cast<uint8_t>(i)) && got(slave, static_cast<uint8_t>(~i));
    }
    t.Expect(all, "every byte arrives in both directions, also with the CGB's fast clock");
    b.Write8(0xFF02, 0); send(a, 0x77, 0x81); run(700); send(b, 0x11, 0x80); run(2000);
    t.Expect(got(a, 0x11) && got(b, 0x77), "a slave that arms a moment late still gets the byte");
    b.Write8(0xFF02, 0); send(a, 0x78, 0x81); run(8000); send(b, 0x12, 0x80); run(4000);
    t.Expect(got(a, 0xFF) && (b.Read8(0xFF02) & 0x80) && b.Read8(0xFF01) == 0x12, "a slave that is not ready costs the master an FF and gets no stale byte");
    send(a, 1, 0x81); send(b, 2, 0x81); run(8000);
    t.Expect(got(a, 0xFF) && got(b, 0xFF), "two masters read an open line");
    gb[1].SetLink(nullptr); send(a, 0x44, 0x81); run(8000);
    t.Expect(got(a, 0xFF), "pulling the cable leaves the master with FF");
    gb[0].SetLink(nullptr); send(a, 0x44, 0x81); run(1023);
    const bool pending = (a.Read8(0xFF02) & 0x80) != 0; run(1);
    send(b, 0x66, 0x80); run(20000);
    t.Expect(pending && got(a, 0xFF) && (b.Read8(0xFF02) & 0x80) && b.Read8(0xFF01) == 0x66 && (b.Read8(0xFF0F) & 8) == 0,
        "without a cable the master reads FF after 1024 cycles and the slave waits forever");
    send(a, 0, 0x83); run(32); t.Expect(got(a, 0xFF) && a.Read8(0xFF02) == 0x7F, "the CGB's fast clock moves a byte in 32 cycles");
    gb[0].LoadRom(Rom(), error); send(a, 0, 0x83); run(32);
    t.Expect((a.Read8(0xFF02) & 0x80) != 0 && (a.Read8(0xFF02) & 2) != 0, "a DMG has no fast clock and reads its bit as 1");
}
#ifdef _WIN32
// Two windows: both adapters on their own thread, joined by the real sockets.
void LinkCableWindows(TestContext& t) {
    const auto dir = MakeTempRoot() / "gb-link";
    // Keeps swapping bytes until the wanted one comes, then stores it at C000.
    const auto program = [](uint8_t out, uint8_t control, uint8_t wanted) {
        auto rom = Rom(); rom[0x100] = 0xC3; rom[0x101] = 0x50; rom[0x102] = 0x01; // JP 0150h
        const uint8_t code[] = {0x3E, out, 0xE0, 0x01, 0x3E, control, 0xE0, 0x02, // SB, SC
            0xF0, 0x02, 0x07, 0x38, 0xFB,                                         // until SC bit 7 clears
            0xF0, 0x01, 0xFE, wanted, 0x20, 0x03, 0xEA, 0x00, 0xC0,               // keep it if it is the one
            0x06, 0x00, 0x05, 0x20, 0xFD, 0x18, 0xE3};                            // a pause for the slave, and again
        std::copy(std::begin(code), std::end(code), rom.begin() + 0x150);
        return rom;
    };
    WriteFile(dir / "a.gb", program(0xA5, 0x81, 0x3C)); WriteFile(dir / "b.gb", program(0x3C, 0x80, 0xA5));
    for (const std::array<int, 2> players : {std::array<int, 2>{0, 0}, std::array<int, 2>{2, 1}}) {
    std::array<bool, 2> passed{}, booted{}; std::array<std::atomic<bool>, 2> done{};
    const auto window = [&](unsigned i) {
        cores::InHouseGbCoreAdapter gb; core::BootRequest request; request.local_wireless = true; std::string error;
        request.lan_peer_ip = "127.0.0.1"; request.lan_player_slot = players[i];
        booted[i] = gb.Configure(request, error) && gb.LoadPrimaryRom(dir / (i == 0 ? "a.gb" : "b.gb"), error);
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (booted[i] && !(done[0] && done[1]) && std::chrono::steady_clock::now() < end && gb.RunFrame(error)) {
            if (gb.core().bus().Read8(0xC000) == (i == 0 ? 0x3C : 0xA5)) { passed[i] = true; done[i] = true; }
        }
    };
    std::thread other(window, 1u); window(0); other.join();
    t.Expect(booted[0] && booted[1] && passed[0] && passed[1], "two windows swap bytes over the loopback link, player " + std::to_string(players[0]));
    }
    std::filesystem::remove_all(dir);
}
#endif

std::vector<uint8_t> SgbRom() { auto rom = Rom(); rom[0x146] = 3; rom[0x14B] = 0x33; return rom; }
void Packets(MemoryBus& bus, std::vector<uint8_t> bytes) {
    bytes.resize((bytes.size() + 15) / 16 * 16);
    const auto pulse = [&](uint8_t lines) { bus.Write8(0xFF00, lines); Tick(bus, 5); bus.Write8(0xFF00, 0x30); Tick(bus, 15); };
    for (size_t i = 0; i < bytes.size(); ++i) {
        if (i % 16 == 0) { pulse(0); }
        for (unsigned bit = 0; bit < 8; ++bit) { pulse(((bytes[i] >> bit) & 1) != 0 ? 0x10 : 0x20); }
        if (i % 16 == 15) { pulse(0x20); }
    }
}
// Shows 4 KiB the way games do for a _TRN command, sends it, and lets the picture reach the SNES.
void VramTransfer(ingb::Core& gb, uint8_t command, uint8_t target, const std::vector<uint8_t>& data) {
    auto& bus = gb.bus(); std::string error;
    bus.Write8(0xFF40, 0); bus.Write8(0xFF47, 0xE4); bus.Write8(0xFF42, 0); bus.Write8(0xFF43, 0);
    for (unsigned i = 0; i < 0x1000; ++i) { bus.Write8(static_cast<uint16_t>(0x8000 + i), i < data.size() ? data[i] : 0); }
    for (unsigned i = 0; i < 256; ++i) { bus.Write8(static_cast<uint16_t>(0x9800 + i / 20 * 32 + i % 20), static_cast<uint8_t>(i)); }
    bus.Write8(0xFF40, 0x91);
    Packets(bus, {static_cast<uint8_t>(command * 8 + 1), target});
    for (unsigned i = 0; i < 4; ++i) { gb.RunFrame(error); }
}
uint32_t Pixel(const ingb::Core& gb, unsigned x, unsigned y) { const auto p = gb.picture(); return p.pixels[y * p.width + x]; }
void Put(std::vector<uint8_t>& out, size_t at, unsigned word) { out[at] = static_cast<uint8_t>(word); out[at + 1] = static_cast<uint8_t>(word >> 8); }
constexpr uint32_t sgb_red = 0xFF0000FF, sgb_green = 0xFF00FF00, sgb_blue = 0xFFFF0000;

void SgbPackets(TestContext& t) {
    ingb::Core gb; std::string error; gb.LoadRom(SgbRom(), error); auto& bus = gb.bus();
    t.Expect(!bus.sgb() && gb.cpu().c == 0x13, "the Super Game Boy is opt-in for the core");
    gb.SetSgb(true); gb.LoadRom(Rom(), error); t.Expect(!bus.sgb(), "a game without the SGB flag gets a plain DMG");
    auto rom = SgbRom(); rom[0x14B] = 1; gb.LoadRom(rom, error); t.Expect(!bus.sgb(), "the old licensee code has to be 33h");
    rom = SgbRom(); rom[0x143] = 0x80; gb.LoadRom(rom, error); t.Expect(!bus.sgb() && gb.model() == ingb::GbModel::Cgb, "color games stay on the CGB");
    gb.LoadRom(SgbRom(), error);
    t.Expect(bus.sgb() && gb.cpu().a == 1 && gb.cpu().f == 0 && gb.cpu().c == 0x14 && gb.cpu().h == 0xC0 && gb.cpu().l == 0x60, "SGB direct-boot registers");
    const auto id = [&] { return bus.Read8(0xFF00) & 15; };
    const auto next = [&] { bus.Write8(0xFF00, 0x20); bus.Write8(0xFF00, 0x10); bus.Write8(0xFF00, 0x30); };
    next(); t.Expect(id() == 15, "one player: the joypad number stays F");
    Packets(bus, {0x89, 1}); t.Expect(id() == 15, "MLT_REQ starts with player one");
    next(); t.Expect(id() == 14, "the number moves on when P15 rises"); next(); t.Expect(id() == 15, "two players take turns");
    Packets(bus, {0x89, 3}); std::set<int> ids;
    for (unsigned i = 0; i < 4; ++i) { ids.insert(id()); next(); }
    t.Expect(ids == std::set<int>({12, 13, 14, 15}), "four players have four numbers");
    while (id() != 15) { next(); }
    bus.SetButtons(1); bus.Write8(0xFF00, 0x20); const int first = id(); next(); bus.Write8(0xFF00, 0x20); const int second = id();
    bus.SetButtons(0); bus.Write8(0xFF00, 0x30);
    t.Expect(first == 14 && second == 15, "only player one has the gamepad");
    Packets(bus, {0x89, 0}); next(); t.Expect(id() == 15, "MLT_REQ 0 ends multiplayer");
    // A packet whose stop bit is 1 does not count.
    const auto pulse = [&](uint8_t lines) { bus.Write8(0xFF00, lines); bus.Write8(0xFF00, 0x30); };
    pulse(0);
    for (unsigned bit = 0; bit < 128; ++bit) { pulse(((bit < 8 ? 0x89 >> bit : bit == 8) & 1) != 0 ? 0x10 : 0x20); }
    pulse(0x10); next(); t.Expect(id() == 15, "a bad stop bit drops the packet");
}
void SgbColors(TestContext& t) {
    ingb::Core gb; std::string error; gb.SetSgb(true); gb.LoadRom(SgbRom(), error); auto& bus = gb.bus();
    // Every tile is shade 1, under palettes that give away which one is used.
    const auto solid = [&] {
        bus.Write8(0xFF40, 0); bus.Write8(0xFF47, 0xE4); Tile(bus, 0, 0xFF, 0);
        for (unsigned i = 0; i < 0x400; ++i) { bus.Write8(static_cast<uint16_t>(0x9800 + i), 0); }
        bus.Write8(0xFF40, 0x91);
    };
    const auto frames = [&] { gb.RunFrame(error); gb.RunFrame(error); };
    solid(); frames();
    t.Expect(gb.picture().width == 160 && gb.picture().height == 144 && Pixel(gb, 0, 0) == ingb::Rgb555(0x56B5), "without a border the picture stays 160 by 144, in gray");
    Packets(bus, {0x01, 0x34, 0x12, 0x1F, 0, 0, 0, 0, 0, 0xE0, 0x03});       // PAL01: red, green
    Packets(bus, {0x09, 0x34, 0x12, 0x00, 0x7C, 0, 0, 0, 0, 0xFF, 0x03}); // PAL23: blue, yellow
    frames(); t.Expect(Pixel(gb, 0, 0) == sgb_red, "PAL01 colors the picture");
    constexpr uint32_t yellow = 0xFF00FFFF;
    const auto tile = [&](unsigned x, unsigned y) { return Pixel(gb, x * 8 + 3, y * 8 + 3); };
    Packets(bus, {0x21, 1, 7, 0x39, 2, 3, 6, 8}); frames();                    // inside 1, line 2, outside 3
    t.Expect(tile(3, 4) == sgb_green && tile(2, 3) == sgb_blue && tile(6, 8) == sgb_blue && tile(7, 8) == yellow && tile(0, 0) == yellow, "ATTR_BLK colors inside, line and outside");
    Packets(bus, {0x21, 1, 1, 0x00, 2, 3, 6, 8}); frames();
    t.Expect(tile(3, 4) == sgb_red && tile(2, 3) == sgb_red && tile(1, 3) == yellow, "ATTR_BLK inside alone takes the line along");
    Packets(bus, {0x22, 3, 4, 0x10, 0, 0, 19, 17, 1, 1, 0, 0, 19, 17, 1, 2, 5, 5, 5, 5}); frames();
    t.Expect(tile(5, 5) == sgb_blue && tile(4, 5) == sgb_green, "ATTR_BLK sets go on in the second packet");
    Packets(bus, {0x29, 2, 0x80 | 0x40 | 4, 0x60 | 7}); frames();
    t.Expect(tile(0, 4) == sgb_blue && tile(7, 4) == yellow && tile(7, 0) == yellow, "ATTR_LIN draws rows and columns, later ones on top");
    Packets(bus, {0x31, 0x40 | 0x30 | 0x04 | 0x02, 9}); frames();
    t.Expect(tile(0, 8) == sgb_green && tile(0, 9) == yellow && tile(0, 10) == sgb_blue, "ATTR_DIV splits above and below");
    Packets(bus, {0x39, 19, 0, 3, 0, 0, 0x1B}); frames();
    t.Expect(tile(19, 0) == sgb_red && tile(0, 1) == sgb_green && tile(1, 1) == sgb_blue && tile(2, 1) == sgb_green, "ATTR_CHR wraps to the next row and stops at its count");
    Packets(bus, {0x39, 0, 17, 2, 0, 1, 0xC0}); frames();
    t.Expect(tile(0, 17) == yellow && tile(1, 0) == sgb_red, "ATTR_CHR also goes from top to bottom");
    Packets(bus, {0x21, 0xFF, 7, 0, 31, 31, 31, 31}); Packets(bus, {0x29, 0xFF, 0xFF, 0x7F}); Packets(bus, {0x39, 255, 255, 255, 255, 0});
    frames(); t.Expect(gb.RunFrame(error), "attributes off the screen are ignored");

    std::vector<uint8_t> palettes(0x1000), files(0x1000, 0xAA); // every tile palette 2 ...
    Put(palettes, 511 * 8 + 2, 0x03E0); Put(palettes, 300 * 8 + 2, 0x7C00);
    std::fill(files.begin() + 44 * 90, files.begin() + 45 * 90, uint8_t{0x55}); // ... but palette 1 in the last file
    const auto before = Pixel(gb, 0, 0);
    Packets(bus, {0xB9, 1}); frames(); const auto frozen = Pixel(gb, 0, 0);
    VramTransfer(gb, 0x0B, 0, palettes); VramTransfer(gb, 0x15, 0, files);
    t.Expect(frozen == before && Pixel(gb, 0, 0) == before && Pixel(gb, 159, 100) != 0, "MASK_EN keeps transfers off the screen");
    solid(); Packets(bus, {0x51, 0, 0, 0xFF, 0x01, 0x2C, 0x01, 0, 0, 0xC0 | 44}); frames();
    t.Expect(tile(0, 0) == sgb_green && tile(19, 17) == sgb_green, "PAL_SET picks system palettes and an attribute file, and ends the mask");
    Packets(bus, {0xB1, 0}); frames(); t.Expect(tile(0, 0) == sgb_blue, "ATTR_SET picks another file");
    Packets(bus, {0xB9, 2}); gb.RunFrame(error); t.Expect(tile(0, 0) == black, "MASK_EN 2 is black");
    Packets(bus, {0x01, 0xE0, 0x03}); Packets(bus, {0xB9, 3}); gb.RunFrame(error); t.Expect(tile(0, 0) == sgb_green, "MASK_EN 3 is color 0");
    Packets(bus, {0xB1, 0x40}); frames(); t.Expect(tile(0, 0) == sgb_blue, "ATTR_SET can end the mask");
}
void SgbBorder(TestContext& t) {
    ingb::Core gb; std::string error; gb.SetSgb(true); gb.LoadRom(SgbRom(), error); auto& bus = gb.bus();
    std::vector<uint8_t> low(0x1000), high(0x1000), screen(0x1000);
    low[32] = 0x80; low[32 + 17] = 0x80;              // tile 1: its top left pixel is color 9
    std::fill(high.begin(), high.begin() + 32, uint8_t{0xFF}); // tile 80h: color 15 all over
    Put(screen, 0, 0x1001); Put(screen, 2, 0x5001); Put(screen, 4, 0x9001); // tile 1 plain, X- and Y-flipped
    Put(screen, (5 * 32 + 6) * 2, 0x1480); // over the game's first tile, with palette 5
    Put(screen, 0x800 + 9 * 2, 0x001F); Put(screen, 0x800 + (16 + 15) * 2, 0x7C00);
    Packets(bus, {0x01, 0xE0, 0x03, 0x1F, 0}); // color 0 is green
    Packets(bus, {0xB9, 1});
    VramTransfer(gb, 0x13, 0, low); VramTransfer(gb, 0x13, 1, high);
    t.Expect(gb.picture().width == 160, "tiles alone are not a border");
    VramTransfer(gb, 0x14, 0, screen);
    bus.Write8(0xFF40, 0); Tile(bus, 0, 0xFF, 0);
    for (unsigned i = 0; i < 0x400; ++i) { bus.Write8(static_cast<uint16_t>(0x9800 + i), 0); }
    bus.Write8(0xFF40, 0x91); Packets(bus, {0xB9, 0}); gb.RunFrame(error); gb.RunFrame(error);
    t.Expect(gb.picture().width == 256 && gb.picture().height == 224, "a border makes the picture 256 by 224");
    if (gb.picture().width != 256) { return; }
    t.Expect(Pixel(gb, 0, 0) == sgb_red && Pixel(gb, 15, 0) == sgb_red && Pixel(gb, 16, 7) == sgb_red && Pixel(gb, 1, 0) == sgb_green, "border tiles have 16 colors, flips and a transparent color 0");
    t.Expect(Pixel(gb, 48, 40) == sgb_blue && Pixel(gb, 56, 40) == sgb_red && Pixel(gb, 207, 183) == sgb_red && Pixel(gb, 47, 100) == sgb_green &&
        Pixel(gb, 208, 100) == sgb_green && Pixel(gb, 100, 184) == sgb_green, "the game sits in the middle and the border may cover it");
    const std::vector<uint32_t> shown(gb.picture().pixels, gb.picture().pixels + 256 * 224);
    const auto state = gb.SaveState(); gb.RunFrame(error); const auto next = gb.SaveState();
    gb.Reset(); t.Expect(gb.picture().width == 160, "a reset takes the border away");
    t.Expect(gb.LoadState(state, error) && gb.SaveState() == state && gb.picture().width == 256 &&
        std::equal(shown.begin(), shown.end(), gb.picture().pixels), "a state brings the border back at once");
    gb.RunFrame(error); t.Expect(gb.SaveState() == next, "and goes on the same way");
    gb.SetSgb(false); gb.LoadState(state, error);
    t.Expect(gb.picture().width == 160 && Pixel(gb, 8, 0) == sgb_red, "with the option off a state shows no border");
    ingb::Core plain; plain.LoadRom(Rom(), error);
    t.Expect(!plain.LoadState(state, error) && plain.picture().width == 160, "another game refuses the state");
}
void StatesBeforeSgb(TestContext& t) {
    ingb::Core gb; std::string error; gb.LoadRom(SgbRom(), error); gb.RunFrame(error);
    const auto now = gb.SaveState();
    auto old = now; old.resize(old.size() - 8 - 5); old[4] = 19; // no checksum, no "SGB_" with its flag, version 19
    uint64_t hash = 0xCBF29CE484222325u;
    for (const uint8_t byte : old) { hash = (hash ^ byte) * 0x100000001B3u; }
    for (unsigned i = 0; i < 8; ++i) { old.push_back(static_cast<uint8_t>(hash >> (i * 8))); }
    gb.SetSgb(true); gb.Reset(); gb.RunFrame(error);
    t.Expect(gb.bus().sgb() && gb.LoadState(old, error) && !gb.bus().sgb() && gb.SaveState() == now, "a version 19 state goes on on a plain Game Boy: " + error);
    gb.Reset(); t.Expect(gb.bus().sgb(), "and a reset starts the Super Game Boy");
}

void GameGenie(TestContext& t) {
    auto rom = Rom(1, 1);
    rom[0x143] = 0x80;
    rom[0x0123] = 0x56;
    rom[0x4A17] = 0xC8;
    rom[0x8A17] = 0xC9;
    rom[0x4000] = 1u;
    rom[0x8000] = 2u;
    ingb::Core gb;
    std::string error;
    t.Expect(gb.LoadRom(rom, error), "load synthetic GBC ROM with three distinct banks");
    auto& bus = gb.bus();
    std::vector<core::CheatEntry> cheats = {{"Always patch", "A5123F\n990-00B", true},
                                          {"Only the matching bank", "00A-17B-C49", true}};
    gb.SetRomPatches(core::CheatEngine::GbRomPatches(cheats));
    t.Expect(bus.CpuRead8(0x0123) == 0xA5u && bus.CpuRead8(0x4000) == 0x99u && bus.CpuRead8(0x4A17) == 0u,
        "Game Genie patches CPU reads in the fixed and switchable banks");
    bus.Write8(0x2000, 2);
    t.Expect(bus.CpuRead8(0x4000) == 0x99u && bus.CpuRead8(0x4A17) == 0xC9u,
        "six-digit patches follow bank switches and nine-digit patches require the original byte to match");
    cheats[1].enabled = false;
    gb.SetRomPatches(core::CheatEngine::GbRomPatches(cheats));
    bus.Write8(0x2000, 1);
    t.Expect(bus.Read8(0x4A17) == 0xC8u && bus.Read8(0x0123) == 0xA5u,
        "disabling a code immediately restores that byte and keeps other patches");
    gb.ClearRomPatches();
    t.Expect(bus.Read8(0x0123) == 0x56u && bus.Read8(0x4000) == 1u &&
        bus.cartridge().Read8(0x4A17) == 0xC8u, "clearing the table restores reads without changing the ROM");
}

void IdleSaveFlush(TestContext& t) {
    // Battery-backed MBC1 ROM (type 0x03, 8 KiB SRAM) executing an infinite JR -2 loop.
    const auto dir = MakeTempRoot() / "gb-idle-save";
    const auto rom_path = dir / "game.gb";
    const auto sav_path = dir / "game.sav";
    WriteFile(rom_path, Rom(0x03u, 0x00u, 0x02u));
    ingb::Core gb;
    std::string error;
    t.Expect(gb.LoadRom(rom_path, error) && gb.bus().cartridge().LoadBattery(sav_path, error), "load battery-backed GB ROM");
    gb.bus().Write8(0x0000u, 0x0Au); // enable SRAM
    gb.bus().Write8(0xA000u, 0x5Au);
    t.Expect(gb.bus().cartridge().file().dirty(), "SRAM write marks battery file dirty");
    for (int i = 0; i < 65; ++i) {
        if (!gb.RunFrame(error)) break;
    }
    std::vector<uint8_t> on_disk;
    t.Expect(!gb.bus().cartridge().file().dirty() && core::ReadWholeFile(sav_path, on_disk, error) &&
        !on_disk.empty() && on_disk[0] == 0x5Au,
        "GB battery save flushes to disk automatically after ~1s of quiet frames");
}
}
std::vector<NamedTest> GbTests() {
    return {{"GB PPU timing and STAT", Timing}, {"GB backgrounds", Background}, {"GB window counter", Window},
        {"GB objects", Objects}, {"GB cartridge mappers", Mappers}, {"GB RTC and persistence", Rtc}, {"GB core boot and state", CoreBoot},
        {"CGB banks and DMA", CgbBanksAndDma}, {"CGB speed and state", CgbSpeed}, {"CGB palette and pixels", CgbPixels}, {"GB audio", GbAudio},
        {"GB link cable", LinkCable}, {"GB/GBC Game Genie ROM patches", GameGenie}, {"GB idle battery save flush", IdleSaveFlush},
#ifdef _WIN32
        {"GB link cable between windows", LinkCableWindows},
#endif
        {"SGB packets", SgbPackets}, {"SGB colors", SgbColors}, {"SGB border", SgbBorder}, {"GB states before SGB", StatesBeforeSgb}};
}
} // namespace emugbds::tests
