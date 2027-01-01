#include "TestSupport.h"

namespace emugbds::tests {
namespace {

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
    t.Expect(core.RunFrame(error) && core.RunFrame(error), "ingba mode3 core runs frame"); // the first begins with the two lines a new background waits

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
    t.Expect(core.RunFrame(error) && core.RunFrame(error), "ingba mode4 core runs frames");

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
    t.Expect(core.RunFrame(error) && core.RunFrame(error), "ingba OBJ core runs frames");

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
    t.Expect(core.RunFrame(error) && core.RunFrame(error), "ingba mode2 core runs frames"); // the first still sees the setup

    const uint32_t* pixels = core.video_pixels();
    t.Expect(pixels != nullptr, "ingba mode2 core exposes video pixels");
    if (pixels != nullptr) {
        t.Expect(pixels[0] == 0xFF0000FFu, "ingba mode2 affine BG2 renders a tile pixel");
        t.Expect(pixels[3] == 0xFF0000FFu, "ingba mode2 affine BG2 advances through tile pixels");
        t.Expect(pixels[4] == 0xFF000000u, "ingba mode2 affine BG2 transparent tile pixels preserve backdrop");
    }
}

// A GBA program that repeats a list of halfword stores forever, each at its scanline:
// `line` < 228 waits for that VCOUNT first, kNow stores at once.
constexpr uint32_t kNow = 0xFFFFu;
constexpr uint32_t kHalt = 0xFFFEu;  // no store: SWI 02h
constexpr uint32_t kNops = 0xFFFDu;  // no store: `value` instructions of 4 cycles
struct TimedStore {
    uint32_t line;
    uint32_t address;
    uint16_t value;
};

std::vector<uint8_t> BuildTimedStoreRom(const std::vector<TimedStore>& setup, const std::vector<TimedStore>& per_frame) {
    constexpr uint32_t kLiterals = 0x4000u;
    std::vector<uint8_t> rom = BuildSyntheticGbaRom();
    uint32_t pc = 0xC0u;
    uint32_t literal = kLiterals;
    const auto emit = [&](uint32_t word) {
        WriteWordLe(rom, pc, word);
        pc += 4u;
    };
    const auto load = [&](uint32_t rd, uint32_t value) { // the pool sits within 4 KiB of its user
        if (literal < pc + 8u || literal - (pc + 8u) > 0xFFFu) {
            literal = pc + 0x800u;
        }
        WriteWordLe(rom, literal, value);
        emit(EncodeLdrLiteralAt(rd, pc, literal));
        literal += 4u;
    };
    const auto store = [&](const TimedStore& s) {
        if (s.line == kHalt || s.line == kNops) {
            for (uint32_t i = 0u; i < (s.line == kHalt ? 1u : s.value); ++i) {
                emit(s.line == kHalt ? EncodeSwi(0x02u) : 0xE1A00000u); // MOV r0, r0
            }
            return;
        }
        if (s.line != kNow) {
            load(4u, 0x04000006u);
            emit(EncodeLdrhImm(2u, 4u, 0u));
            emit(EncodeSubImmSetFlags(3u, 2u, s.line));
            emit((EncodeBranchRelativeWords(-4) & 0x0FFFFFFFu) | 0x10000000u); // BNE
        }
        load(1u, s.address);
        load(0u, s.value);
        emit(EncodeStrhImm(0u, 1u, 0u));
    };
    WriteWordLe(rom, 0u, EncodeBranchRelativeWords(static_cast<int32_t>(0xC0u / 4u) - 2));
    for (const TimedStore& s : setup) {
        store(s);
    }
    const uint32_t loop = pc;
    for (const TimedStore& s : per_frame) {
        store(s);
    }
    emit(EncodeBranchRelativeWords((static_cast<int32_t>(loop) - static_cast<int32_t>(pc) - 8) / 4));
    return rom;
}

// The third frame of such a program (setup is long done by then).
std::vector<uint32_t> RenderTimedStores(
    TestContext& t, const char* name, const std::vector<TimedStore>& setup, const std::vector<TimedStore>& per_frame) {
    const auto path = MakeTempRoot() / "ingba-timed-stores" / (std::string(name) + ".gba");
    WriteFile(path, BuildTimedStoreRom(setup, per_frame));
    emugbds::ingba::Core core;
    std::string error;
    t.Expect(core.Initialize(error) && core.LoadRom(path, error), std::string(name) + ": the ROM loads");
    for (int frame = 0; frame < 3; ++frame) {
        t.Expect(core.RunFrame(error), std::string(name) + ": the frame runs");
    }
    return {core.video_pixels(), core.video_pixels() + 240u * 160u};
}

constexpr uint32_t kRed = 0xFF0000FFu;
constexpr uint32_t kGreen = 0xFF00FF00u;
constexpr uint32_t kBlue = 0xFFFF0000u;
constexpr uint32_t kWhite = 0xFFFFFFFFu;
constexpr uint32_t kBlack = 0xFF000000u;

// BG0 full of solid colour 1 (tile 0, map at 800h), backdrop colour 0.
std::vector<TimedStore> SolidBg0(uint16_t dispcnt, uint16_t backdrop, uint16_t color) {
    std::vector<TimedStore> stores = {
        {kNow, 0x04000008u, 0x0100u}, {kNow, 0x05000000u, backdrop}, {kNow, 0x05000002u, color}};
    for (uint32_t i = 0u; i < 16u; ++i) {
        stores.push_back({kNow, 0x06000000u + i * 2u, 0x1111u});
    }
    stores.push_back({kNow, 0x04000000u, dispcnt});
    return stores;
}

void TestIngbaRegistersChangePerScanline(TestContext& t) {
    const auto at = [](const std::vector<uint32_t>& pixels, uint32_t x, uint32_t y) { return pixels[y * 240u + x]; };
    // A write while line 80 is drawn shows from line 80 or 81 on; only lines around it are checked.
    {
        const auto p = RenderTimedStores(t, "palette", {{kNow, 0x04000000u, 0u}},
            {{0u, 0x05000000u, 0x001Fu}, {80u, 0x05000000u, 0x03E0u}, {200u, 0x05000000u, 0x7C00u}});
        t.Expect(at(p, 5u, 78u) == kRed && at(p, 5u, 82u) == kGreen, "ingba palette writes show from their scanline on");
        t.Expect(at(p, 5u, 159u) == kGreen, "ingba palette writes in V-Blank leave the finished frame alone");
    }
    {
        const auto p = RenderTimedStores(t, "green-swap", {{kNow, 0x04000000u, 0x0403u}, {kNow, 0x04000020u, 0x0100u}, {kNow, 0x04000026u, 0x0100u},
            {kNow, 0x06000000u + 480u * 40u, 0x001Fu}, {kNow, 0x06000002u + 480u * 40u, 0x03E0u},
            {kNow, 0x06000000u + 480u * 90u, 0x001Fu}, {kNow, 0x06000002u + 480u * 90u, 0x03E0u}}, {{80u, 0x04000002u, 1u}, {200u, 0x04000002u, 0u}});
        t.Expect(at(p, 0u, 40u) == kRed && at(p, 1u, 40u) == kGreen, "ingba green stays where it is");
        t.Expect(at(p, 0u, 90u) == (kRed | kGreen) && at(p, 1u, 90u) == kBlack, "ingba green swap exchanges the green of two dots");
    }
    {
        // 6-dot mosaic over two 8x8 objects of colour stripes 1-4 at x=0 and 8. The second takes over at once if it is of higher priority.
        for (const uint32_t priority : {0u, 1u}) {
            std::vector<TimedStore> setup = {{kNow, 0x04000000u, 0x1040u}, {kNow, 0x0400004Cu, 0x0500u}, {kNow, 0x05000202u, 0x001Fu},
                {kNow, 0x05000204u, 0x03E0u}, {kNow, 0x05000206u, 0x7FFFu}, {kNow, 0x05000208u, 0x7C00u}, {kNow, 0x06010000u, 0x4321u},
                {kNow, 0x06010002u, 0x4321u}};
            for (uint32_t i = 0u; i < 128u; ++i) { // attribute 0 of the rest: off
                setup.push_back({kNow, 0x07000000u + i * 8u, static_cast<uint16_t>(i < 2u ? 0x1050u : 0x0200u)});
            }
            setup.insert(setup.end(), {{kNow, 0x07000002u, 0u}, {kNow, 0x07000004u, 0x0400u}, {kNow, 0x0700000Au, 8u}, {kNow, 0x0700000Cu, static_cast<uint16_t>(priority << 10u)}});
            const auto p = RenderTimedStores(t, "sprite-mosaic", setup, {{200u, 0x04000002u, 0u}});
            t.Expect(at(p, 5u, 80u) == kRed && at(p, 6u, 80u) == kWhite && at(p, 7u, 80u) == kWhite, "ingba object mosaic starts at multiples of its size");
            t.Expect(at(p, 8u, 80u) == (priority == 0u ? kRed : kWhite) && at(p, 11u, 80u) == at(p, 8u, 80u),
                "ingba object mosaic goes on into the next object unless that has a higher priority");
            t.Expect(at(p, 12u, 80u) == kRed, "ingba and starts again at the next multiple");
        }
    }
    for (const uint32_t blank : {0u, 0x0080u}) { // off or forced blank until line 80: shown from the third line start on
        const auto p = RenderTimedStores(t, "enable-latch", SolidBg0(0x0100u, 0x001Fu, 0x03E0u),
            {{40u, 0x04000000u, static_cast<uint16_t>(blank != 0u ? 0x0180u : 0u)}, {80u, 0x04000000u, 0x0100u}});
        t.Expect(at(p, 5u, 82u) == (blank != 0u ? kWhite : kRed) && at(p, 5u, 83u) == kGreen,
            "ingba a background and the end of forced blank wait for two lines");
        t.Expect(at(p, 5u, 38u) == kGreen && at(p, 5u, 41u) != kGreen, "ingba turning it off does not wait");
    }
    {
        auto setup = SolidBg0(0x2100u, 0x001Fu, 0x03E0u); // BG0 + window 0
        setup.push_back({kNow, 0x04000044u, 0x00A0u});
        setup.push_back({kNow, 0x04000048u, 0x0001u});
        setup.push_back({kNow, 0x0400004Au, 0x0000u});
        const auto p = RenderTimedStores(t, "window", setup, {{0u, 0x04000040u, 0x0A14u}, {80u, 0x04000040u, 0x6478u}});
        t.Expect(at(p, 12u, 70u) == kGreen && at(p, 105u, 70u) == kRed, "ingba window 0 covers its first range at the top");
        t.Expect(at(p, 12u, 90u) == kRed && at(p, 105u, 90u) == kGreen, "ingba window 0 moves for the lines after the write");
        const auto q = RenderTimedStores(t, "window-control", setup,
            {{0u, 0x04000048u, 0x0001u}, {2u, 0x04000040u, 0x00F0u}, {80u, 0x04000048u, 0x0000u}});
        t.Expect(at(q, 50u, 70u) == kGreen && at(q, 50u, 90u) == kRed, "ingba WININ changes per scanline");
    }
    {
        const auto p = RenderTimedStores(t, "mode", SolidBg0(0x0100u, 0x001Fu, 0x03E0u),
            {{0u, 0x04000000u, 0x0100u}, {40u, 0x04000000u, 0x0000u}, {80u, 0x04000000u, 0x0080u}, {120u, 0x04000000u, 0x0002u}});
        t.Expect(at(p, 5u, 30u) == kGreen, "ingba BG0 shows while DISPCNT enables it");
        t.Expect(at(p, 5u, 60u) == kRed, "ingba BG0 disappears for the lines that disable it");
        t.Expect(at(p, 5u, 100u) == kWhite, "ingba forced blank whitens only its own lines");
        t.Expect(at(p, 5u, 140u) == kRed, "ingba mode 2 lines follow the forced blank lines");
    }
    {
        const std::vector<TimedStore> setup = {{kNow, 0x04000000u, 0x1040u}, {kNow, 0x05000000u, 0u},
            {kNow, 0x05000202u, 0x001Fu}, {kNow, 0x06010000u, 0x1111u}, {kNow, 0x06010002u, 0x1111u},
            {kNow, 0x07000002u, 0u}, {kNow, 0x07000004u, 0u}};
        const auto p = RenderTimedStores(t, "object", setup, {{0u, 0x07000000u, 20u}, {80u, 0x07000000u, 100u}});
        t.Expect(at(p, 3u, 20u) == kRed && at(p, 3u, 100u) == kRed, "ingba one object is reused lower down the same frame");
    }
    {
        // Mode 4 shows page 0 on top and page 1 below.
        std::vector<TimedStore> setup = {{kNow, 0x05000002u, 0x001Fu}, {kNow, 0x05000004u, 0x03E0u}};
        setup.push_back({kNow, 0x06000000u + 240u * 60u, 0x0101u});
        setup.push_back({kNow, 0x0600A000u + 240u * 100u, 0x0202u});
        const auto p = RenderTimedStores(t, "page", setup, {{0u, 0x04000000u, 0x0404u}, {80u, 0x04000000u, 0x0414u}});
        t.Expect(at(p, 0u, 60u) == kRed && at(p, 0u, 100u) == kGreen, "ingba mode 4 page flips take effect mid-frame");
    }
}

void TestIngbaAffineAndMosaic(TestContext& t) {
    const auto at = [](const std::vector<uint32_t>& pixels, uint32_t x, uint32_t y) { return pixels[y * 240u + x]; };
    // Mode 3 with red at source line 10 and green at source line 0.
    const std::vector<TimedStore> bitmap = {{kNow, 0x04000000u, 0x0403u}, {kNow, 0x0400000Cu, 0u},
        {kNow, 0x04000020u, 0x0100u}, {kNow, 0x04000022u, 0u}, {kNow, 0x04000024u, 0u}, {kNow, 0x04000026u, 0x0100u},
        {kNow, 0x06000000u, 0x03E0u}, {kNow, 0x06000000u + 480u * 10u, 0x001Fu}};
    {
        const auto p = RenderTimedStores(t, "affine-origin", bitmap, {{200u, 0x0400002Cu, 0x0000u}});
        t.Expect(at(p, 0u, 0u) == kGreen && at(p, 0u, 10u) == kRed, "ingba mode 3 lines follow the unscaled bitmap");
        // A mid-frame reference write sets the origin of the next line (nba-emu's hw-test ppu/bgx), and PD moves on from there.
        const auto q = RenderTimedStores(t, "affine-restart", bitmap, {{80u, 0x0400002Cu, 0x0000u}, {200u, 0x0400002Cu, 0x0000u}});
        t.Expect(at(q, 0u, 10u) == kRed && at(q, 0u, 91u) == kRed && at(q, 0u, 90u) == kBlack, "ingba writing BG2Y mid-frame restarts the bitmap there");
    }
    {
        auto setup = bitmap;
        setup.push_back({kNow, 0x04000026u, 0x0080u}); // half speed: each source line twice
        const auto p = RenderTimedStores(t, "affine-scale", setup, {{200u, 0x0400002Cu, 0x0000u}});
        t.Expect(at(p, 0u, 1u) == kGreen && at(p, 0u, 20u) == kRed && at(p, 0u, 21u) == kRed, "ingba bitmap modes obey PD");
    }
    {
        auto setup = bitmap;
        setup.push_back({kNow, 0x0400000Cu, 0x0040u});
        setup.push_back({kNow, 0x0400004Cu, 0x0033u}); // 4x4 BG mosaic
        const auto p = RenderTimedStores(t, "mosaic", setup, {{200u, 0x0400002Cu, 0x0000u}});
        t.Expect(at(p, 3u, 3u) == kGreen && at(p, 4u, 0u) == kBlack && at(p, 0u, 4u) == kBlack,
            "ingba BG mosaic repeats the block's top-left pixel");
        t.Expect(at(p, 0u, 10u) == kBlack, "ingba BG mosaic hides lines inside a block");
    }
}

// Registers written while a line is drawn count from that pixel on (GBATEK "LCD I/O": 960 cycles of drawing
// end where the H-Blank flag rises, 4 cycles per pixel).
void TestIngbaRegistersChangeWithinScanline(TestContext& t) {
    // In line 80, `first` nops after its start: stores a, then b `gap` nops later; line 200 restores.
    // The BIOS takes 28 cycles to come back from Halt, as long as 7 of them.
    const auto render = [&](const char* name, std::vector<TimedStore> setup, uint32_t address, uint16_t a, uint16_t b, uint16_t restore,
                            uint16_t first, uint16_t gap) {
        setup.push_back({kNow, 0x04000204u, 0x0317u}); // no cartridge prefetch: 4 cycles for each opcode in a row
        setup.push_back({kNow, 0x04000200u, 0x0004u}); // IE: VCOUNT match in line 80; IME stays off, so it only ends HALT
        setup.push_back({kNow, 0x04000004u, 0x5020u});
        return RenderTimedStores(t, name, setup, {{200u, address, restore}, {kNow, 0x04000202u, 0xFFFFu}, {kHalt, 0u, 0u},
            {kNops, 0u, static_cast<uint16_t>(first - 7u)}, {kNow, address, a}, {kNops, 0u, gap}, {kNow, address, b}});
    };
    const auto row = [](const std::vector<uint32_t>& pixels, uint32_t y, uint32_t color) { // first pixel and count of a colour
        const auto begin = pixels.begin() + y * 240u;
        return std::make_pair(static_cast<uint32_t>(std::find(begin, begin + 240, color) - begin),
            static_cast<uint32_t>(std::count(begin, begin + 240, color)));
    };
    {
        const auto bg0 = SolidBg0(0x0100u, 0x001Fu, 0x03E0u); // green over a red backdrop
        const auto p = render("line-dispcnt", bg0, 0x04000000u, 0u, 0x0100u, 0x0100u, 30u, 20u);
        const auto [start, width] = row(p, 80u, kRed);
        t.Expect(start >= 25u && start <= 30u, "ingba a DISPCNT write shows at the pixel being drawn");
        t.Expect(start + width < 60u && row(p, 80u, kGreen).second == 240u - width, "ingba the line goes on with the second write");
        t.Expect(row(p, 79u, kRed).second == 0u && row(p, 81u, kRed).second == 0u, "ingba the lines around it are whole");
        const auto wider = row(render("line-dispcnt-wide", bg0, 0x04000000u, 0u, 0x0100u, 0x0100u, 30u, 60u), 80u, kRed);
        t.Expect(wider.first == start && wider.second == width + 40u, "ingba 4 cycles are one pixel");
        const auto later = row(render("line-dispcnt-late", bg0, 0x04000000u, 0u, 0x0100u, 0x0100u, 50u, 20u), 80u, kRed);
        t.Expect(later.first == start + 20u && later.second == width, "ingba a later write starts further right");
        const auto blank = render("line-hblank", bg0, 0x04000000u, 0u, 0x0100u, 0x0100u, 250u, 80u);
        t.Expect(row(blank, 80u, kRed).second == 0u && row(blank, 81u, kRed).first == 0u, "ingba an H-Blank write waits for the next line");
    }
    {
        auto setup = SolidBg0(0x0100u, 0u, 0x03E0u);
        setup.push_back({kNow, 0x04000050u, 0x0081u}); // BG0 brightens
        const auto p = render("line-brightness", setup, 0x04000054u, 16u, 0u, 0u, 30u, 20u);
        t.Expect(row(p, 80u, kWhite).first >= 25u && row(p, 80u, kWhite).second > 20u && row(p, 80u, kGreen).second > 150u,
            "ingba BLDY changes within a line");
    }
    {
        // Mode 3, one red pixel at x=100 of lines 80 and 81; BG2X moves the picture left by 10.
        const std::vector<TimedStore> setup = {{kNow, 0x04000000u, 0x0403u}, {kNow, 0x04000020u, 0x0100u}, {kNow, 0x04000026u, 0x0100u},
            {kNow, 0x06000000u + 480u * 80u + 200u, 0x001Fu}, {kNow, 0x06000000u + 480u * 81u + 200u, 0x001Fu}};
        const auto p = render("line-affine", setup, 0x04000028u, 0x0A00u, 0x0A00u, 0u, 30u, 1u);
        t.Expect(row(p, 80u, kRed) == std::make_pair(100u, 1u), "ingba BG2X written within a line leaves that line alone");
        t.Expect(row(p, 81u, kRed) == std::make_pair(90u, 1u), "ingba and sets the next line's origin");
        const auto q = render("line-affine-scale", setup, 0x04000020u, 0u, 0x0100u, 0x0100u, 30u, 10u);
        const uint32_t moved = row(q, 80u, kRed).first; // PA=0 stands still for as long as it lasts
        t.Expect(moved > 110u && moved < 125u && row(q, 80u, kRed).second == 1u, "ingba BG2PA counts from the pixel it was written at");
        t.Expect(row(q, 81u, kRed) == std::make_pair(100u, 1u), "ingba and leaves the next line's origin alone");
    }
}

// Pictures nobody will see are not drawn, and afterwards the console is exactly where it would have been.
void TestIngbaUnseen(TestContext& t) {
    const auto path = MakeTempRoot() / "ingba-timed-stores" / "unseen.gba";
    WriteFile(path, BuildTimedStoreRom({{kNow, 0x04000000u, 0x1403u}, {kNow, 0x04000020u, 0x0100u}, {kNow, 0x04000026u, 0x0080u}, {kNow, 0x06000000u, 0x03E0u},
        {kNow, 0x04000028u, 0x0010u}}, {{60u, 0x04000020u, 0x0100u}, {kNow, 0x04000020u, 0x0080u}, {kNow, 0x04000028u, 0x0020u}, {0u, 0x05000000u, 0x001Fu}, {40u, 0x0400002Cu, 0x0100u}, {80u, 0x05000000u, 0x7C00u}, {90u, 0x07000000u, 20u}}));
    std::array<emugbds::ingba::Core, 2> cores;
    std::array<std::vector<uint8_t>, 2> states;
    std::string error;
    for (auto& core : cores) {
        t.Expect(core.Initialize(error) && core.LoadRom(path, error) && core.RunFrame(error) && core.RunFrame(error), "ingba unseen: the ROM runs");
    }
    const std::vector<uint32_t> shown(cores[1].video_pixels(), cores[1].video_pixels() + 240u * 160u);
    cores[1].set_unseen(true);
    for (int frame = 0; frame < 5; ++frame) {
        t.Expect(cores[0].RunFrame(error) && cores[1].RunFrame(error), "ingba unseen: the frame runs");
    }
    t.Expect(std::equal(shown.begin(), shown.end(), cores[1].video_pixels()), "ingba an unseen frame leaves the last picture");
    cores[1].set_unseen(false);
    for (size_t i = 0u; i < 2u; ++i) {
        t.Expect(cores[i].RunFrame(error) && cores[i].SaveState(states[i], error), "ingba unseen: the next frame is shown");
    }
    t.Expect(!states[0].empty() && states[0] == states[1], "ingba after unseen frames the picture and the whole state are the same");
}

void TestIngbaObjectEffects(TestContext& t) {
    const auto at = [](const std::vector<uint32_t>& pixels, uint32_t x, uint32_t y) { return pixels[y * 240u + x]; };
    // One 8x8 blue object at 0,0 over a green BG0.
    auto base = SolidBg0(0x1140u, 0x001Fu, 0x03E0u);
    for (const TimedStore& s : std::vector<TimedStore>{{kNow, 0x05000202u, 0x7C00u}, {kNow, 0x07000002u, 0u}, {kNow, 0x07000004u, 0u}}) {
        base.push_back(s);
    }
    for (uint32_t i = 0u; i < 16u; ++i) {
        base.push_back({kNow, 0x06010000u + i * 2u, 0x1111u});
    }
    {
        // GBATEK: semi-transparent objects blend whatever BLDCNT's effect bits say.
        const auto p = RenderTimedStores(t, "semi-transparent", base,
            {{kNow, 0x07000000u, 0x0400u}, {kNow, 0x04000050u, 0x0100u}, {kNow, 0x04000052u, 0x0808u}});
        t.Expect(at(p, 0u, 0u) == 0xFF7B7B00u, "ingba a semi-transparent object blends with BLDCNT effect 0");
        t.Expect(at(p, 20u, 0u) == kGreen, "ingba nothing else blends with BLDCNT effect 0");
    }
    {
        // BG0 in front of the object, with the object as second target (all other objects sit at 0,0).
        const auto p = RenderTimedStores(t, "object-below", base,
            {{kNow, 0x07000004u, 0x0400u}, {kNow, 0x07000002u, 100u}, {kNow, 0x07000000u, 0u}, {kNow, 0x04000050u, 0x1041u}, {kNow, 0x04000052u, 0x0808u}});
        t.Expect(at(p, 100u, 0u) == 0xFF7B7B00u, "ingba a background blends with the object below it");
        t.Expect(at(p, 20u, 0u) == kGreen, "ingba a background does not blend with an unselected backdrop");
    }
    {
        // The object window shows BG0 only inside the object.
        auto setup = base;
        setup.push_back({kNow, 0x04000000u, 0x9140u});
        const auto p = RenderTimedStores(t, "object-window", setup,
            {{kNow, 0x07000000u, 0x0800u}, {kNow, 0x0400004Au, 0x0100u}});
        t.Expect(at(p, 3u, 3u) == kGreen, "ingba BG0 shows inside the object window");
        t.Expect(at(p, 20u, 3u) == kRed, "ingba BG0 is hidden outside the object window");
    }
}

void TestIngbaOpenBus(TestContext& t) {
    std::vector<uint8_t> rom = BuildSyntheticGbaRom();
    uint32_t pc = 0u;
    uint32_t literal = 0x100u;
    const auto read = [&](uint32_t rd, uint32_t address, uint32_t load) {
        WriteWordLe(rom, literal, address);
        WriteWordLe(rom, pc, EncodeLdrLiteralAt(12u, pc, literal));
        WriteWordLe(rom, pc + 4u, load | (12u << 16u) | (rd << 12u));
        pc += 8u;
        literal += 4u;
    };
    constexpr uint32_t kLdr = 0xE5900000u;
    constexpr uint32_t kLdrh = 0xE1D000B0u;
    read(0u, 0x00004000u, kLdr);  // unused memory
    read(1u, 0x10000000u, kLdr);
    read(2u, 0x040000E0u, kLdr);  // unused I/O
    read(3u, 0x040000B0u, kLdr);  // DMA0SAD, write-only
    read(4u, 0x04000010u, kLdrh); // BG0HOFS, write-only
    read(5u, 0x040000B8u, kLdr);  // DMA0CNT: the write-only count reads zero beside its control half
    read(6u, 0x0400004Cu, kLdr);  // MOSAIC, write-only (mGBA's test suite has it from a console)
    read(7u, 0x04000400u, kLdr);  // past the I/O registers
    WriteWordLe(rom, pc, 0xE1A00000u);
    WriteWordLe(rom, pc + 4u, EncodeBranchRelativeWords(-2));
    const auto word = [&](uint32_t address) {
        uint32_t value;
        std::memcpy(&value, rom.data() + address, sizeof(value));
        return value;
    };
    const auto core = RunGbaProgram(t, "open-bus-arm", rom);
    const auto& r = core->cpu().r;
    // ARM code: the opcode at $+8 of the load at 4 + 8n.
    t.Expect(r[0] == word(0x04u + 8u), "ingba unused memory reads the prefetched opcode");
    t.Expect(r[1] == word(0x0Cu + 8u), "ingba memory past 10000000h reads the prefetched opcode");
    t.Expect(r[2] == word(0x14u + 8u), "ingba unused I/O reads the prefetched opcode");
    t.Expect(r[3] == word(0x1Cu + 8u), "ingba write-only I/O words read the prefetched opcode");
    t.Expect(r[4] == (word(0x24u + 8u) & 0xFFFFu), "ingba write-only halfwords read half the prefetched opcode");
    t.Expect(r[5] == 0u, "ingba a write-only half beside a readable one reads zero");
    t.Expect(r[6] == word(0x34u + 8u), "ingba MOSAIC reads the prefetched opcode");
    t.Expect(r[7] == word(0x3Cu + 8u), "ingba I/O past 4000400h reads the prefetched opcode");

    // Thumb: ROM repeats [$+4]; IWRAM pairs [$+4] with [$+2] by alignment.
    std::vector<uint8_t> thumb = BuildSyntheticGbaRom();
    const std::vector<uint16_t> body = {
        static_cast<uint16_t>(0x6800u | (4u << 3u) | 0u),  // 0: LDR r0, [r4] (aligned)
        static_cast<uint16_t>(0x6800u | (4u << 3u) | 1u),  // 2: LDR r1, [r4]
        EncodeThumbMovImm(2u, 0x11u), EncodeThumbMovImm(3u, 0x22u), EncodeThumbBRelative(-2), 0x46C0u};
    for (std::size_t i = 0u; i < body.size(); ++i) {
        WriteLe16(thumb, 0x80u + i * 2u, body[i]);
    }
    WriteWordLe(thumb, 0x00u, EncodeLdrLiteralAt(4u, 0x00u, 0x60u));
    WriteWordLe(thumb, 0x04u, EncodeLdrLiteralAt(5u, 0x04u, 0x64u));
    WriteWordLe(thumb, 0x08u, EncodeArmBx(5u));
    WriteWordLe(thumb, 0x60u, 0x00004000u);
    WriteWordLe(thumb, 0x64u, 0x08000081u);
    const auto from_rom = RunGbaProgram(t, "open-bus-thumb-rom", thumb);
    t.Expect(from_rom->cpu().r[0] == body[2] * 0x10001u && from_rom->cpu().r[1] == body[3] * 0x10001u,
        "ingba Thumb code in ROM reads its prefetched halfword twice");

    // Copy the same code to 3000000h and run it there.
    WriteWordLe(thumb, 0x00u, EncodeLdrLiteralAt(4u, 0x00u, 0x60u));
    WriteWordLe(thumb, 0x04u, EncodeLdrLiteralAt(6u, 0x04u, 0x68u));
    WriteWordLe(thumb, 0x08u, EncodeLdrLiteralAt(7u, 0x08u, 0x6Cu));
    WriteWordLe(thumb, 0x0Cu, EncodeLdmiaNoWriteback(6u, 0x0007u));
    WriteWordLe(thumb, 0x10u, EncodeStmiaNoWriteback(7u, 0x0007u));
    WriteWordLe(thumb, 0x14u, 0xE2875001u); // ADD r5, r7, #1
    WriteWordLe(thumb, 0x18u, EncodeArmBx(5u));
    WriteWordLe(thumb, 0x68u, 0x08000080u);
    WriteWordLe(thumb, 0x6Cu, 0x03000000u);
    const auto from_iwram = RunGbaProgram(t, "open-bus-thumb-iwram", thumb);
    t.Expect(from_iwram->cpu().r[0] == (body[2] | (static_cast<uint32_t>(body[1]) << 16u)),
        "ingba aligned Thumb code in IWRAM pairs [$+4] with [$+2]");
    t.Expect(from_iwram->cpu().r[1] == (body[2] | (static_cast<uint32_t>(body[3]) << 16u)),
        "ingba unaligned Thumb code in IWRAM pairs [$+2] with [$+4]");
}

// Without a BIOS file, interrupts still go through the BIOS's documented entry and exit code.
void TestIngbaHleBiosIrq(TestContext& t) {
    std::vector<uint8_t> rom = BuildSyntheticGbaRom();
    uint32_t pc = 0u;
    uint32_t literal = 0x200u;
    const auto emit = [&](uint32_t word) { WriteWordLe(rom, pc, word); pc += 4u; };
    const auto load = [&](uint32_t rd, uint32_t value) {
        WriteWordLe(rom, literal, value);
        emit(EncodeLdrLiteralAt(rd, pc, literal));
        literal += 4u;
    };
    const auto store = [&](uint32_t address, uint32_t value) {
        load(1u, address);
        load(0u, value);
        emit(EncodeStrReg(0u, 1u, 0u));
    };
    store(0x03007FFCu, 0x08000100u); // handler
    store(0x04000004u, 0x00000008u); // V-Blank IRQ
    store(0x04000200u, 0x00000001u);
    emit(EncodeMovImm(3u, 0x5Au));   // the BIOS saves r0-r3 and r12 around the handler
    emit(EncodeSwi(0x05u));          // VBlankIntrWait
    emit(EncodeMovImm(4u, 0x33u));   // runs only after the handler reported the interrupt
    emit(EncodeMovImm(6u, 0u));
    emit(EncodeLdrReg(6u, 6u, 0u));  // the BIOS latch, over and over
    emit(EncodeBranchRelativeWords(-4));
    pc = 0x100u;
    literal = 0x300u;
    emit(EncodeMovImm(3u, 0u));      // clobbered on purpose
    emit(0xE2855001u);               // ADD r5, r5, #1
    emit(EncodeMovImm(2u, 0u));
    emit(EncodeLdrReg(7u, 2u, 0u));  // latch during the IRQ
    load(1u, 0x04000200u);
    emit(EncodeMovImm(0u, 1u));
    emit(EncodeStrhImm(0u, 1u, 2u)); // IF
    load(1u, 0x03007FF8u);
    emit(EncodeStrhImm(0u, 1u, 0u)); // BIOS flags
    emit(EncodeArmBx(14u));
    const auto core = RunGbaProgram(t, "hle-irq", rom);
    const auto& r = core->cpu().r;
    t.Expect(r[5] == 1u, "ingba VBlankIntrWait runs the game's handler without a BIOS");
    t.Expect(r[3] == 0x5Au, "ingba the built-in IRQ entry preserves r3");
    t.Expect(r[4] == 0x33u, "ingba VBlankIntrWait returns once the handler sets the BIOS flag");
    t.Expect(r[7] == 0xE25EF004u, "ingba BIOS reads during an IRQ return the opcode at 13Ch");
    t.Expect(r[6] == 0xE3A02004u, "ingba BIOS reads after a call return the opcode at 190h");
    t.Expect(core->bus().Read16(0x03007FF8u) == 0u, "ingba VBlankIntrWait clears the flag it waited for");
    std::string error;
    t.Expect(core->RunFrame(error) && r[5] == 2u && r[6] == 0xE55EC002u,
        "ingba BIOS reads after an IRQ return the opcode at 144h");
}

// Without a BIOS file the copy calls run as code: a big one takes as long as on a console, and interrupts come through.
// Madden NFL 07 lost its picture for good after choosing sides when its clearing of VRAM took no time at all.
void TestIngbaHleMathTiming(TestContext& t) {
    const auto measure = [&](uint32_t swi, uint32_t x, uint32_t y, uint32_t expected) {
        auto rom = BuildSyntheticGbaRom();
        uint32_t pc = 0u;
        const auto emit = [&](uint32_t word) { WriteWordLe(rom, pc, word); pc += 4u; };
        const auto load = [&](uint32_t rd, uint32_t value) {
            const uint32_t literal = 0x200u + rd * 4u;
            WriteWordLe(rom, literal, value);
            emit(EncodeLdrLiteralAt(rd, pc, literal));
        };
        load(0u, x);
        load(1u, y);
        load(5u, 0x04000204u);
        load(6u, 0x4317u);
        emit(EncodeStrhImm(6u, 5u, 0u)); // WAITCNT as most games set it
        load(8u, 0x04000100u);
        load(9u, 0x00800000u);
        emit(EncodeStrReg(9u, 8u, 0u)); // start timer 0
        emit(EncodeSwi(swi));
        emit(EncodeLdrhImm(4u, 8u, 0u));
        emit(EncodeBranchRelativeWords(-2));
        const auto core = RunGbaProgram(t, "hle-math", rom);
        t.Expect(core->cpu().r[0] == expected, "math SWI returns its result");
        return core->cpu().r[4];
    };
    // What the same calls took on a BIOS file, to the cycle. Sqrt does not simply grow with its argument.
    const auto takes = [&](uint32_t swi, uint32_t x, uint32_t y, uint32_t result, int32_t cycles) {
        const auto measured = static_cast<int32_t>(measure(swi, x, y, result));
        t.Expect(measured == cycles, "SWI " + std::to_string(swi) + " of " + std::to_string(x) + " took " +
            std::to_string(measured) + " cycles instead of " + std::to_string(cycles));
    };
    takes(6u, 7u, 7u, 1u, 86);
    takes(6u, 1000000u, 7u, 142857u, 307);
    takes(7u, 7u, 1000000u, 142857u, 310);
    takes(8u, 0u, 0u, 0u, 115);
    takes(8u, 1u, 0u, 1u, 96);
    takes(8u, 1000000u, 0u, 1000u, 409);
    takes(8u, 0xFFFFFFFFu, 0u, 0xFFFFu, 614);
    takes(6u, 10u, 5u, 2u, 94); // exact, and the quotient a power of two: it stops early
    takes(9u, 0x2000u, 0u, 0x12E4u, 117);
    t.Expect(measure(9u, 0u, 0u, 0u) > 80u, "ArcTan polynomial takes time");
    const auto axis = measure(10u, 0u, 7u, 0x4000u);
    t.Expect(axis > 60u && measure(10u, 7u, 7u, 0x2000u) > axis + 180u, "ArcTan2 axis shortcut");
}

void TestIngbaHleBiosCopy(TestContext& t) {
    std::vector<uint8_t> rom = BuildSyntheticGbaRom();
    uint32_t pc = 0u;
    uint32_t literal = 0x200u;
    const auto emit = [&](uint32_t word) { WriteWordLe(rom, pc, word); pc += 4u; };
    const auto load = [&](uint32_t rd, uint32_t value) {
        WriteWordLe(rom, literal, value);
        emit(EncodeLdrLiteralAt(rd, pc, literal));
        literal += 4u;
    };
    const auto store = [&](uint32_t address, uint32_t value) {
        load(1u, address);
        load(0u, value);
        emit(EncodeStrReg(0u, 1u, 0u));
    };
    store(0x03007FFCu, 0x08000100u); // handler
    store(0x03000000u, 0x11223344u); // what to fill with
    store(0x04000004u, 0x00000008u); // V-Blank IRQ
    store(0x04000200u, 0x00000001u);
    store(0x04000208u, 0x00000001u);
    load(0u, 0x03000000u);
    load(1u, 0x02000000u);
    load(2u, 0x0100FFC0u);           // fill all of EWRAM but the last 100h bytes
    load(11u, 0x0BADF00Du);
    emit(EncodeSwi(0x0Cu));
    load(9u, 0x03000010u);
    emit(EncodeLdrReg(9u, 9u, 0u));  // interrupts until then
    emit(EncodeMovImm(6u, 0u));
    emit(EncodeLdrReg(6u, 6u, 0u));  // the BIOS latch after a call
    emit(EncodeBranchRelativeWords(-2));
    pc = 0x100u;
    literal = 0x300u;
    load(1u, 0x03000010u);           // counted in memory: the call gets r4 to r11 back from the stack
    emit(EncodeLdrReg(0u, 1u, 0u));
    emit(0xE2800001u);               // ADD r0, r0, #1
    emit(EncodeStrReg(0u, 1u, 0u));
    load(1u, 0x04000200u);
    emit(EncodeMovImm(0u, 1u));
    emit(EncodeStrhImm(0u, 1u, 2u)); // IF
    emit(EncodeArmBx(14u));
    const auto core = RunGbaProgram(t, "hle-copy", rom);
    t.Expect(core->cpu().r[15] < kGbaBiosSize && core->bus().Read8(0x0203FEFFu) == 0u, "EWRAM is slower to fill than a frame");
    const auto finished = [&](const emugbds::ingba::Core& on, const std::string& how) {
        const auto& r = on.cpu().r;
        t.Expect(on.bus().Read8(0x02000000u) == 0x44u && on.bus().Read8(0x0203FEFFu) == 0x11u && on.bus().Read8(0x0203FF00u) == 0u, how + "it fills what it should");
        t.Expect(r[9] >= 1u, how + "the V-Blank interrupt came during the call");
        t.Expect(r[1] == 0x0203FF00u && r[2] == 0x0100FFC0u && r[11] == 0x0BADF00Du && r[13] == 0x03007F00u, how + "registers are as a BIOS leaves them");
        t.Expect(r[6] == 0xE3A02004u, how + "BIOS reads after a call return the opcode at 190h");
    };
    std::string error;
    std::vector<uint8_t> state;
    t.Expect(core->SaveState(state, error), "a state in the middle of the call");
    t.Expect(core->RunFrame(error) && core->RunFrame(error), "the call goes on");
    finished(*core, "");

    // The state goes on in the built-in BIOS, also where a BIOS file is there by now; the file is back after a reset.
    const auto dir = MakeTempRoot() / "ingba-programs";
    WriteFile(dir / "bios.bin", BuildSyntheticGbaBios());
    emugbds::ingba::Core other;
    t.Expect(other.Initialize(error) && other.LoadBios(dir / "bios.bin", error) && other.LoadRom(dir / "hle-copy.gba", error) &&
        other.bus().HasBios(), "the same game with a BIOS file: " + error);
    t.Expect(other.LoadState(state, error) && !other.bus().HasBios() && other.RunFrame(error) && other.RunFrame(error), "takes the state: " + error);
    finished(other, "with a BIOS file: ");
    t.Expect(other.Reset(error) && other.bus().HasBios(), "a reset goes back to the file");
    std::vector<uint8_t> bios_state, before, after;
    t.Expect(other.cpu().r[15] < kGbaBiosSize && other.SaveState(bios_state, error), "capture a state executing the file BIOS");
    t.Expect(core->SaveState(before, error) && !core->LoadState(bios_state, error) &&
        error.find("GBA BIOS") != std::string::npos, "a missing BIOS cannot be replaced mid-call");
    t.Expect(core->SaveState(after, error) && after == before, "a refused load leaves the running game unchanged");
    t.Expect(other.LoadState(bios_state, error) && other.bus().HasBios(), "the state still loads with the BIOS present");
}

// An interrupt handler that uses a BIOS call must not end the VBlankIntrWait it came in.
void TestIngbaHleIntrWaitNested(TestContext& t) {
    std::vector<uint8_t> rom = BuildSyntheticGbaRom();
    uint32_t pc = 0u;
    uint32_t literal = 0x200u;
    const auto emit = [&](uint32_t word) { WriteWordLe(rom, pc, word); pc += 4u; };
    const auto load = [&](uint32_t rd, uint32_t value) {
        WriteWordLe(rom, literal, value);
        emit(EncodeLdrLiteralAt(rd, pc, literal));
        literal += 4u;
    };
    const auto store = [&](uint32_t address, uint32_t value) {
        load(1u, address);
        load(0u, value);
        emit(EncodeStrReg(0u, 1u, 0u));
    };
    store(0x03007FFCu, 0x08000100u); // handler
    store(0x04000004u, 0x00000008u); // V-Blank IRQ
    store(0x04000100u, 0x00C0E000u); // timer 0: an IRQ every 8192 cycles
    store(0x04000200u, 0x00000009u);
    emit(EncodeSwi(0x05u));          // VBlankIntrWait
    load(1u, 0x04000000u);
    emit(EncodeLdrhImm(4u, 1u, 6u)); // VCOUNT
    emit(EncodeBranchRelativeWords(-2));
    pc = 0x100u;
    literal = 0x300u;
    emit(0xE2855001u);               // ADD r5, r5, #1
    emit(EncodeMovImm(0u, 9u));
    emit(EncodeMovImm(1u, 3u));
    emit(EncodeSwi(0x06u));          // Div
    load(1u, 0x04000200u);
    emit(EncodeLdrhImm(0u, 1u, 2u));
    emit(EncodeStrhImm(0u, 1u, 2u)); // IF
    load(1u, 0x03007FF8u);
    emit(EncodeStrhImm(0u, 1u, 0u)); // BIOS flags
    emit(EncodeArmBx(14u));
    const auto core = RunGbaProgram(t, "hle-nested", rom);
    t.Expect(core->cpu().r[5] > 5u && core->cpu().r[4] == 160u, "VBlankIntrWait lasts until V-Blank");
}

// How long an IntrWait takes that timer 1 ends after 400 cycles, counted by timer 0. The same program with a BIOS file
// gives the same count, which also depends on how fast the CPU wakes up from HALT.
void TestIngbaHleIntrWaitTime(TestContext& t) {
    std::vector<uint8_t> rom = BuildSyntheticGbaRom();
    uint32_t pc = 0u;
    uint32_t literal = 0x200u;
    const auto emit = [&](uint32_t word) { WriteWordLe(rom, pc, word); pc += 4u; };
    const auto load = [&](uint32_t rd, uint32_t value) {
        WriteWordLe(rom, literal, value);
        emit(EncodeLdrLiteralAt(rd, pc, literal));
        literal += 4u;
    };
    const auto store = [&](uint32_t address, uint32_t value) {
        load(1u, address);
        load(0u, value);
        emit(EncodeStrReg(0u, 1u, 0u));
    };
    store(0x03007FFCu, 0x08000100u); // handler
    store(0x04000200u, 0x00000010u); // timer 1
    store(0x04000208u, 1u);
    store(0x04000104u, 0x10000u - 400u);
    load(7u, 0x04000100u);
    emit(EncodeMovImm(2u, 0x80u));
    emit(EncodeMovImm(3u, 0xC0u));
    emit(EncodeMovImm(0u, 1u));
    emit(EncodeMovImm(1u, 0x10u));
    emit(EncodeStrhImm(2u, 7u, 2u));
    emit(EncodeStrhImm(3u, 7u, 6u));
    emit(EncodeSwi(0x04u));
    emit(EncodeLdrhImm(5u, 7u, 0u));
    emit(EncodeBranchRelativeWords(-2));
    pc = 0x100u;
    literal = 0x300u;
    emit(EncodeMovImm(1u, 0x10u));
    emit(0xE2802C02u);               // add r2,r0,#200h
    emit(EncodeStrhImm(1u, 2u, 2u)); // IF
    load(3u, 0x03007FF8u);
    emit(EncodeLdrhImm(2u, 3u, 0u));
    emit(0xE1822001u);               // orr r2,r2,r1
    emit(EncodeStrhImm(2u, 3u, 0u));
    emit(EncodeArmBx(14u));
    const auto core = RunGbaProgram(t, "hle-wait-time", rom);
    t.Expect(core->cpu().r[5] == 589u, "a wait takes as long as in the real BIOS: " + std::to_string(core->cpu().r[5]));
}

// The save chip's bus is 8 bits wide: LDM and STM move one byte of each word, picked by the low address bits.
void TestIngbaBlockTransferSram(TestContext& t) {
    std::vector<uint8_t> rom = BuildSyntheticGbaRom();
    std::memcpy(&rom[0x400u], "SRAM_V113", 9u);
    uint32_t pc = 0u;
    uint32_t literal = 0x200u;
    const auto emit = [&](uint32_t word) { WriteWordLe(rom, pc, word); pc += 4u; };
    const auto load = [&](uint32_t rd, uint32_t value) {
        WriteWordLe(rom, literal, value);
        emit(EncodeLdrLiteralAt(rd, pc, literal));
        literal += 4u;
    };
    load(1u, 0x0E000001u);
    load(2u, 0x44332211u);
    load(3u, 0x88776655u);
    emit(EncodeStmiaNoWriteback(1u, 0x000Cu));
    emit(EncodeLdmiaNoWriteback(1u, 0x0030u)); // r4, r5
    load(0u, 0x08000201u + 0x80u);             // the same in Thumb
    emit(EncodeArmBx(0u));
    const uint16_t thumb[] = {0x3110u, 0xC10Cu, 0x3908u, 0xC9C0u, 0xE7FEu}; // add r1,10h; stmia r1!,{r2,r3}; sub r1,8; ldmia r1!,{r6,r7}
    std::memcpy(&rom[0x280u], thumb, sizeof(thumb));
    const auto core = RunGbaProgram(t, "sram-block", rom);
    t.Expect(core->cpu().r[4] == 0x22222222u && core->cpu().r[5] == 0x66666666u, "STM and LDM at 0E000001h");
    t.Expect(core->cpu().r[6] == 0x22222222u && core->cpu().r[7] == 0x66666666u, "STMIA and LDMIA in Thumb");
}

void TestIngbaDmaTiming(TestContext& t) {
    // Timer 0 counts cycles while an immediate DMA3 copies 256 words from EWRAM to IWRAM.
    std::vector<uint8_t> rom = BuildSyntheticGbaRom();
    uint32_t pc = 0u;
    uint32_t literal = 0x200u;
    const auto emit = [&](uint32_t word) { WriteWordLe(rom, pc, word); pc += 4u; };
    const auto load = [&](uint32_t rd, uint32_t value) {
        WriteWordLe(rom, literal, value);
        emit(EncodeLdrLiteralAt(rd, pc, literal));
        literal += 4u;
    };
    load(1u, 0x040000D4u);
    load(2u, 0x02000000u);
    load(3u, 0x03000000u);
    load(4u, 0x84000100u); // enable, 32-bit, 256 units
    load(5u, 0x04000100u);
    load(6u, 0x00800000u);
    emit(EncodeStrReg(2u, 1u, 0u));
    emit(EncodeStrReg(3u, 1u, 4u));
    emit(EncodeStrReg(6u, 5u, 0u)); // start the timer
    emit(EncodeStrReg(4u, 1u, 8u)); // the DMA runs here
    emit(EncodeLdrhImm(7u, 5u, 0u));
    emit(EncodeBranchRelativeWords(-2));
    const auto core = RunGbaProgram(t, "dma-timing", rom);
    const uint32_t cycles = core->cpu().r[7];
    // GBATEK: 2N+2(n-1)S+2I = 256 x (6 + 1) + 2, plus the instructions around it.
    t.Expect(cycles >= 1794u && cycles < 1794u + 60u, "ingba DMA stops the CPU for its transfer time");

    emugbds::ingba::MemoryBus bus;
    std::string error;
    const auto path = MakeTempRoot() / "ingba-programs" / "dma-masks.gba";
    WriteFile(path, BuildSyntheticGbaRom());
    t.Expect(bus.LoadRom(path, error), "ingba DMA mask bus loads ROM");
    bus.Write32(0x02000000u, 0x11111111u);
    bus.Write32(0x02000004u, 0x22222222u);
    bus.Write32(0x040000BCu, 0xF2000000u); // DMA1 uses 28 source and 27 destination bits
    bus.Write32(0x040000C0u, 0xF3000000u);
    bus.Write16(0x040000C4u, 0xC001u);     // and 14 count bits
    bus.Write16(0x040000C6u, 0x8400u);
    bus.Elapse(3u);
    bus.RunDma();
    t.Expect(bus.Read32(0x03000000u) == 0x11111111u, "ingba DMA ignores the address bits it does not have");
    t.Expect(bus.Read32(0x03000004u) == 0u, "ingba DMA1 ignores the top two count bits");

    // Measured on the console by nba-emu's ppu/status-irq-dma, and by mGBA's "DMA Prefetch".
    for (const auto& [timing, delay] : {std::pair<uint32_t, uint32_t>{1u, 3u}, {2u, 4u}}) {
        bus.Write16(0x040000BAu, 0u);
        bus.Write16(0x040000B8u, 1u);
        bus.Write16(0x040000BAu, static_cast<uint16_t>(0x8000u | (timing << 12u)));
        bus.TriggerDmaTiming(timing);
        bus.Elapse(delay - 1u);
        const bool early = bus.dma_ready();
        bus.Elapse(1u);
        t.Expect(!early && bus.dma_ready(), (timing == 1u ? "V-Blank DMA has the bus after " : "H-Blank DMA has the bus after ") + std::to_string(delay) + " cycles");
        bus.RunDma();
    }
}

// As nba-emu's hw-test ppu/bgx: from H-Blank on, a DMA writes 0, 1, 2... to BG2X, two cycles each. The one the next line starts
// with shows in where the only white pixel of the bitmap is: column 129 on a console. The lines between keep the last value, 239.
void TestIngbaAffineLatch(TestContext& t) {
    std::vector<uint8_t> rom = BuildSyntheticGbaRom();
    uint32_t pc = 0u;
    uint32_t literal = 0x200u;
    const auto emit = [&](uint32_t word) { WriteWordLe(rom, pc, word); pc += 4u; };
    const auto load = [&](uint32_t rd, uint32_t value) {
        WriteWordLe(rom, literal, value);
        emit(EncodeLdrLiteralAt(rd, pc, literal));
        literal += 4u;
    };
    load(5u, 0x04000000u);
    load(0u, 0x0403u);
    emit(0xE1C500B0u); // STRH r0, [r5]: mode 3, BG2
    emit(EncodeMovImm(2u, 0u));
    emit(0xE1C522B6u); // STRH r2, [r5, #26h]: BG2PD = 0, so every line shows the first one
    load(0u, 0x7FFFu);
    load(1u, 0x060001DEu);
    emit(0xE1C100B0u); // STRH r0, [r1]: pixel 239
    load(9u, 0x03000100u);
    emit(0xE1A01009u); // MOV r1, r9
    emit(0xE1A03402u); // fill: MOV r3, r2, LSL #8
    emit(0xE0C130B2u); // STRH r3, [r1], #2
    emit(0xE2822001u); // ADD r2, r2, #1
    emit(0xE35200F0u); // CMP r2, #240
    emit(0x1AFFFFFAu); // BNE fill
    load(0u, 0x08000300u);
    load(1u, 0x03000000u);
    emit(EncodeMovImm(2u, 11u));
    emit(0xE4903004u); // copy: LDR r3, [r0], #4
    emit(0xE4813004u); // STR r3, [r1], #4
    emit(EncodeSubImmSetFlags(2u, 2u, 1u));
    emit(0x1AFFFFFBu); // BNE copy
    load(8u, 0x04000028u); // BG2X
    load(11u, 0xA04000F0u); // at H-Blank, 240 halfwords to a fixed address
    load(6u, 0x03000000u);
    emit(0xE12FFF16u); // BX r6
    const uint32_t loop[] = { // in IWRAM, where only the DMA can hold it up
        0xE1D560B6u, // line: LDRH r6, [r5, #6]
        0xE1D570B6u, // wait: LDRH r7, [r5, #6]
        0xE1570006u, // CMP r7, r6
        0x0AFFFFFCu, // BEQ wait
        0xE58590B0u, // STR r9, [r5, #B0h]: DMA0SAD
        0xE58580B4u, // STR r8, [r5, #B4h]
        0xE585B0B8u, // STR r11, [r5, #B8h]
        0xE3A07E19u, // MOV r7, #400
        0xE2577001u, // delay: SUBS r7, r7, #1. Past the DMA, but without looking at it: a load could hold it up by a cycle
        0x1AFFFFFDu, // BNE delay
        0xEAFFFFF4u, // B line
    };
    for (size_t i = 0u; i < std::size(loop); ++i) {
        WriteWordLe(rom, static_cast<uint32_t>(0x300u + i * 4u), loop[i]);
    }
    const auto core = RunGbaProgram(t, "affine-latch", rom, 3);
    std::array<uint32_t, 240> lines{}; // with the white pixel in each column
    for (uint32_t y = 1u; y < 160u; ++y) {
        const uint32_t* row = core->video_pixels() + y * 240u;
        ++lines[static_cast<size_t>(std::find(row, row + 239, 0xFFFFFFFFu) - row)];
    }
    t.Expect(lines[129] == 80u && lines[0] == 79u, "BG2X is taken over at its cycle: " + std::to_string(lines[129]) + " lines at 129, " +
        std::to_string(lines[128] + lines[130]) + " beside it");
}

// Two affine backgrounds in mode 2 read VRAM in every cycle of a visible line, so the CPU gets its turn in H-Blank only.
void TestIngbaVramWait(TestContext& t) {
    const auto store_time = [&](uint16_t dispcnt, uint32_t address, uint32_t access) { // cycles for 200 accesses
        std::vector<uint8_t> rom = BuildSyntheticGbaRom();
        uint32_t pc = 0u;
        uint32_t literal = 0x200u;
        const auto emit = [&](uint32_t word) { WriteWordLe(rom, pc, word); pc += 4u; };
        const auto load = [&](uint32_t rd, uint32_t value) {
            WriteWordLe(rom, literal, value);
            emit(EncodeLdrLiteralAt(rd, pc, literal));
            literal += 4u;
        };
        load(1u, 0x04000000u);
        load(2u, dispcnt);
        load(3u, address);
        load(4u, 200u);
        load(5u, 0x04000100u);
        load(6u, 0x00800000u);
        emit(EncodeStrReg(2u, 1u, 0u));
        emit(EncodeStrReg(6u, 5u, 0u)); // start timer 0
        emit(access);
        emit(EncodeSubImmSetFlags(4u, 4u, 1u));
        emit((EncodeBranchRelativeWords(-4) & 0x0FFFFFFFu) | 0x10000000u); // BNE
        emit(EncodeLdrhImm(7u, 5u, 0u));
        emit(EncodeBranchRelativeWords(-2));
        const auto core = RunGbaProgram(t, "vram-wait", rom);
        t.Expect(core->cpu().r[4] == 0u, "the accesses are done within the frame");
        return core->cpu().r[7];
    };
    const uint32_t store = EncodeStrReg(6u, 3u, 0u);
    const uint32_t fetch = 0xE5930000u; // LDR r0, [r3]
    const uint32_t one = store_time(0x0402u, 0x06000000u, store);
    t.Expect(one < 10u * 1232u, "one background leaves the CPU half of the cycles");
    t.Expect(store_time(0x0C02u, 0x06000000u, store) > one * 3u, "two make it wait for H-Blank");
    t.Expect(store_time(0x0C02u, 0x06000000u, fetch) > one * 3u, "for a read, too");
    const uint32_t blank = store_time(0x0C82u, 0x06000000u, store);
    t.Expect(blank <= one, "a forced blank frees VRAM");
    t.Expect(store_time(0x0C01u, 0x06000000u, store) == one, "mode 1 has no BG3");
    t.Expect(store_time(0x0C02u, 0x06010000u, store) == blank, "sprite memory is not theirs");

    // Madden NFL 07: an H-Blank DMA feeds BG2PD from a table that ends in line 158. The game clears the picture,
    // which lasts into V-Blank, where the interrupt stops the DMA, and only then sets BG2PD for good.
    // Here the clearing alone has to outlast the lines: no store gets through while a line is drawn.
    t.Expect(store_time(0x0C02u, 0x06000000u, store) > 20u * 1232u, "a line lets only the few accesses of its H-Blank through");
}

void TestIngbaVideoTimingFlags(TestContext& t) {
    // Samples DISPSTAT once per line (at its first change to each VCOUNT) into 2000000h.
    std::vector<uint8_t> rom = BuildSyntheticGbaRom();
    WriteWordLe(rom, 0x00u, EncodeLdrLiteralAt(1u, 0x00u, 0x40u));
    WriteWordLe(rom, 0x04u, EncodeLdrLiteralAt(2u, 0x04u, 0x44u));
    WriteWordLe(rom, 0x08u, 0xE5914000u);                // LDR r4, [r1]: DISPSTAT and VCOUNT, in one cycle
    WriteWordLe(rom, 0x0Cu, 0xE1A03824u);                // MOV r3, r4, LSR #16
    WriteWordLe(rom, 0x10u, 0xE7C24003u);                // STRB r4, [r2, r3]
    WriteWordLe(rom, 0x14u, EncodeBranchRelativeWords(-5));
    WriteWordLe(rom, 0x40u, 0x04000004u);
    WriteWordLe(rom, 0x44u, 0x02000000u);
    const auto core = RunGbaProgram(t, "vblank-flag", rom, 2);
    t.Expect((core->bus().Read8(0x02000000u + 159u) & 1u) == 0u, "ingba the V-Blank flag is clear in line 159");
    t.Expect((core->bus().Read8(0x02000000u + 160u) & 1u) == 1u, "ingba the V-Blank flag is set in line 160");
    t.Expect((core->bus().Read8(0x02000000u + 226u) & 1u) == 1u, "ingba the V-Blank flag is set in line 226");
    t.Expect((core->bus().Read8(0x02000000u + 227u) & 1u) == 0u, "ingba the V-Blank flag is clear in line 227");

    // Video capture DMA: one halfword per line from line 2 to 161, then it stops itself.
    const std::vector<TimedStore> setup = {{100u, 0x02000000u, 0x1234u}, {226u, 0x040000D4u, 0x0000u}, {kNow, 0x040000D6u, 0x0200u},
        {kNow, 0x040000D8u, 0x1000u}, {kNow, 0x040000DAu, 0x0200u}, {kNow, 0x040000DCu, 1u}, {kNow, 0x040000DEu, 0xB300u}};
    const auto capture = RunGbaProgram(t, "video-capture", BuildTimedStoreRom(setup, {{kNow, 0x02000100u, 0u}}), 2);
    t.Expect(capture->bus().Read16(0x02001000u + 159u * 2u) == 0x1234u, "ingba video capture DMA runs for 160 lines");
    t.Expect(capture->bus().Read16(0x02001000u + 160u * 2u) == 0u, "ingba video capture DMA stops after line 161");
    t.Expect((capture->bus().Read16(0x040000DEu) & 0x8000u) == 0u, "ingba video capture DMA disables itself");
}

void TestIngbaSoundBias(TestContext& t) {
    emugbds::ingba::Apu apu;
    apu.Reset();
    apu.WriteFifo(0u, 0x7Fu);
    apu.WriteFifo(1u, 0x7Fu);
    constexpr uint16_t kBoth = 0x330Cu; // both FIFOs at 100% on both sides, timer 0
    apu.OnTimerOverflow(0u, kBoth);
    apu.Advance(512u, 0u, kBoth, 0x80u, 0x200u);
    t.Expect(apu.samples()[0] == 0x1FF * 64, "ingba sound clips at the top of the default bias range");
    apu.ClearSamples();
    apu.Advance(512u, 0u, kBoth, 0x80u, 0x000u);
    t.Expect(apu.samples()[0] == 2 * 0x7F * 4 * 64 || apu.samples()[0] == 0x7FFF, "ingba a lower bias leaves more headroom above");
}

} // namespace

std::vector<NamedTest> GbaVideoTests() {
    return {
        {"ingba_vcount_target_write_mid_line", &TestIngbaVCountTargetWriteMidLine},
        {"ingba_blend_changes_per_scanline", &TestIngbaBlendChangesPerScanline},
        {"ingba_video_mode3_render", &TestIngbaVideoMode3Render},
        {"ingba_video_mode4_render", &TestIngbaVideoMode4Render},
        {"ingba_video_obj_render", &TestIngbaVideoObjRender},
        {"ingba_video_mode2_render", &TestIngbaVideoMode2Render},
        {"ingba_registers_change_per_scanline", &TestIngbaRegistersChangePerScanline},
        {"ingba_registers_change_within_scanline", &TestIngbaRegistersChangeWithinScanline},
        {"ingba_affine_and_mosaic", &TestIngbaAffineAndMosaic},
        {"ingba_unseen", &TestIngbaUnseen},
        {"ingba_object_effects", &TestIngbaObjectEffects},
        {"ingba_open_bus", &TestIngbaOpenBus},
        {"ingba_hle_bios_irq", &TestIngbaHleBiosIrq},
        {"ingba_hle_math_timing", &TestIngbaHleMathTiming},
        {"ingba_hle_bios_copy", &TestIngbaHleBiosCopy},
        {"ingba_hle_intr_wait_nested", &TestIngbaHleIntrWaitNested},
        {"ingba_hle_intr_wait_time", &TestIngbaHleIntrWaitTime},
        {"ingba_block_transfer_sram", &TestIngbaBlockTransferSram},
        {"ingba_dma_timing", &TestIngbaDmaTiming},
        {"ingba_affine_latch", &TestIngbaAffineLatch},
        {"ingba_vram_wait", &TestIngbaVramWait},
        {"ingba_video_timing_flags", &TestIngbaVideoTimingFlags},
        {"ingba_sound_bias", &TestIngbaSoundBias},
    };
}

} // namespace emugbds::tests
