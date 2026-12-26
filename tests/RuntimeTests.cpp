#include "TestSupport.h"
#include "emugbds/core/ConsoleClock.h"

namespace emugbds::tests {
namespace {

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

// A second window with firmware and Slot-2 saves in memory loads existing saves and never creates or changes them.
// GBA states from 0.4.0 (version 6) and 0.5.x (version 7), made from a current one by undoing the layout changes.
void TestOlderGbaStates(TestContext& t) {
    const auto path = MakeTempRoot() / "older-states" / "count.gba";
    std::vector<uint8_t> rom = BuildSyntheticGbaRom();
    WriteLe32(rom, 0x00, 0xE2800001u); // ADD r0, r0, #1
    WriteLe32(rom, 0x04, EncodeBranchRelativeWords(-3));
    WriteFile(path, rom);
    emugbds::ingba::Core core;
    std::string error;
    t.Expect(core.Initialize(error) && core.LoadRom(path, error) && core.RunFrame(error) && core.RunFrame(error), "the counting ROM runs");
    std::vector<uint8_t> current;
    core.SaveState(current, error);
    const uint32_t saved = core.cpu().r[0];
    core.RunFrame(error);
    const uint32_t frame = core.cpu().r[0] - saved;

    const auto older = [&](uint32_t version) {
        std::vector<uint8_t> state(current.begin(), current.end() - 8); // the checksum goes
        const auto erase = [&](size_t offset, size_t size) {
            state.erase(state.begin() + static_cast<ptrdiff_t>(offset), state.begin() + static_cast<ptrdiff_t>(offset + size));
        };
        erase(state.size() - 21u, 21u); // STOP, the part of the line drawn so far
        const std::string apu = "APU_";
        const size_t sound = static_cast<size_t>(std::search(state.begin(), state.end(), apu.begin(), apu.end()) - state.begin());
        erase(sound - 1u, 1u);
        if (version == 6u) {
            erase(state.size() - 22u, 22u); // affine positions, IntrWait
            state.insert(state.end() - 20, 16000u, uint8_t{0u}); // the register copies of every line
            erase(sound - 6u, 5u); // affine writes, DMA time
        }
        constexpr size_t kCpu = 4u + 4u + 4u + 4u; // EGST, version, GBCR, ARM_
        erase(kCpu + sizeof(emugbds::arm::CpuState), 18u); // the pipeline and the next sequential address
        state[4] = static_cast<uint8_t>(version);
        state[kCpu + 69u] = 0xCCu; // padding was whatever the stack had
        uint64_t hash = 0xCBF29CE484222325u;
        for (const uint8_t byte : state) {
            hash = (hash ^ byte) * 0x100000001B3u;
        }
        for (uint32_t i = 0u; i < 8u; ++i) {
            state.push_back(static_cast<uint8_t>(hash >> (i * 8u)));
        }
        return state;
    };
    for (const uint32_t version : {6u, 7u}) {
        const std::string name = "a version " + std::to_string(version) + " GBA state ";
        t.Expect(core.LoadState(older(version), error) && core.cpu().r[0] == saved, name + "loads: " + error);
        t.Expect(core.RunFrame(error) && core.cpu().r[0] - saved + 2u >= frame && core.cpu().r[0] - saved <= frame + 2u, name + "runs on");
        std::vector<uint8_t> again;
        std::vector<uint8_t> resaved;
        t.Expect(core.LoadState(older(version), error) && core.SaveState(again, error) && core.LoadState(again, error) &&
            core.SaveState(resaved, error) && again == resaved && again[16u + 69u] == 0u, name + "saves in the current layout");
    }
}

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


void TestInputScript(TestContext& t) {
    using emugbds::frontend::InputScript;
    using emugbds::input::GbaKey;
    using emugbds::input::GbaKeyMask;
    std::string error;
    const auto parse = [&](const char* text, InputScript& script) {
        std::istringstream input(text);
        return script.Parse(input, error);
    };

    InputScript script;
    t.Expect(parse("# comment\n10 a\n20-22 right b # both\n30+2 touch 255 191\n40-60/10 start\n61 shot end\n61 load in\n", script),
        "a script with every form of range is read: " + error);
    const auto keys = [&](uint64_t frame) { return script.InputAt(frame).gba_press_mask; };
    t.Expect(keys(9) == 0u && keys(10) == GbaKeyMask(GbaKey::A) && keys(11) == 0u, "one frame holds for one frame");
    t.Expect(keys(19) == 0u && keys(20) == (GbaKeyMask(GbaKey::Right) | GbaKeyMask(GbaKey::B)) && keys(22) == keys(20) && keys(23) == 0u,
        "a range includes both ends");
    t.Expect(script.InputAt(31).touch_down && script.InputAt(31).touch_x == 255u && !script.InputAt(32).touch_down,
        "N+COUNT touches for COUNT frames");
    t.Expect(keys(43) != 0u && keys(44) == 0u && keys(50) != 0u && keys(60) != 0u && keys(61) == 0u, "a period taps again and again");
    t.Expect((script.InputAt(23).gba_release_mask & keys(20)) == keys(20), "what is not held is released");
    t.Expect(script.last_frame() == 61u && script.commands().size() == 2u && script.commands()[0].action == InputScript::Action::Load,
        "commands are sorted: a state loads before the frame, the picture comes after it");

    t.Expect(parse("5 up\n10 loop 4\n11 a\n", script), "a loop is read");
    t.Expect(keys(5) != 0u && keys(11) != 0u && keys(12) == 0u && keys(15) != 0u && keys(4011) != 0u && keys(4012) == 0u,
        "the input from the loop's frame on repeats for ever");

    for (const char* bad : {"", "# nothing\n", "0 a", "5-4 a", "5+0 a", "x a", "5", "5 jump", "5/2 a", "5-9/0 a", "5 touch 256 0", "5 touch 1",
                            "5 shot", "5 shot ../x", "5 shot a b", "5-9 save x", "5 loop 0", "5 loop 2\n6 loop 2", "99999999999999999999 a",
                            "1-18446744073709551615 a", "5 reset now"}) {
        error.clear();
        t.Expect(!parse(bad, script) && !error.empty(), std::string("refused: ") + bad);
    }
    t.Expect(!parse("1 a\n2 b\n3 jump\n", script) && error.find("line 3") != std::string::npos, "an error names its line");
}


// A script's state, loaded in a second run, has to end in the same machine as going straight on.
void TestRunScript(TestContext& t) {
    const auto dir = MakeTempRoot() / "input-script";
    std::vector<uint8_t> rom = BuildSyntheticGbaRom();
    WriteLe32(rom, 0x00, 0xE3A01404u); // MOV r1, #0x04000000
    WriteLe32(rom, 0x04, 0xE2811E13u); // ADD r1, r1, #0x130 (KEYINPUT)
    WriteLe32(rom, 0x08, 0xE1D120B0u); // LDRH r2, [r1]
    WriteLe32(rom, 0x0C, 0xE0800002u); // ADD r0, r0, r2: r0 depends on every frame's keys
    WriteLe32(rom, 0x10, EncodeBranchRelativeWords(-4));
    WriteFile(dir / "keys.gba", rom);

    std::string error;
    const auto play = [&](const char* text, const char* folder, const std::vector<uint8_t>* start, uint64_t first = 1u) {
        std::filesystem::create_directories(dir / folder);
        if (start != nullptr) {
            WriteFile(dir / folder / "in.state", *start);
        }
        emugbds::runtime::BootConfig config;
        config.gba_rom_path = dir / "keys.gba";
        auto session = emugbds::frontend::Session::Start(config, error);
        std::istringstream input(text);
        emugbds::frontend::InputScript script;
        uint64_t ran = 0;
        const bool ok = session != nullptr && script.Parse(input, error) &&
            emugbds::frontend::RunScript(session, script, first, 0u, dir / folder, ran, error);
        return ok ? ran : 0u;
    };
    const auto read = [&](const char* file) {
        std::vector<uint8_t> bytes;
        emugbds::core::ReadWholeFile(dir / file, bytes, error);
        return bytes;
    };
    t.Expect(play("2-3 a\n3 save mid\n5 b\n6 save end\n6 shot end\n", "one", nullptr) == 6u, "the script runs to its last line: " + error);
    t.Expect(play("2-3 a\n3 save mid\n5 b\n6 save end\n6 shot end\n", "two", nullptr) == 6u, "and again: " + error);
    t.Expect(emugbds::core::fixed_console_time == 0, "a finished script restores the console clock");
    t.Expect(play("2 a\n", "invalid", nullptr, 0u) == 0u, "frame zero is invalid");
    t.Expect(play("2 a\n", "invalid", nullptr, 3u) == 0u && error.find("frame range") != std::string::npos,
        "starting past the script end reports an error");
    const std::vector<uint8_t> middle = read("one/mid.state");
    const std::vector<uint8_t> end = read("one/end.state");
    t.Expect(!end.empty() && end == read("two/end.state"), "the same script gives the same machine");
    t.Expect(read("one/end.ppm").size() == 15u + 240u * 160u * 3u, "the picture is written");
    t.Expect(play("4 load in\n5 b\n6 save end\n", "three", &middle) == 6u && read("three/end.state") == end,
        "a loaded state continues to the same machine: " + error);
    t.Expect(play("2 shot early\n4 load in\n5 b\n6 save end\n", "four", &middle, 4u) == 3u && read("four/end.state") == end &&
            !std::filesystem::exists(dir / "four" / "early.ppm"),
        "a script goes on from the frame after a state: " + error);
    t.Expect(play("5 up\n6 save end\n", "four", nullptr) == 6u && read("four/end.state") != end, "other keys give another machine");
    t.Expect(play("2 a\n4 reset\n5 save end\n", "five", nullptr) == 5u, "the console restarts: " + error);
    t.Expect(play("2 save end\n", "six", nullptr) == 2u && read("five/end.state") == read("six/end.state"), "a restarted console is like a new one");
    t.Expect(play("2 load missing\n", "one", nullptr) == 0u && error.find("frame 2, missing") != std::string::npos,
        "a state that is not there stops the script");

    // The output folder does not have to be there, and one that cannot be made is said before anything runs.
    const auto into = [&](const std::filesystem::path& folder, uint64_t& ran) {
        emugbds::runtime::BootConfig config;
        config.gba_rom_path = dir / "keys.gba";
        auto session = emugbds::frontend::Session::Start(config, error);
        std::istringstream input("2 save made\n3 shot made\n");
        emugbds::frontend::InputScript script;
        ran = 0u;
        return session && script.Parse(input, error) && emugbds::frontend::RunScript(session, script, 1u, 0u, folder, ran, error);
    };
    uint64_t ran = 0;
    t.Expect(into(dir / "new" / "folder", ran) && std::filesystem::exists(dir / "new" / "folder" / "made.state") &&
        std::filesystem::exists(dir / "new" / "folder" / "made.ppm"), "a missing output folder is made: " + error);
    t.Expect(into(dir / "new" / "folder", ran), "and one that is there is used: " + error);
    t.Expect(!into(dir / "keys.gba" / "folder", ran) && ran == 0u && error.find("output folder") != std::string::npos,
        "a folder that cannot be made stops the script before its first frame");
}

} // namespace

std::vector<NamedTest> RuntimeTests() {
    return {
        {"firmware_and_slot2_save_in_memory", &TestFirmwareAndSlot2SaveInMemory},
        {"save_states", &TestSaveStates},
        {"older_gba_states", &TestOlderGbaStates},
        {"input_script", &TestInputScript},
        {"run_script", &TestRunScript},
        {"runtime_kernel_inject_input_to_gba", &TestRuntimeKernelInjectInputToGba},
        {"runtime_kernel_provides_gba_video", &TestRuntimeKernelProvidesGbaVideo},
        {"runtime_kernel_slot2_switch", &TestRuntimeKernelSlot2Switch},
        {"runtime_kernel_reject_missing_gba_rom", &TestRuntimeKernelRejectsMissingGbaRom},
    };
}

} // namespace emugbds::tests
