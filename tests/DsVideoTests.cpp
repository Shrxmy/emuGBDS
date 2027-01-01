#include "TestSupport.h"

namespace emugbds::tests {
namespace {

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

    // Two banks in one place: reads are ORed, writes reach both.
    arm9.Write8(0x04000240u, 0x80u); // A and B: LCDC
    arm9.Write8(0x04000241u, 0x80u);
    arm9.Write32(0x06800000u, 0x0000FF01u);
    arm9.Write32(0x06820000u, 0x00FF0002u);
    arm9.Write8(0x04000240u, 0x81u); // both to engine A's BG area
    arm9.Write8(0x04000241u, 0x81u);
    t.Expect(arm9.Read32(0x06000000u) == 0x00FFFF03u, "overlapping banks answer together");
    arm9.Write32(0x06000004u, 0x12345678u);
    t.Expect(arm9.Read32(0x06000004u) == 0x12345678u, "a write to both reads back");
    arm9.Write8(0x04000240u, 0x80u);
    arm9.Write8(0x04000241u, 0x80u);
    t.Expect(arm9.Read32(0x06800000u) == 0x0000FF01u && arm9.Read32(0x06820000u) == 0x00FF0002u, "apart again, each has its own");
    t.Expect(arm9.Read32(0x06800004u) == 0x12345678u && arm9.Read32(0x06820004u) == 0x12345678u, "and what was written to both");
}

// GBATEK "DS Window Glitches": lines 256-262 count as 0-6 for a window's first line.
void TestIndsWindowLines(TestContext& t) {
    emugbds::inds::MemoryBus bus;
    auto& arm9 = bus.arm9();
    auto& engine = bus.engine(0);
    std::vector<uint32_t> line(256u);
    arm9.Write32(0x04000304u, 0x0003u);
    arm9.Write16(0x05000000u, 0x7FFFu);     // white backdrop,
    arm9.Write16(0x04000050u, 0x00E0u);     // which effects darken
    arm9.Write16(0x04000054u, 16u);
    arm9.Write16(0x04000048u, 0x0020u);     // inside window 0 only
    arm9.Write16(0x0400004Au, 0x0000u);
    arm9.Write16(0x04000040u, 0x00FFu);     // the whole line but its last pixel
    const auto lines = [&](uint32_t control, uint32_t blank_control, uint16_t range) { // which lines of a second frame are in the window
        arm9.Write16(0x04000044u, range);
        std::string shown;
        for (uint32_t frame = 0u; frame < 2u; ++frame) {
            for (uint32_t vcount = 0u; vcount < 263u; ++vcount) {
                arm9.Write32(0x04000000u, vcount >= 192u ? blank_control : control);
                engine.StartLine(vcount);
                if (vcount < 192u) {
                    engine.RenderLine(vcount, true, line.data());
                    if (frame == 1u && ((line[0] & 0xFFu) == 0u) != (!shown.empty() && shown.back() == '+')) {
                        shown += std::to_string(vcount) + ((line[0] & 0xFFu) == 0u ? "+" : "-");
                    }
                }
            }
        }
        return shown;
    };
    constexpr uint32_t kWindow = 0x00012000u;
    constexpr uint32_t kOff = 0x00010000u;
    const std::string plain = lines(kWindow, kWindow, 0x0A14u);
    t.Expect(plain == "10+20-", "a window from line 10 to 19: " + plain);
    const std::string early = lines(kWindow, kWindow, 0x0314u);
    t.Expect(early == "0+20-", "one from line 3 opens in V-Blank and shows from line 0: " + early);
    const std::string off = lines(kWindow, kOff, 0x0314u);
    t.Expect(off == "3+20-", "not when it is off in V-Blank: " + off);
    const std::string wrapped = lines(kWindow, kWindow, 0xB40Au);
    t.Expect(wrapped == "0+10-180+", "one that ends above its start wraps around: " + wrapped);
    const std::string empty = lines(kWindow, kWindow, 0x1414u);
    t.Expect(empty.empty(), "one of no lines never shows: " + empty);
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

    // A picture nobody will see is still captured, and the line for the screen is left as it was.
    std::fill(line.begin(), line.end(), 0x12345678u);
    arm9.Write16(0x05000000u, 0x4321u);
    arm9.Write32(0x04000064u, 0x80300000u);
    bus.engine(0).set_unseen(true);
    for (uint32_t y = 0u; y < 192u; ++y) {
        bus.engine(0).RenderLine(y, true, line.data());
    }
    bus.engine(0).set_unseen(false);
    t.Expect(bus.video().LcdcBank16(0u, 191u * 256u + 255u) == 0xC321u && (arm9.Read32(0x04000064u) & 0x80000000u) == 0u,
        "an unseen picture is still captured");
    t.Expect(line[0] == 0x12345678u, "an unseen picture is not drawn");
    arm9.Write16(0x05000000u, 0x1234u);
    arm9.Write32(0x04000064u, 0x80300000u);
    for (uint32_t y = 0u; y < 192u; ++y) {
        bus.engine(0).RenderLine(y, true, line.data());
    }

    // Blend source A with source B (the bank as it is now) at EVA = EVB = 8: the same colour comes back.
    arm9.Write32(0x04000064u, 0xC0300808u);        // enable, A+B blended, EVA 8, EVB 8
    for (uint32_t y = 0u; y < 192u; ++y) {
        bus.engine(0).RenderLine(y, true, line.data());
    }
    t.Expect(bus.video().LcdcBank16(0u, 100u * 256u + 7u) == 0x9234u, "A+B capture blends by EVA/EVB");

    // One bank can be shown and captured into at once (GBATEK: the captured picture is displayed "in the
    // following frames"): the screen gets the old line, the bank the new one.
    arm9.Write32(0x04000000u, 0x00020000u);        // VRAM display of bank A
    arm9.Write16(0x05000000u, 0x001Fu);            // new backdrop: red
    arm9.Write32(0x04000064u, 0x80300000u);
    bus.engine(0).RenderLine(0u, true, line.data());
    t.Expect(line[9] == 0xFF218CA5u, "VRAM display shows the bank as it was before this line's capture");
    t.Expect(bus.video().LcdcBank16(0u, 9u) == 0x801Fu, "and the capture lands in it for the next frame");
}

// Polygon and vertex RAM (GBATEK "DS 3D Status", "DS 3D Display Control"): 2048 polygons, 6144 vertices.
void TestIndsGpu3dMemory(TestContext& t) {
    emugbds::inds::MemoryBus bus;
    auto& arm9 = bus.arm9();
    auto& gpu = bus.gpu3d();
    const auto port = [&](uint32_t command, uint32_t value) { gpu.WriteWord(0x04000400u + command * 4u, value, 0xFFFFFFFFu); };
    const auto settle = [&] { gpu.Advance(1u << 24); };
    const auto vertex = [&](int32_t x, int32_t y, int32_t z = 0) {
        port(0x23u, (static_cast<uint32_t>(x) & 0xFFFFu) | (static_cast<uint32_t>(y) << 16u));
        port(0x23u, static_cast<uint32_t>(z) & 0xFFFFu);
    };
    const auto swap = [&] {
        port(0x50u, 0u);
        settle();
        gpu.StartVBlank();
        settle();
    };
    const auto count = [&] { settle(); return gpu.ReadWord(0x04000604u); }; // RAM_COUNT
    const auto strip = [&](uint32_t type, uint32_t vertices) {
        port(0x40u, type);
        for (uint32_t i = 0u; i < vertices; ++i) {
            vertex(static_cast<int32_t>(i / 2u % 8u) * 0x100, (i & 1u) != 0u ? 0x400 : 0);
        }
    };
    port(0x29u, 0x001F00C0u); // solid, both sides
    strip(3u, 8u);
    t.Expect(count() == (3u | (8u << 16u)), "quads of a strip share vertices: 4 + (N - 1) * 2");
    swap();
    strip(2u, 6u);
    t.Expect(count() == (4u | (6u << 16u)), "triangles of a strip share vertices: 3 + (N - 1)");
    swap();
    strip(1u, 8u);
    t.Expect(count() == (2u | (8u << 16u)), "separate quads share nothing");
    swap();
    port(0x40u, 3u); // the second quad reaches past the right edge
    for (const int32_t x : {0, 0x800, 0x1800}) {
        vertex(x, 0);
        vertex(x, 0x400);
    }
    t.Expect(count() == (2u | (8u << 16u)), "a clipped quad of a strip is stored on its own");
    swap();

    // Quads that fit only because the strip shares its vertices, then one more than polygon RAM holds.
    port(0x40u, 3u);
    for (uint32_t i = 0u; i < 2048u * 2u + 2u; ++i) {
        vertex(static_cast<int32_t>(i % 16u) * 0x80, (i & 1u) != 0u ? 0x400 : 0);
        if ((i & 63u) == 0u) {
            settle();
        }
    }
    t.Expect((count() & 0xFFFu) == 2048u, "a strip fills polygon RAM before vertex RAM");
    t.Expect((arm9.Read16(0x04000060u) & 0x3000u) == 0u, "exactly full is not an overflow");
    vertex(0, 0);
    vertex(0, 0x400);
    settle();
    t.Expect((arm9.Read16(0x04000060u) & 0x3000u) == 0x2000u, "one polygon too many sets DISP3DCNT bit 13");
    arm9.Write16(0x04000060u, 0x0009u);
    t.Expect(arm9.Read16(0x04000060u) == 0x2009u, "writing 0 leaves the overflow flag");
    arm9.Write16(0x04000060u, 0x3009u);
    t.Expect(arm9.Read16(0x04000060u) == 0x0009u, "writing 1 acknowledges it, and never sets the underflow flag");
    swap();

    // DISP_1DOT_DEPTH hides polygons smaller than a dot beyond a W, unless POLYGON_ATTR bit 13 is set.
    const auto dots = [&](uint32_t attr, uint16_t depth, int32_t size) {
        gpu.WriteWord(0x04000610u, depth, 0x0000FFFFu);
        port(0x29u, attr);
        port(0x40u, 0u);
        vertex(0x08, 0x08);
        vertex(0x08 + size, 0x08);
        vertex(0x08, 0x08 + size);
        const uint32_t stored = count() & 0xFFFu;
        swap();
        return stored;
    }; // identity matrices: W is 1.0, or 8 in the register's 12.3 format
    t.Expect(dots(0x001F00C0u, 7u, 4) == 0u, "a dot beyond DISP_1DOT_DEPTH is hidden");
    t.Expect(dots(0x001F00C0u, 8u, 4) == 1u, "a dot at that depth is not");
    t.Expect(dots(0x001F20C0u, 7u, 4) == 1u, "nor one with POLYGON_ATTR bit 13 set");
    t.Expect(dots(0x001F00C0u, 7u, 0x100) == 1u, "nor a larger polygon");
}

// The 3D engine driven through its registers (GBATEK "DS 3D Video"), with identity matrices so vertex
// coordinates are clip coordinates.
void TestIndsGpu3d(TestContext& t) {
    using emugbds::inds::Gpu3d;
    emugbds::inds::VideoMemory video;
    Gpu3d gpu(video);
    const auto port = [&](uint32_t command, uint32_t value) { gpu.WriteWord(0x04000400u + command * 4u, value, 0xFFFFFFFFu); };
    const auto settle = [&] { gpu.Advance(1u << 20); }; // long enough for every queued command
    const auto vertex = [&](int32_t x, int32_t y, int32_t z) {
        port(0x23u, (static_cast<uint32_t>(x) & 0xFFFFu) | (static_cast<uint32_t>(y) << 16u));
        port(0x23u, static_cast<uint32_t>(z) & 0xFFFFu);
    };

    // Packed commands: MTX_MODE(1), MTX_IDENTITY, MTX_TRANS(1.0, 2.0, 3.0), then their parameters.
    gpu.WriteWord(0x04000400u, 0x001C1510u, 0xFFFFFFFFu);
    for (uint32_t value : {1u, 0x1000u, 0x2000u, 0x3000u}) {
        gpu.WriteWord(0x04000400u, value, 0xFFFFFFFFu);
    }
    settle();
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
    settle();
    t.Expect((gpu.ReadWord(0x04000600u) & (1u << 27)) != 0u, "SWAP_BUFFERS keeps the geometry engine busy until V-Blank");
    for (int i = 0; i < 5; ++i) { // the first four sit in the PIPE, which GXSTAT does not count
        port(0x20u, 0x001Fu);
    }
    t.Expect(((gpu.ReadWord(0x04000600u) >> 16u) & 0x1FFu) == 1u, "commands after a pending swap wait in the FIFO");
    gpu.StartVBlank();
    t.Expect((gpu.ReadWord(0x04000600u) & (1u << 27)) != 0u, "the swap itself takes time after V-Blank starts");
    settle();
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
    settle();
    gpu.StartVBlank();
    gpu.RenderFrame(1u); // DISP3DCNT: texture mapping on
    t.Expect(gpu.color(10u, 10u) == 0x03E0u && gpu.alpha(10u, 10u) == 31u, "a direct-colour texture modulates to its own colour");

    // Frames without a new list keep the picture, but only while everything it is drawn from stays the same.
    gpu.RenderFrame(1u);
    t.Expect(gpu.color(10u, 10u) == 0x03E0u, "the same list again shows the same picture");
    video.SetBankControl(0u, 0x80u);
    std::fill(texels, texels + 128u, uint8_t{0xFFu}); // white
    video.SetBankControl(0u, 0x83u);
    gpu.RenderFrame(1u);
    t.Expect(gpu.color(10u, 10u) == 0x7FFFu, "a changed texture shows without a new list");
    gpu.RenderFrame(0u);
    t.Expect(gpu.color(10u, 10u) == 0x7FFFu, "without texture mapping the quad is its own white");
    gpu.WriteWord(0x04000350u, 0x001F001Fu, 0xFFFFFFFFu); // CLEAR_COLOR: red
    port(0x50u, 0u); // an empty list
    settle();
    gpu.StartVBlank();
    gpu.RenderFrame(0u);
    t.Expect(gpu.color(10u, 10u) == 0x001Fu, "a new empty list shows the rear plane");
    gpu.WriteWord(0x04000350u, 0x001F03E0u, 0xFFFFFFFFu);
    gpu.RenderFrame(0u);
    t.Expect(gpu.color(10u, 10u) == 0x03E0u, "a changed render register shows without a new list");
    gpu.WriteWord(0x04000350u, 0u, 0xFFFFFFFFu);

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
    settle();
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
    t.Expect((gpu.ReadWord(0x04000600u) & 1u) != 0u, "GXSTAT reports a test that is still queued");
    settle();
    t.Expect((gpu.ReadWord(0x04000600u) & 1u) == 0u, "GXSTAT reports the test finished");
    t.Expect((gpu.ReadWord(0x04000600u) & 2u) != 0u, "a box inside the view volume passes the box test");
    port(0x70u, 0x2000u | (0x2000u << 16u));
    port(0x70u, 0x2000u | (0x0800u << 16u));
    port(0x70u, 0x0800u | (0x0800u << 16u));
    settle();
    t.Expect((gpu.ReadWord(0x04000600u) & 2u) == 0u, "a box outside the view volume fails it");
}

void TestIndsGpu3dEffects(TestContext& t) {
    using emugbds::inds::Gpu3d;
    emugbds::inds::VideoMemory video;
    Gpu3d gpu(video);
    const auto port = [&](uint32_t command, uint32_t value) { gpu.WriteWord(0x04000400u + command * 4u, value, 0xFFFFFFFFu); };
    const auto settle = [&] { gpu.Advance(1u << 20); }; // long enough for every queued command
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
        settle();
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

    // Polygon mode 2: toon takes the table colour of the red component; highlight adds it to the red as a grey.
    constexpr uint32_t kShaded = kSolid | kBothSides | (2u << 4);
    quad(kShaded, 0x7C10u, -0x0800, -0x0800, 0x0800, 0x0800, 0); // red 16 of 31; blue is not used
    reg(0x040003A0u, 0x03E0u); // TOON_TABLE entry 16: green
    frame(0u, 0u);
    t.Expect(gpu.color(128u, 96u) == 0x03E0u, "toon shading shows the table colour");
    gpu.RenderFrame(1u << 1);
    t.Expect(gpu.color(128u, 96u) == 0x43F0u, "highlight shading adds the table colour to the grey");
    reg(0x040003A0u, 0u);
    gpu.RenderFrame(1u << 1);
    t.Expect(gpu.color(128u, 96u) == 0x4210u, "highlight shading with a black table leaves the grey");

    // 3D as the first target of 2D blending uses its own alpha: a solid pixel ignores BLDALPHA (here 0, 0).
    emugbds::inds::Engine2d engine(video, 0, &gpu);
    std::array<uint32_t, 256> screen{};
    engine.WriteWord(0x00u, 0x00010108u, 0xFFFFFFFFu); // graphics, BG0 on and 3D
    engine.WriteWord(0x50u, 0x00002041u, 0xFFFFFFFFu); // BLDCNT: alpha blending, BG0 over the backdrop
    engine.RenderLine(96u, true, screen.data());
    t.Expect(screen[128] == 0xFF848484u, "a solid 3D pixel is not blended by EVA and EVB");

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

    // Decal blending works on 6-bit values, over 64: (Rt*At + Rv*(63-At)) / 64.
    video.SetBankControl(0u, 0x80u);
    std::fill_n(video.CpuPointer(true, 0x06800000u), 64u, uint8_t{1u << 3}); // A5I3 texels: alpha 1, colour 0
    video.SetBankControl(0u, 0x83u);
    video.SetBankControl(4u, 0x83u); // palette: all black
    port(0x2Au, 6u << 26);
    quad(kSolid | kBothSides | (1u << 4), 8u, -0x1000, -0x1000, 0x1000, 0x1000, 0);
    frame(0u, 1u);
    t.Expect(gpu.color(128u, 96u) == 7u, "a decal texel mixes with the vertex colour in 6 bits");
    port(0x2Au, 0u);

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

void TestIndsGeometryFifoTiming(TestContext& t) {
    emugbds::inds::VideoMemory video;
    emugbds::inds::Gpu3d gpu(video);
    const auto port = [&](uint32_t command, uint32_t value) { gpu.WriteWord(0x04000400u + command * 4u, value, 0xFFFFFFFFu); };
    const auto busy = [&] { return (gpu.ReadWord(0x04000600u) & (1u << 27)) != 0u; };
    port(0x15u, 0u); // MTX_IDENTITY: 19 cycles
    gpu.Advance(18u);
    t.Expect(busy(), "MTX_IDENTITY is still running after 18 cycles");
    gpu.Advance(1u);
    t.Expect(!busy() && !gpu.working(), "MTX_IDENTITY ends after 19 cycles");

    // 1 command runs, 4 wait in the PIPE and 256 in the FIFO; one more finds it full.
    for (int i = 0; i < 1 + 4 + 256; ++i) {
        port(0x15u, 0u);
    }
    t.Expect(!gpu.fifo_overfull() && ((gpu.ReadWord(0x04000600u) >> 16u) & 0x1FFu) == 256u, "the FIFO holds 256 entries");
    t.Expect((gpu.ReadWord(0x04000600u) & (3u << 25)) == 0u, "a full FIFO is neither empty nor less than half full");
    port(0x15u, 0u);
    t.Expect(gpu.fifo_overfull(), "a write to a full FIFO has to wait");
    auto full_state = emugbds::core::StateStream::Writer();
    gpu.SyncState(full_state);
    gpu.Advance(19u);
    t.Expect(!gpu.fifo_overfull(), "it goes through once a command has finished");
    auto restored = emugbds::core::StateStream::Reader(full_state.data());
    gpu.SyncState(restored);
    t.Expect(restored.ok() && gpu.fifo_overfull(), "loading a full geometry FIFO rebuilds its derived CPU stall count");
    gpu.Advance(19u);
    t.Expect(!gpu.fifo_overfull(), "the restored FIFO releases the CPU after consuming a command");
    gpu.Advance(19u * 128u);
    t.Expect((gpu.ReadWord(0x04000600u) & (1u << 25)) == 0u, "exactly 128 entries are not less than half");
    gpu.Advance(19u);
    t.Expect((gpu.ReadWord(0x04000600u) & (1u << 25)) != 0u, "127 entries are less than half");

    // The ARM9 packs 1200 commands of 19 bus cycles each into 300 writes; the last write waits for all but 260 of them.
    const std::vector<uint32_t> arm9 = {
        EncodeLdrLiteralAt(0u, 0x00u, 0x40u), EncodeLdrLiteralAt(1u, 0x04u, 0x44u), EncodeLdrLiteralAt(2u, 0x08u, 0x48u),
        EncodeStrReg(2u, 1u, 0u),                                  // start timer 0 (F/64)
        EncodeLdrLiteralAt(3u, 0x10u, 0x4Cu),                      // r3 = 300
        EncodeLdrLiteralAt(5u, 0x14u, 0x50u),                      // r5 = MTX_IDENTITY four times
        EncodeStrReg(5u, 0u, 0u),                                  // loop
        EncodeSubImmSetFlags(3u, 3u, 1u), (EncodeBranchRelativeWords(-4) & 0x0FFFFFFFu) | 0x10000000u,
        EncodeLdrhImm(4u, 1u, 0u), EncodeBranchRelativeWords(-2), 0u, 0u, 0u, 0u, 0u,
        0x04000400u, 0x04000100u, 0x00810000u, 300u, 0x15151515u};
    const auto dir = MakeTempRoot() / "inds-gxfifo";
    WriteFile(dir / "gx.nds", BuildDualCpuNdsRom(arm9, {EncodeBranchRelativeWords(-2)}));
    emugbds::inds::Core core;
    std::string error;
    if (BootSyntheticDs(t, core, dir / "gx.nds")) {
        t.Expect(core.RunFrame(error), "the geometry FIFO program runs a frame");
        const uint32_t ticks = core.arm9().r[4];
        const uint32_t expected = (1200u - 261u) * 19u / 64u;
        t.Expect(ticks >= expected - 2u && ticks <= expected + 6u, "the ARM9 waits while the geometry FIFO is full");
    }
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

// A direct-colour bitmap shown 1:1 is drawn a line at a time. One 1/256 step per pixel in PC never reaches
// the next line of the bitmap, so it must give the same picture through the general pixel-by-pixel path.
void TestIndsEngine2dDirectBitmap(TestContext& t) {
    emugbds::inds::MemoryBus bus;
    auto& arm9 = bus.arm9();
    auto& engine = bus.engine(0);
    std::array<uint32_t, 256> fast{};
    std::array<uint32_t, 256> general{};
    arm9.Write8(0x04000240u, 0x81u);                  // VRAM A: engine A BG at 6000000h, nothing after 128 KiB
    for (uint32_t i = 0u; i < 0x10000u; ++i) {
        arm9.Write16(0x06000000u + i * 2u, static_cast<uint16_t>((i * 40503u) >> 4u)); // about half have the opaque bit
    }
    arm9.Write16(0x05000000u, 0x03E0u);               // backdrop: green
    arm9.Write32(0x04000000u, 0x00010805u);           // mode 5, BG3 only
    arm9.Write16(0x04000030u, 0x0100u);               // PA = 1.0; PB = PD = 0 keep the reference still
    uint32_t different = 0u;
    uint32_t drawn = 0u;
    for (uint32_t size = 0u; size < 4u; ++size) {
        for (const uint32_t wrap : {0u, 0x2000u}) {
            for (const uint32_t base : {0u, 1u}) {
                arm9.Write16(0x0400000Eu, static_cast<uint16_t>(0x0084u | (base << 8u) | wrap | (size << 14u)));
                for (const int32_t x : {0, 1, 100, 300, 511, 700, -1, -100, -300, -600}) {
                    for (const int32_t y : {0, 15, 16, 127, 128, 200, 300, 511, 600, -1, -200}) {
                        arm9.Write32(0x04000038u, static_cast<uint32_t>(x * 256 + 128));
                        arm9.Write32(0x0400003Cu, static_cast<uint32_t>(y * 256));
                        arm9.Write16(0x04000034u, 0u);
                        engine.RenderLine(1u, true, fast.data());
                        arm9.Write16(0x04000034u, 1u);
                        engine.RenderLine(1u, true, general.data());
                        different += fast != general ? 1u : 0u;
                        drawn += std::count(fast.begin(), fast.end(), 0xFF00FF00u) != 256 ? 1u : 0u;
                    }
                }
            }
        }
    }
    t.Expect(different == 0u, "a 1:1 direct-colour bitmap matches the general path at every edge and wrap");
    t.Expect(drawn > 100u && drawn < 1760u, "the cases cover drawn and empty lines");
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

void TestIndsGpu3dHdScale(TestContext& t) {
    emugbds::inds::MemoryBus bus;
    auto& arm9 = bus.arm9();
    auto& gpu = bus.gpu3d();
    auto& engine = bus.engine(0);
    // Power on 3D + Engine A with BG0 = 3D.
    arm9.Write16(0x04000304u, 0x800Fu);
    arm9.Write32(0x04000000u, 0x00010109u); // graphics display, BG0 enabled + BG0 3D
    arm9.Write16(0x04000060u, 0x0000u);     // DISP3DCNT: untextured vertex color
    arm9.Write32(0x04000350u, 0x00000000u); // CLEAR_COLOR: black, alpha 0
    arm9.Write16(0x04000354u, 0x7FFFu);     // CLEAR_DEPTH
    // Simple full-viewport colored triangle via geometry commands.
    gpu.WriteWord(0x04000400u + 0x10u * 4u, 0u, 0xFFFFFFFFu); // MTX_MODE projection
    gpu.WriteWord(0x04000400u + 0x15u * 4u, 0u, 0xFFFFFFFFu); // MTX_IDENTITY
    gpu.WriteWord(0x04000400u + 0x10u * 4u, 1u, 0xFFFFFFFFu); // MTX_MODE position
    gpu.WriteWord(0x04000400u + 0x15u * 4u, 0u, 0xFFFFFFFFu); // MTX_IDENTITY
    gpu.WriteWord(0x04000400u + 0x60u * 4u, (191u << 24u) | (255u << 16u), 0xFFFFFFFFu); // VIEWPORT 0,0..255,191
    gpu.WriteWord(0x04000400u + 0x29u * 4u, 0x001F00C0u, 0xFFFFFFFFu); // POLYGON_ATTR: alpha 31, front+back
    gpu.WriteWord(0x04000400u + 0x40u * 4u, 0u, 0xFFFFFFFFu);          // BEGIN_VTXS triangles
    gpu.WriteWord(0x04000400u + 0x20u * 4u, 0x001Fu, 0xFFFFFFFFu);     // COLOR red
    gpu.WriteWord(0x04000400u + 0x23u * 4u, 0xF000F000u, 0xFFFFFFFFu); // (-1, -1)
    gpu.WriteWord(0x04000400u + 0x23u * 4u, 0u, 0xFFFFFFFFu);
    gpu.WriteWord(0x04000400u + 0x23u * 4u, 0xF0001000u, 0xFFFFFFFFu); // (+1, -1)
    gpu.WriteWord(0x04000400u + 0x23u * 4u, 0u, 0xFFFFFFFFu);
    gpu.WriteWord(0x04000400u + 0x23u * 4u, 0x10000000u, 0xFFFFFFFFu); // (0, +1)
    gpu.WriteWord(0x04000400u + 0x23u * 4u, 0u, 0xFFFFFFFFu);
    gpu.WriteWord(0x04000400u + 0x50u * 4u, 0u, 0xFFFFFFFFu);          // SWAP_BUFFERS

    gpu.SetVideoOptions(2, true);
    gpu.Advance(1u << 20);
    gpu.StartVBlank();
    gpu.Advance(1u << 20);
    gpu.RenderFrame(arm9.Read16(0x04000060u));
    t.Expect(gpu.scale() == 2u && gpu.texture_filter(), "GPU 3D stores HD scale and texture filter settings");

    std::array<uint32_t, 256u> native_line{};
    std::vector<uint32_t> hd_line(256u * 2u * 2u, 0u);
    engine.RenderLine(96u, true, native_line.data());
    engine.RenderLineHd(96u, true, native_line.data(), hd_line.data(), 2u);
    bool has_red = false;
    for (uint32_t px : hd_line) {
        if ((px & 0xFFu) > 0xD0u && ((px >> 8u) & 0xFFu) < 0x20u && ((px >> 16u) & 0xFFu) < 0x20u) {
            has_red = true;
            break;
        }
    }
    t.Expect(has_red, "2x HD 3D composites the red triangle onto the 512px scanline");
    gpu.SetVideoOptions(1, false, true);
    t.Expect(gpu.widescreen(), "GPU 3D stores 16:9 widescreen mode");
    gpu.SetVideoOptions(1, false, false);
}

void TestIndsGpu3dWidescreen(TestContext& t) {
    emugbds::inds::MemoryBus bus;
    auto& arm9 = bus.arm9();
    auto& gpu = bus.gpu3d();
    arm9.Write16(0x04000304u, 0x800Fu);
    arm9.Write32(0x04000000u, 0x00010109u); // BG0 = 3D
    arm9.Write16(0x04000354u, 0x7FFFu);
    gpu.SetVideoOptions(1, false, true);
    const auto send = [&](uint32_t command, uint32_t value) {
        gpu.WriteWord(0x04000400u + command * 4u, value, 0xFFFFFFFFu);
        gpu.Advance(1u << 12);
    };
    using Matrix = std::array<int32_t, 16>;
    // Draws a red quad from -x to x at depth z; first and last red pixel of line 96.
    const auto span = [&](const Matrix& projection, int32_t x, int32_t z, bool touch_screen) {
        gpu.StartVBlank(touch_screen);
        gpu.Advance(1u << 12);
        send(0x10u, 0u);
        for (const int32_t value : projection) send(0x16u, static_cast<uint32_t>(value));
        send(0x10u, 1u);
        send(0x15u, 0u);
        send(0x60u, (191u << 24u) | (255u << 16u));
        send(0x29u, 0x001F00C0u);
        send(0x40u, 1u);
        send(0x20u, 0x001Fu);
        for (const auto& [sx, sy] : {std::pair{-1, -1}, {1, -1}, {1, 1}, {-1, 1}}) {
            send(0x23u, (static_cast<uint32_t>(sy * 0x1000) << 16u) | (static_cast<uint32_t>(sx * x) & 0xFFFFu));
            send(0x23u, static_cast<uint32_t>(z) & 0xFFFFu);
        }
        send(0x50u, 0u);
        gpu.StartVBlank(touch_screen);
        gpu.Advance(1u << 12);
        gpu.RenderFrame(0u);
        std::array<uint32_t, 256> line{};
        bus.engine(0).RenderLine(96u, true, line.data());
        const auto red = [](uint32_t pixel) { return (pixel & 0xFFu) > 0xD0u && (pixel & 0xFFFF00u) == 0u; };
        const auto first = std::find_if(line.begin(), line.end(), red);
        const auto last = std::find_if(line.rbegin(), line.rend(), red);
        return std::pair{static_cast<int>(first - line.begin()), 255 - static_cast<int>(last - line.rbegin())};
    };
    const auto near_to = [](const std::pair<int, int>& got, int first, int last) {
        return std::abs(got.first - first) <= 1 && std::abs(got.second - last) <= 1;
    };
    const Matrix flat = {0x1000, 0, 0, 0, 0, 0x1000, 0, 0, 0, 0, 0x1000, 0, 0, 0, 0, 0x1000};
    const Matrix perspective = {0x1000, 0, 0, 0, 0, 0x1000, 0, 0, 0, 0, 0, -0x1000, 0, 0, 0, 0}; // w = -z
    Matrix with_camera = perspective; // the camera moved back by half a unit, within the projection matrix
    with_camera[15] = 0x800;
    t.Expect(near_to(span(flat, 0x800, 0, false), 64, 191), "16:9 leaves orthographic polygons alone");
    t.Expect(near_to(span(perspective, 0x800, -0x1000, false), 80, 175), "16:9 widens the view of perspective ones");
    t.Expect(near_to(span(with_camera, 0x800, -0x800, false), 80, 175), "also with the camera in the projection matrix");
    t.Expect(near_to(span(perspective, 0x1030, -0x1000, false), 0, 255), "a flat backdrop still fills the screen");
    t.Expect(near_to(span(perspective, 0x800, -0x1000, true), 64, 191), "3D on the touch screen stays where the game expects the pen");
}

// The 3D engine with an identity camera, one screen pixel (at 1x) to 1/128 across and 1/96 down.
struct Gpu3dScene {
    emugbds::inds::VideoMemory video;
    emugbds::inds::Gpu3d gpu{video};

    Gpu3dScene() { gpu.WriteWord(0x04000354u, 0x7FFFu, 0xFFFFFFFFu); } // CLEAR_DEPTH: far
    void Port(uint32_t command, uint32_t value) { gpu.WriteWord(0x04000400u + command * 4u, value, 0xFFFFFFFFu); }
    // x and y in screen pixels, z in clip space; u and v in texels.
    void Vertex(double x, double y, double z = 0.0, int32_t u = 0, int32_t v = 0) {
        const auto fixed = [](double value) { return static_cast<uint32_t>(std::lround(value * 4096.0)) & 0xFFFFu; };
        Port(0x22u, (static_cast<uint32_t>(u * 16) & 0xFFFFu) | (static_cast<uint32_t>(v * 16) << 16u));
        Port(0x23u, fixed(x / 128.0 - 1.0) | (fixed(1.0 - y / 96.0) << 16u));
        Port(0x23u, fixed(z));
    }
    void Begin(uint32_t primitive, uint32_t color, uint32_t attr = 0x001F00C0u) { // alpha 31, both sides
        Port(0x29u, attr);
        Port(0x40u, primitive);
        Port(0x20u, color);
    }
    void Show(uint16_t disp3dcnt) {
        Port(0x50u, 0u);
        gpu.Advance(1u << 20);
        gpu.StartVBlank();
        gpu.RenderFrame(disp3dcnt);
    }
    uint16_t Color(uint32_t x, uint32_t y) const { return gpu.scale() > 1u ? gpu.hd_color(x, y) : gpu.color(x, y); }
    uint8_t Alpha(uint32_t x, uint32_t y) const { return gpu.scale() > 1u ? gpu.hd_alpha(x, y) : gpu.alpha(x, y); }
};

void TestIndsGpu3dParallelRaster(TestContext& t) {
    constexpr uint16_t kEffects = (1u << 7) | (1u << 5) | (1u << 4) | (1u << 3) | 1u;
    const auto draw = [](Gpu3dScene& scene, uint16_t control) {
        constexpr uint32_t kFoggedSolid = 0x081F80C0u;
        auto& gpu = scene.gpu;
        gpu.WriteWord(0x04000354u, 0x7FFFu, 0xFFFFFFFFu);
        gpu.WriteWord(0x04000330u, 0x03E00000u, 0xFFFFFFFFu); // green edge for ID 8
        gpu.WriteWord(0x04000358u, 0x001F7C00u, 0xFFFFFFFFu); // blue fog
        for (uint32_t offset = 0; offset < 32; offset += 4) {
            gpu.WriteWord(0x04000360u + offset, 0x30303030u, 0xFFFFFFFFu);
        }

        // An 8x8 compressed texture with a transparent index and two interpolated palettes.
        auto& video = scene.video;
        video.SetBankControl(0u, 0x80u);
        std::fill_n(video.CpuPointer(true, 0x06800000u), 16u, uint8_t{0xE4});
        video.SetBankControl(1u, 0x80u);
        auto* selectors = video.CpuPointer(true, 0x06820000u);
        for (uint32_t i = 0; i < 4; ++i) {
            selectors[i * 2] = 0;
            selectors[i * 2 + 1] = i < 2 ? 0x40u : 0xC0u;
        }
        video.SetBankControl(4u, 0x80u);
        auto* palette = video.CpuPointer(true, 0x06880000u);
        palette[0] = 0x1Fu;
        palette[1] = 0;
        palette[2] = 0xE0u;
        palette[3] = 3u;
        video.SetBankControl(0u, 0x83u);
        video.SetBankControl(1u, 0x8Bu);
        video.SetBankControl(4u, 0x83u);

        scene.Port(0x2Au, (5u << 26u) | (1u << 17u) | (1u << 16u));
        scene.Begin(0, 0x7FFFu, kFoggedSolid);
        scene.Vertex(11.25, 4.5, -0.25, 0, 0);
        scene.Vertex(210.0, 174.25, -0.25, 7, 16);
        scene.Vertex(248.0, 28.5, -0.25, 15, 1);
        // Give this triangle perspective so widescreen actually changes its projected x coordinates.
        scene.Port(0x10u, 0u);
        constexpr std::array<uint32_t, 16> projection{
            0x1000, 0, 0, 0, 0, 0x1000, 0, 0, 0, 0, 0x1000, 0x800, 0, 0, 0, 0x1000};
        for (uint32_t value : projection) scene.Port(0x16u, value);
        scene.Begin(0, 0x7FFFu, kFoggedSolid);
        scene.Vertex(60, 70, -0.5, 0, 1);
        scene.Vertex(80, 150, -0.45, 4, 7);
        scene.Vertex(129, 125, -0.3, 7, 4);
        scene.Port(0x15u, 0u);
        scene.Port(0x10u, 1u);
        scene.Port(0x2Au, 0);
        scene.Begin(1, 0x001Fu, 0x041F00C0u);
        scene.Vertex(15, 34, 0.5);
        scene.Vertex(168, 34, 0.5);
        scene.Vertex(168, 135, 0.5);
        scene.Vertex(15, 135, 0.5);
        scene.Begin(1, 0x7C00u, 0x0C1000C0u);
        scene.Vertex(64, 70, -0.5);
        scene.Vertex(221, 70, -0.5);
        scene.Vertex(221, 190, -0.5);
        scene.Vertex(64, 190, -0.5);
        scene.Show(control);
    };
    const auto same_picture = [](const Gpu3dScene& a, const Gpu3dScene& b) {
        const uint32_t scale = a.gpu.scale();
        for (uint32_t y = 0; y < 192u * scale; ++y) {
            for (uint32_t x = 0; x < 256u * scale; ++x) {
                if (a.Color(x, y) != b.Color(x, y) || a.Alpha(x, y) != b.Alpha(x, y)) return false;
            }
        }
        for (uint32_t y = 0; y < 192u; ++y) {
            if (!std::equal(a.gpu.color_row(y), a.gpu.color_row(y) + 256, b.gpu.color_row(y)) ||
                !std::equal(a.gpu.alpha_row(y), a.gpu.alpha_row(y) + 256, b.gpu.alpha_row(y))) return false;
        }
        return true;
    };

    auto serial = std::make_unique<Gpu3dScene>();
    auto parallel = std::make_unique<Gpu3dScene>();
    parallel->gpu.set_threaded(true);
    // Change scale and filter on an existing pool, and revisit 2x after the wider passes.
    for (int scale : {1, 2, 3, 4, 2}) {
        const bool filter = scale == 3;
        serial->gpu.SetVideoOptions(scale, filter, true);
        parallel->gpu.SetVideoOptions(scale, filter, true);
        draw(*serial, kEffects);
        draw(*parallel, kEffects);

        // Saving while the render is in flight must wait for the same native picture.
        auto expected = core::StateStream::Writer();
        auto saved = core::StateStream::Writer();
        serial->gpu.SyncState(expected);
        parallel->gpu.SyncState(saved);
        const std::string suffix = " at " + std::to_string(scale) + "x";
        t.Expect(same_picture(*serial, *parallel), "parallel RGB and alpha match with AA, fog, edges and widescreen" + suffix);
        t.Expect(saved.data() == expected.data(), "parallel and sequential GX states are byte-identical" + suffix);
        t.Expect(serial->Alpha(204u * scale, 184u * scale) == 16u, "the test draws a translucent polygon" + suffix);

        // Reset during an asynchronous render, then load an older picture into the same pool.
        parallel->gpu.RenderFrame(kEffects);
        parallel->gpu.Reset();
        auto reader = core::StateStream::Reader(saved.data());
        parallel->gpu.SyncState(reader);
        t.Expect(reader.ok() && reader.at_end(), "the GX state reloads after a reset" + suffix);
        const uint16_t no_edges = kEffects & ~(1u << 5);
        serial->gpu.RenderFrame(no_edges);
        parallel->gpu.RenderFrame(no_edges);
        parallel->gpu.FinishRender();
        t.Expect(same_picture(*serial, *parallel), "output matches after reset and state load" + suffix);
    }
    // Destruction can happen with work still pending.
    parallel->gpu.RenderFrame(kEffects);
}


void TestIndsGpu3dHdComposition(TestContext& t) {
    auto scene = std::make_unique<Gpu3dScene>();
    auto& video = scene->video;
    auto& gpu = scene->gpu;
    constexpr uint32_t scale = 3;
    gpu.SetVideoOptions(scale, false);
    scene->Begin(1, 0x001Fu, 0x001000C0u);
    scene->Vertex(9, 10);
    scene->Vertex(224, 10);
    scene->Vertex(224, 180);
    scene->Vertex(9, 180);
    scene->Show(1u << 3); // translucent red BG0, clear outside the quad

    video.SetBankControl(0, 0x81u); // engine A BG VRAM
    std::fill_n(video.CpuPointer(true, 0x06000000u), 32, uint8_t{0x11}); // solid tile 0
    video.CpuPointer(true, 0x05000002u)[1] = 0x7Cu; // blue in palette entry 1
    emugbds::inds::Engine2d engine(video, 0, &gpu);
    const auto reg = [&](uint32_t address, uint32_t value) { engine.WriteWord(address, value, 0xFFFFFFFFu); };
    reg(0x00u, 0x00012308u); // 3D BG0, text BG1, window 0
    reg(0x08u, 0x01010000u); // BG1 behind BG0, map at 0x800
    reg(0x10u, 500u);       // BG0 horizontal offset wraps over the left blank
    reg(0x40u, 0x30B0u);    // window 0 x=48..175
    reg(0x44u, 0x00C0u);    // window 0 y=0..191
    reg(0x48u, 0x00020023u); // BG0, BG1 and effects in window, BG1 outside it
    reg(0x54u, 8u);         // brightness coefficient
    reg(0x6Cu, 0x8004u);    // master brightness down
    engine.StartLine(0);
    std::array<uint32_t, 256> native{};
    std::array<uint32_t, 256 * scale * scale> hd{};
    for (uint32_t bldcnt : {0x0000u, 0x0241u, 0x0281u, 0x02C1u}) {
        reg(0x50u, bldcnt | 0x08080000u);
        engine.RenderLine(96u, true, native.data());
        engine.RenderLineHd(96u, true, native.data(), hd.data(), scale);
        bool centers_match = true;
        for (uint32_t x = 0; x < native.size(); ++x) {
            centers_match &= native[x] == hd[(scale / 2) * 256 * scale + x * scale + scale / 2];
        }
        t.Expect(centers_match, "HD composition centers match native with windows, alpha and brightness");
    }
}


void TestIndsGpu3dDiagonalAntialiasing(TestContext& t) {
    constexpr uint16_t kAntialias = 1u << 4;
    Gpu3dScene scene;
    auto& gpu = scene.gpu;
    gpu.WriteWord(0x04000350u, 0x001F0000u, 0xFFFFFFFFu); // CLEAR_COLOR: black, opaque
    for (int scale = 1; scale <= 4; ++scale) {
        gpu.SetVideoOptions(scale, false);
        const std::string at = " at " + std::to_string(scale) + "x";
        const uint32_t s = static_cast<uint32_t>(scale);
        // White below an edge that falls by `drop` lines over 200 columns: from flat to steeper than 45 degrees.
        for (const double drop : {10.0, 50.0, 140.0, 180.0}) {
            const std::string edge = " (an edge falling " + std::to_string(static_cast<int>(drop)) + " lines)" + at;
            const auto draw = [&](uint16_t control) {
                scene.Begin(0u, 0x7FFFu);
                scene.Vertex(20.0, 5.0);
                scene.Vertex(20.0, 5.0 + drop);
                scene.Vertex(220.0, 5.0 + drop);
                scene.Show(control);
            };
            // The white of a column adds up to the height of the triangle there; most columns end in a grey.
            const auto measure = [&] {
                double worst = 0.0;
                uint32_t greys = 0u;
                for (uint32_t x = 30u * s; x < 200u * s; ++x) {
                    double white = 0.0;
                    for (uint32_t y = 0u; y < 192u * s; ++y) {
                        const uint32_t level = scene.Color(x, y) & 31u;
                        white += level / 31.0;
                        greys += level != 0u && level != 31u ? 1u : 0u;
                    }
                    worst = std::max(worst, std::abs(white - drop * (220.0 * s - x - 0.5) / 200.0));
                }
                return std::pair{worst, greys};
            };
            draw(0u);
            const auto [hard_error, hard_greys] = measure();
            t.Expect(hard_greys == 0u && hard_error > 0.35, "without anti-aliasing the edge is hard" + edge);
            draw(kAntialias);
            const auto [error, greys] = measure();
            t.Expect(greys > 100u * s && error < 0.15, "with it the edge is blended by how much it covers" + edge);
            t.Expect(scene.Color(25u * s, (5u + static_cast<uint32_t>(drop) - 2u) * s) == 0x7FFFu, "the inside stays solid" + edge);
        }
        // Three triangles that meet inside a square, tilted away and in either order: no seam shows the black behind.
        for (const bool backwards : {false, true}) {
            struct Corner { double x, y, z; };
            const Corner corners[4] = {{30.0, 20.0, 0.1}, {230.0, 20.0, 0.3}, {230.0, 150.0, 0.6}, {30.0, 150.0, 0.4}};
            const Corner middle{101.3, 41.7, 0.1 + 0.2 * 71.3 / 200.0 + 0.3 * 21.7 / 130.0};
            for (int i = 0; i < 4; ++i) {
                const int from = backwards ? 3 - i : i;
                const Corner& a = corners[from];
                const Corner& b = corners[(from + 1) % 4];
                scene.Begin(0u, 0x7FFFu);
                scene.Vertex(a.x, a.y, a.z);
                scene.Vertex(b.x, b.y, b.z);
                scene.Vertex(middle.x, middle.y, middle.z);
            }
            scene.Show(kAntialias);
            uint32_t seams = 0u;
            for (uint32_t y = 22u * s; y < 148u * s; ++y) {
                for (uint32_t x = 32u * s; x < 228u * s; ++x) {
                    seams += scene.Color(x, y) != 0x7FFFu ? 1u : 0u;
                }
            }
            t.Expect(seams == 0u, "triangles side by side leave no seam" + at + ": " + std::to_string(seams));
        }
    }
    // Over a transparent rear plane the edge becomes translucent, for the 2D picture behind to show through.
    gpu.SetVideoOptions(1, false);
    gpu.WriteWord(0x04000350u, 0u, 0xFFFFFFFFu);
    scene.Begin(0u, 0x7FFFu);
    scene.Vertex(20.0, 5.0);
    scene.Vertex(20.0, 55.0);
    scene.Vertex(220.0, 55.0);
    scene.Show(kAntialias);
    uint32_t translucent = 0u;
    for (uint32_t y = 0u; y < 192u; ++y) {
        translucent += scene.Alpha(100u, y) != 0u && scene.Alpha(100u, y) != 31u ? 1u : 0u;
    }
    t.Expect(translucent != 0u && translucent <= 2u, "a shallow edge over nothing is translucent");
}

void TestIndsGpu3dTextureReplacement(TestContext& t) {
    using emugbds::inds::TextureImage;
    Gpu3dScene scene;
    auto& gpu = scene.gpu;
    auto& video = scene.video;
    // Fills 16-bit words of texture slot 0 (bank A) or the texture palette (bank E).
    const auto fill = [&](uint32_t bank, uint32_t at, const std::vector<uint16_t>& words) {
        video.SetBankControl(bank, 0x80u);
        std::memcpy(video.CpuPointer(true, (bank == 0u ? 0x06800000u : 0x06880000u) + at), words.data(), words.size() * 2u);
        video.SetBankControl(bank, 0x83u);
    };
    const auto square = [&](uint32_t texture, uint32_t palette = 0u, uint32_t attr = 0x001F00C0u) { // 8 texels over 128 pixels
        scene.Port(0x2Au, texture);
        scene.Port(0x2Bu, palette);
        scene.Begin(1u, 0x7FFFu, attr);
        scene.Vertex(64.0, 32.0, 0.0, 0, 0);
        scene.Vertex(192.0, 32.0, 0.0, 8, 0);
        scene.Vertex(192.0, 160.0, 0.0, 8, 8);
        scene.Vertex(64.0, 160.0, 0.0, 0, 8);
        scene.Show(1u); // texture mapping
    };
    constexpr uint32_t kDirect = 7u << 26, kSixteen = 3u << 26, kA5I3 = 6u << 26;
    fill(0u, 0u, std::vector<uint16_t>(64u, 0x83E0u)); // 8x8, green
    square(kDirect);
    t.Expect(scene.Color(100u, 90u) == 0x03E0u, "without a pack the game's texture shows");

    std::vector<uint64_t> asked;
    std::vector<TextureImage> dumped;
    TextureImage picture; // 32x32: red on the left, blue on the right, and a hole in the upper left corner
    picture.width = picture.height = 32u;
    for (uint32_t i = 0u; i < 32u * 32u; ++i) {
        const bool right = i % 32u >= 16u;
        const bool hole = i % 32u < 8u && i / 32u < 8u;
        for (const int value : {right ? 0 : 255, 0, right ? 255 : 0, hole ? 0 : 255}) {
            picture.rgba.push_back(static_cast<uint8_t>(value));
        }
    }
    const auto load = [&](uint64_t hash, TextureImage& out) { asked.push_back(hash); out = picture; return true; };
    const auto dump = [&](uint64_t, const TextureImage& original) { dumped.push_back(original); };
    for (int scale = 1; scale <= 4; ++scale) {
        const uint32_t s = static_cast<uint32_t>(scale);
        gpu.SetVideoOptions(scale, false);
        gpu.SetTextureHooks(load, {});
        square(kDirect);
        t.Expect(scene.Color(100u * s, 90u * s) == 0x001Fu && scene.Color(160u * s, 90u * s) == 0x7C00u, "the replacement is shown instead");
        const uint16_t between = scene.Color(128u * s, 90u * s);
        t.Expect((between & 31u) > 8u && (between & 31u) < 24u && (between >> 10u) > 8u && (between >> 10u) < 24u, "its pixels are smoothed");
        t.Expect(scene.Alpha(70u * s, 40u * s) == 0u && scene.Alpha(120u * s, 40u * s) == 31u, "and its transparent ones are cut out");
        gpu.SetTextureHooks({}, {});
        square(kDirect);
        t.Expect(scene.Color(100u * s, 90u * s) == 0x03E0u && scene.Alpha(70u * s, 40u * s) == 31u, "switched off, the game's own is back");
    }
    gpu.SetVideoOptions(1, false);
    t.Expect(asked.size() == 4u && asked.front() == asked.back(), "a texture is asked for once each time packs are switched on");
    // Packs are named after this: FNV-1a of 07 0800 0800 00 and the texels. A change here breaks every pack.
    t.Expect(asked.front() == 0x5E6C65B4D22AF952u, "the hash of a texture never changes");

    // The dump is what the DS draws, and can be loaded back as it is.
    gpu.SetTextureHooks({}, dump);
    square(kDirect);
    gpu.RenderFrame(0u);
    gpu.RenderFrame(1u);
    t.Expect(dumped.size() == 1u && dumped[0].width == 8u && dumped[0].height == 8u && dumped[0].rgba.size() == 256u &&
        dumped[0].rgba[0] == 0u && dumped[0].rgba[1] == 255u && dumped[0].rgba[2] == 0u && dumped[0].rgba[3] == 255u, "a texture is dumped once");
    t.Expect(scene.Color(100u, 90u) == 0x03E0u, "dumping changes nothing on screen");

    // 16 colours: the same picture elsewhere in VRAM, beside another unused palette entry, is the same texture.
    asked.clear();
    gpu.SetTextureHooks([&](uint64_t hash, TextureImage&) { asked.push_back(hash); return false; }, {});
    fill(0u, 0x100u, std::vector<uint16_t>(16u, 0x2121u));
    fill(4u, 0u, {0u, 0x001Fu, 0x03E0u, 0x1111u});
    square(kSixteen | 0x20u);
    fill(0u, 0x200u, std::vector<uint16_t>(16u, 0x2121u));
    fill(4u, 0x40u, {0u, 0x001Fu, 0x03E0u, 0x2222u});
    square(kSixteen | 0x40u, 4u);
    t.Expect(asked.size() == 1u && scene.Color(70u, 40u) == 0x001Fu, "where a texture lies does not matter");
    fill(4u, 0x44u, {0x7C00u});
    square(kSixteen | 0x40u, 4u);
    t.Expect(asked.size() == 2u, "a colour it uses does");

    // Only formats with translucent texels keep a replacement's half-transparency.
    fill(0u, 0x300u, std::vector<uint16_t>(32u, uint16_t{0xF8F8u})); // A5I3: alpha 31, colour 0
    picture.width = picture.height = 1u;
    picture.rgba = {255u, 0u, 0u, 132u};
    gpu.SetTextureHooks(load, {});
    asked.clear();
    square(kA5I3 | 0x60u | (1u << 29)); // colour 0 cannot be transparent here, so the flag does not count
    square(kA5I3 | 0x60u);
    t.Expect(asked.size() == 1u, "a flag without meaning does not make another texture");
    t.Expect(scene.Alpha(100u, 90u) == 16u, "a translucent format keeps the replacement's alpha");
    square(kDirect);
    t.Expect(scene.Alpha(100u, 90u) == 31u, "an opaque one does not");

    // A file that turns out to be broken leaves the game's texture alone.
    picture.rgba.pop_back();
    gpu.SetTextureHooks(load, {});
    square(kDirect);
    t.Expect(scene.Color(100u, 90u) == 0x03E0u, "a picture of the wrong size is not used");
    gpu.SetTextureHooks([](uint64_t, TextureImage&) -> bool { throw std::runtime_error("no"); }, {});
    square(kDirect);
    t.Expect(scene.Color(100u, 90u) == 0x03E0u, "nor one that could not be read");
}

} // namespace

std::vector<NamedTest> DsVideoTests() {
    return {
        {"inds_vram_banking", &TestIndsVramBanking},
        {"inds_window_lines", &TestIndsWindowLines},
        {"inds_display_capture", &TestIndsDisplayCapture},
        {"inds_gpu3d", &TestIndsGpu3d},
        {"inds_gpu3d_hd_scale", &TestIndsGpu3dHdScale},
        {"inds_gpu3d_parallel_raster", &TestIndsGpu3dParallelRaster},
        {"inds_gpu3d_hd_composition", &TestIndsGpu3dHdComposition},
        {"inds_gpu3d_widescreen", &TestIndsGpu3dWidescreen},
        {"inds_gpu3d_effects", &TestIndsGpu3dEffects},
        {"inds_gpu3d_diagonal_antialiasing", &TestIndsGpu3dDiagonalAntialiasing},
        {"inds_gpu3d_texture_replacement", &TestIndsGpu3dTextureReplacement},
        {"inds_gpu3d_memory", &TestIndsGpu3dMemory},
        {"inds_engine2d_mosaic", &TestIndsEngine2dMosaic},
        {"inds_engine2d_direct_bitmap", &TestIndsEngine2dDirectBitmap},
        {"inds_main_memory_display", &TestIndsMainMemoryDisplay},
        {"inds_geometry_fifo_timing", &TestIndsGeometryFifoTiming},
        {"inds_engine2d_rendering", &TestIndsEngine2dRendering},
    };
}

} // namespace emugbds::tests
