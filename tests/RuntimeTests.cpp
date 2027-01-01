#include "TestSupport.h"
#include "emugbds/boot/BootPolicy.h"
#include "emugbds/core/ConsoleClock.h"
#include "emugbds/core/SaveVault.h"
#include "emugbds/core/StateStream.h"

#include <random>

namespace emugbds::tests {
namespace {

// A changed state with the checksum it would have if the program had written it.
std::vector<uint8_t> WithChecksum(std::vector<uint8_t> state) {
    uint64_t hash = 0xCBF29CE484222325u;
    for (size_t i = 0u; i < state.size() - 8u; ++i) {
        hash = (hash ^ state[i]) * 0x100000001B3u;
    }
    std::memcpy(state.data() + state.size() - 8u, &hash, 8u);
    return state;
}


size_t FindTag(const std::vector<uint8_t>& state, const std::string& tag) {
    return static_cast<size_t>(std::search(state.begin(), state.end(), tag.begin(), tag.end()) - state.begin());
}

// `state` without its checksum, as a file of another layout version.
std::vector<uint8_t> Relabel(std::vector<uint8_t> state, uint32_t version) {
    const size_t peripherals = FindTag(state, "DSPH");
    if (version < 23u && peripherals < state.size()) {
        const auto start = state.begin() + static_cast<ptrdiff_t>(peripherals);
        state.erase(start, start + 20u); // fixture has no mounted DLDI card
    }
    state[4] = static_cast<uint8_t>(version);
    state.resize(state.size() + 8u);
    return WithChecksum(std::move(state));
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

// The checksum finds accidents. A file that somebody made has a right one, so what is used as an index or a loop count
// is checked as well, and only when a state is loaded.
template <typename Machine>
void ExpectRangeChecks(TestContext& t, Machine& machine, const std::vector<std::string>& tags,
                       const std::vector<std::tuple<std::string, ptrdiff_t, std::vector<uint8_t>>>& wrong) {
    std::string error;
    std::vector<uint8_t> good;
    t.Expect(machine.RunFrame(error) && machine.SaveState(good, error), "a state to damage");
    std::vector<uint8_t> now;
    for (const auto& [tag, offset, bytes] : wrong) {
        std::vector<uint8_t> state = good;
        std::copy(bytes.begin(), bytes.end(), state.begin() + static_cast<ptrdiff_t>(FindTag(state, tag)) + offset);
        error.clear();
        const bool loaded = machine.LoadState(WithChecksum(state), error);
        machine.SaveState(now, error);
        t.Expect(!loaded && error.find("out of range") != std::string::npos && now == good, "refused, and nothing changed: " + tag + " at " + std::to_string(offset));
    }
    // The same mistakes every time: whatever comes in either loads and runs on, or changes nothing.
    std::vector<size_t> starts;
    for (const std::string& tag : tags) {
        starts.push_back(FindTag(good, tag) + 4u);
    }
    std::mt19937 random(60);
    int loaded = 0;
    bool unchanged = true;
    for (int round = 0; round < 150; ++round) {
        std::vector<uint8_t> state = good;
        for (uint32_t change = random() % 4u + 1u; change != 0u; --change) {
            const size_t at = starts[random() % starts.size()] + random() % 700u;
            for (size_t i = at; i < at + (random() % 2u == 0u ? 1u : 4u) && i < state.size() - 8u; ++i) {
                state[i] = std::array<uint8_t, 5>{0u, 1u, 0x7Fu, 0xFFu, static_cast<uint8_t>(random())}[random() % 5u];
            }
        }
        if (machine.LoadState(WithChecksum(state), error)) {
            ++loaded;
            machine.RunFrame(error);
            machine.RunFrame(error);
            unchanged &= machine.LoadState(good, error);
        } else {
            unchanged &= machine.SaveState(now, error) && now == good;
        }
    }
    t.Expect(unchanged && loaded > 10 && loaded < 150, "150 damaged states: " + std::to_string(loaded) + " load and run, the others change nothing");
}


void TestDamagedStates(TestContext& t) {
    const auto dir = MakeTempRoot() / "damaged-states";
    std::filesystem::create_directories(dir);
    const std::vector<uint8_t> most = {0xFFu, 0xFFu, 0xFFu, 0xFFu};
    std::string error;
    std::vector<uint8_t> rom = BuildSyntheticGbaRom();
    WriteLe32(rom, 0x00, 0xE2800001u); // ADD r0, r0, #1
    WriteLe32(rom, 0x04, EncodeBranchRelativeWords(-3));
    WriteFile(dir / "count.gba", rom);
    emugbds::ingba::Core gba;
    t.Expect(gba.Initialize(error) && gba.LoadRom(dir / "count.gba", error), "the GBA ROM loads");
    std::vector<uint8_t> state;
    gba.RunFrame(error);
    gba.SaveState(state, error);
    const uint32_t pc = gba.cpu().r[15];
    state[FindTag(state, "ARM_") + 4u + 60u] |= 3u;
    t.Expect(gba.LoadState(WithChecksum(state), error) && gba.cpu().r[15] == pc, "an ARM program goes on at a whole word");
    // EEPROM block FFFFFFFFh, being read: its end overflows to 0, which is inside any chip.
    ExpectRangeChecks(t, gba, {"ARM_", "APU_", "CRTC", "GBKP"}, {
        {"GBKP", 22, {0xFFu, 0xFFu, 0xFFu, 0xFFu, 0u, 0u, 0u, 0u}}, {"CRTC", 7, {8u}}, {"APU_", 4 + 32, most}});

    WriteFile(dir / "count.nds", BuildDualCpuNdsRom({0xE2800001u, EncodeBranchRelativeWords(-3)}, {EncodeBranchRelativeWords(-2)}));
    emugbds::inds::Core ds;
    if (!BootSyntheticDs(t, ds, dir / "count.nds")) {
        return;
    }
    // The secure area without one, a card block of 16 GiB, an ADPCM step past the table, a cache way past the fourth.
    ExpectRangeChecks(t, ds, {"ARM_", "CP15", "VRAM", "GX3D", "EN2D", "DSIO", "IPC_", "CARD", "SPI_", "WIFI", "SND_"}, {
        {"CARD", 49, {1u}}, {"CARD", 31, most}, {"SND_", 4 + 40, {89u}}, {"SND_", 4 + 20, {0u, 0u, 0u, 0x80u}}, {"VRAM", -5, {4u}}});
}


// Programs for both CPUs, addresses, icons and sizes come from the ROM's header, which may say anything.
void TestDamagedRoms(TestContext& t) {
    const auto dir = MakeTempRoot() / "damaged-roms";
    std::filesystem::create_directories(dir);
    const std::vector<uint8_t> good = BuildDualCpuNdsRom({0xE2800001u, EncodeBranchRelativeWords(-3)}, {EncodeBranchRelativeWords(-2)});
    std::mt19937 random(60);
    int started = 0;
    for (int round = 0; round < 60; ++round) {
        std::vector<uint8_t> rom = good;
        for (uint32_t change = random() % 3u + 1u; change != 0u; --change) {
            const size_t at = 0x0Cu + random() % 0x1F0u;
            rom[at] = std::array<uint8_t, 4>{0u, 0x80u, 0xFFu, static_cast<uint8_t>(random())}[random() % 4u];
        }
        rom.resize(random() % 4u == 0u ? 0x200u + random() % (rom.size() - 0x200u) : rom.size());
        WriteFile(dir / "x.nds", rom);
        emugbds::boot::CheckRom(dir / "x.nds", true);
        emugbds::inds::Core ds;
        std::string error;
        if (ds.Configure(std::nullopt, std::nullopt, std::nullopt, emugbds::core::DsBootMode::Direct, false, error) && ds.Initialize(error) &&
            ds.LoadPrimaryRom(dir / "x.nds", error)) {
            ++started;
            ds.RunFrame(error);
        } else {
            t.Expect(!error.empty(), "a refused ROM has a reason");
        }
    }
    t.Expect(started > 5, "60 damaged ROMs: " + std::to_string(started) + " start, the others are refused");
}


// Turns a GBA state without its checksum into the layout of version 12: 13 has one clock for the whole console, DMA that is
// under way, clock chips that games can set, and motion sensors.
void UndoGbaClock(std::vector<uint8_t>& state) {
    const auto at = [&state](size_t offset) { return state.begin() + static_cast<ptrdiff_t>(offset); };
    const auto replace = [&](size_t offset, size_t old_size, size_t new_size) {
        state.erase(at(offset), at(offset + old_size));
        state.insert(at(offset), new_size, uint8_t{0u});
    };
    uint64_t save = 0u;
    state.resize(state.size() - 4u); // the backgrounds of the last lines
    const size_t end = state.size() - 51u; // the frame counter and what follows it
    replace(end, 0u, 4u); // the rest of the last instruction
    replace(end - 5u, 1u, 3u); // DISPSTAT's flags
    const size_t chip = FindTag(state, "GBKP") + 30u;
    std::memcpy(&save, &state[chip], sizeof(save));
    replace(chip + 8u + static_cast<size_t>(save) + 2u, 8u, 1u); // gyro and tilt; the VRAM wait
    replace(FindTag(state, "GBKP") - 11u, 11u, 0u); // what a game set the clock to
    const size_t timers = FindTag(state, "GBMB") + 4u + 16u + 8u + 0x40000u + 8u + 0x8000u + 0x400u + 0x18000u + 0x400u + 0x400u + 3u + 2u + 1u + 2u + 1u;
    const size_t dma = timers + 3u * 8u + 16u;
    const size_t affine = dma + 16u + 16u + 8u + 1u + 4u;
    replace(affine + 2u, FindTag(state, "APU_") - (affine + 2u), 0u);
    replace(affine + 1u, 0u, 4u); // the time a finished DMA takes
    replace(timers + 3u * 8u, 16u, 16u); // a prescaler for each timer
    replace(timers, 0u, 1u); // DISPSTAT was written
    const size_t cpu = FindTag(state, "ARM_") + 4u + sizeof(emugbds::arm::CpuState);
    replace(cpu + 18u, 9u, 0u); // the cartridge's prefetcher
    uint32_t next = 0u;
    std::memcpy(&next, &state[cpu], sizeof(next));
    next -= 8u; // an ARM program; the next opcode to run, not to fetch
    std::memcpy(&state[cpu], &next, sizeof(next));
}


// `state` without its checksum and without what version 21 added to the DS: the solar sensor's ports in Slot-2, and the infrared
// packets (none here).
std::vector<uint8_t> WithoutVersion21(std::vector<uint8_t> state) {
    state.resize(state.size() - 8u);
    for (const auto& [tag, size] : {std::pair<const char*, ptrdiff_t>{"SL2G", 9}, {"CDIR", 20}}) {
        if (const size_t at = FindTag(state, tag); at < state.size()) {
            state.erase(state.begin() + static_cast<ptrdiff_t>(at), state.begin() + static_cast<ptrdiff_t>(at) + size);
        }
    }
    return state;
}


// `state` without its checksum and without what version 15 added: the DS clock's interrupts and how its save chip answers while
// busy, or the GBA's serial port.
std::vector<uint8_t> WithoutVersion15(std::vector<uint8_t> state) {
    const auto erase = [&state](size_t end, ptrdiff_t size) {
        state.erase(state.begin() + static_cast<ptrdiff_t>(end) - size, state.begin() + static_cast<ptrdiff_t>(end));
    };
    state = WithoutVersion21(std::move(state));
    if (FindTag(state, "SPI_") < state.size()) {
        if (const size_t sl2 = FindTag(state, "SL2A"); sl2 < state.size()) {
            erase(sl2 + 19u, 19); // version 19: SL2A tag + Slot-2 accessory state + empty expansion RAM length
        }
        erase(FindTag(state, "WIFI"), 19);
        erase(FindTag(state, "SPI_") - 32u, 2);
    } else {
        erase(FindTag(state, "APU_"), 8);
    }
    return state;
}


// `state` without its checksum and without what version 12 added: which BIOS files it needs, and the DS microphone's noise.
std::vector<uint8_t> WithoutBiosIds(std::vector<uint8_t> state) {
    const auto erase = [&state](size_t at, ptrdiff_t size) { state.erase(state.begin() + static_cast<ptrdiff_t>(at), state.begin() + static_cast<ptrdiff_t>(at) + size); };
    state = WithoutVersion15(std::move(state));
    if (FindTag(state, "SPI_") < state.size()) {
        state.resize(state.size() - 16u);
        { // version 13: the windows of both engines, how far cartridge, SPI bus, divider and square root are
            erase(FindTag(state, "DSIO") - 2u, 2);
            const auto engine_b = std::find_end(state.begin(), state.end(), "EN2D", "EN2D" + 4);
            erase(static_cast<size_t>(engine_b - state.begin()) - 2u, 2);
            erase(FindTag(state, "WIFI") - 9u, 9); // version 14: what the clock was set to, and the save chip's write
            erase(FindTag(state, "SPI_") - 32u, 32);
            erase(FindTag(state, "SPI_") + 39u, 17);
            erase(FindTag(state, "GBKP") - 16u, 16);
        }
        erase(FindTag(state, "SPI_") + 37u, 2);
        return state;
    }
    UndoGbaClock(state);
    uint64_t save = 0u;
    const size_t chip = FindTag(state, "GBKP") + 30u;
    std::memcpy(&save, &state[chip], sizeof(save));
    erase(chip + 8u + static_cast<size_t>(save) + 4u, 8); // behind the solar sensor, the VRAM wait and "from a file"
    return state;
}


// The same state as version 8 wrote it: without the contents of the DS card's and the GBA cartridge's save chips.
std::vector<uint8_t> WithoutSaves(std::vector<uint8_t> state) {
    const auto erase = [&state](const char* tag, size_t behind_tag, size_t extra) {
        const auto at = state.begin() + static_cast<ptrdiff_t>(FindTag(state, tag) + behind_tag);
        if (at < state.end()) {
            uint64_t size = 0u;
            std::memcpy(&size, &*at, sizeof(size));
            state.erase(at, at + static_cast<ptrdiff_t>(sizeof(size) + size + extra));
        }
    };
    state = WithoutBiosIds(std::move(state));
    if (FindTag(state, "DBKP") < state.size()) {
        erase("DBKP", 19u, 9u); // the chip's type follows its contents
    }
    erase("GBKP", 30u, FindTag(state, "GBMB") < state.size() ? 4u : 0u); // the GBA's solar sensor, VRAM wait and BIOS came later still
    return Relabel(std::move(state), 8u);
}


// In-game saves and save states. The "game" here is the way Pokemon Black saves: it erases a block ahead of time,
// remembers that, and later only programs it. FLASH programming clears bits, so the block must still be blank.
void TestStatesAndSaves(TestContext& t) {
    using emugbds::core::ListVault;
    const auto dir = MakeTempRoot() / "states-and-saves";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const uint32_t spin = EncodeBranchRelativeWords(-2);
    const auto save = dir / "game.sav";
    const auto slot2_save = dir / "cart.sav";
    WriteFile(dir / "game.nds", BuildDualCpuNdsRom({spin}, {spin}));
    std::vector<uint8_t> cart = BuildSyntheticGbaRom();
    std::memcpy(cart.data() + 0x400u, "SRAM_V113", 9u);
    WriteFile(dir / "cart.gba", cart);
    WriteFile(save, std::vector<uint8_t>(0x40000u, 0xFFu));
    WriteFile(slot2_save, std::vector<uint8_t>(0x8000u, 0x10u));

    std::string error;
    const auto boot = [&](emugbds::inds::Core& core, bool in_memory) {
        core.set_save_in_memory(in_memory);
        core.set_slot2_save_in_memory(in_memory);
        return core.Configure(std::nullopt, std::nullopt, std::nullopt, emugbds::core::DsBootMode::Direct, false, error) &&
            core.Initialize(error) && core.LoadSlot2Rom(dir / "cart.gba", error) && core.LoadPrimaryRom(dir / "game.nds", error);
    };
    // The core shows its memory read-only; these stand in for the game's own accesses.
    const auto ds_card = [](emugbds::inds::Core& core) -> emugbds::inds::Backup& { return const_cast<emugbds::inds::MemoryBus&>(core.memory()).io().card().backup(); };
    const auto cartridge = [](emugbds::inds::Core& core) -> emugbds::ingba::Backup& { return const_cast<emugbds::inds::MemoryBus&>(core.memory()).slot2_backup(); };
    const auto send = [&](emugbds::inds::Core& core, std::initializer_list<uint8_t> bytes) {
        auto& chip = ds_card(core);
        chip.Transfer(0x06u); // WREN
        chip.Deselect();
        for (const uint8_t byte : bytes) {
            chip.Transfer(byte);
        }
        chip.Deselect();
    };
    const auto erase = [&](emugbds::inds::Core& core) { send(core, {0xD8u, 1u, 0u, 0u}); };
    const auto program = [&](emugbds::inds::Core& core, uint8_t value) { send(core, {0x02u, 1u, 0u, 0u, value}); };
    const auto chip = [](emugbds::inds::Core& core) { return core.memory().io().card().backup().data().at(0x10000u); };
    const auto disk = [&](const std::filesystem::path& path, size_t at) {
        std::vector<uint8_t> bytes;
        return emugbds::core::ReadWholeFile(path, bytes, error) ? bytes.at(at) : uint8_t{0u};
    };
    const auto backup = [&](int number) { return save.parent_path() / "game.sav.vault" / ("previous-" + std::to_string(number) + ".sav"); };

    std::vector<uint8_t> state;
    {
        emugbds::inds::Core core;
        t.Expect(boot(core, false) && core.RunFrame(error), "a DS game with a FLASH card and a GBA cartridge runs: " + error);
        erase(core);
        t.Expect(core.SaveState(state, error), "a state while the next block is erased");
        program(core, 0xA5u);
        cartridge(core).Write8(0u, 0x22u);

        // The save of 0xA5 is still waiting for its quiet second. Loading must not lose it.
        t.Expect(core.LoadState(state, error) && chip(core) == 0xFFu && core.memory().slot2_backup().data()[0] == 0x10u,
            "the state brings back the chips it was made with");
        t.Expect(disk(save, 0x10000u) == 0xA5u && disk(slot2_save, 0u) == 0x22u, "and the newer saves went to their files first");
        const size_t kept = ListVault(save).size();
        for (int i = 0; i < 100; ++i) {
            core.RunFrame(error);
        }
        t.Expect(core.FlushSave(error) && disk(save, 0x10000u) == 0xA5u && disk(slot2_save, 0u) == 0x22u && ListVault(save).size() == kept,
            "playing on without saving leaves the files alone");
        program(core, 0x5Au);
        t.Expect(chip(core) == 0x5Au, "programming the block works as it did the first time");
        t.Expect(core.FlushSave(error) && disk(save, 0x10000u) == 0x5Au && disk(backup(1), 0x10000u) == 0xA5u,
            "the game's save is written, and the one it replaces is the newest backup");
        t.Expect(disk(slot2_save, 0u) == 0x22u, "the other cartridge, which did not save, keeps its file");
        cartridge(core).Write8(0u, 0x33u);
        t.Expect(core.FlushSave(error) && disk(slot2_save, 0u) == 0x33u && disk(dir / "cart.sav.vault" / "previous-1.sav", 0u) == 0x22u,
            "and gets its own backup when it does");
        program(core, 0x50u);
        t.Expect(core.FlushSave(error) && disk(backup(1), 0x10000u) == 0xA5u, "later saves of the same run make no more backups");

        for (uint8_t i = 1u; i <= 3u; ++i) {
            t.Expect(core.LoadState(state, error), "load again");
            program(core, i);
            t.Expect(core.FlushSave(error) && disk(save, 0x10000u) == i && disk(backup(1), 0x10000u) == (i == 1u ? 0x50u : i - 1u),
                "every return keeps the save it replaces");
        }
        std::vector<uint8_t> now;
        const size_t before = ListVault(save).size();
        t.Expect(core.SaveState(now, error) && core.LoadState(now, error) && !core.memory().io().card().backup().file().rewound(),
            "a state with the save that is in the file rewinds nothing");
        program(core, 0u);
        t.Expect(core.FlushSave(error) && ListVault(save).size() == before, "so it needs no backup");

        // A state of an earlier build does not touch the chips; nobody knows whether they fit, so the file is kept too.
        program(core, 0u);
        const std::vector<uint8_t> old = WithoutSaves(state);
        t.Expect(!emugbds::core::StateStream::HasSaves(old) && emugbds::core::StateStream::HasSaves(state) &&
            core.LoadState(old, error) && chip(core) == 0u, "a state without saves loads and leaves the chips as they are: " + error);
        std::vector<uint8_t> again;
        t.Expect(core.SaveState(again, error) && !emugbds::core::StateStream::HasSaves(again) && core.LoadState(again, error) &&
            core.SaveState(again, error) && !emugbds::core::StateStream::HasSaves(again), "states made from there still say so: " + error);
        erase(core);
        program(core, 0x77u);
        t.Expect(core.FlushSave(error) && disk(save, 0x10000u) == 0x77u && disk(backup(1), 0x10000u) == 0u, "the save it may not fit is a backup");

        // Refused states change nothing, chips included.
        const size_t card = FindTag(state, "DBKP");
        for (const size_t at : {card + 19u + 8u + 0x40000u, card + 19u}) { // the address width, the size
            std::vector<uint8_t> bad = state;
            bad[at] ^= 0x04u;
            t.Expect(!core.LoadState(WithChecksum(bad), error) && chip(core) == 0x77u && !core.memory().io().card().backup().file().rewound(),
                "a state with an impossible chip is refused: " + error);
        }
    }

    // The backup cannot be made: the newer save stays, and the game's own is still unsaved (and can be rescued).
    const auto vault = dir / "game.sav.vault";
    std::filesystem::rename(vault, dir / "vault-aside");
    WriteFile(vault, {1u});
    {
        emugbds::inds::Core core;
        t.Expect(boot(core, false) && chip(core) == 0x77u && core.LoadState(state, error), "load with the vault blocked");
        program(core, 0x44u);
        const auto& file = core.memory().io().card().backup().file();
        t.Expect(!core.FlushSave(error) && file.dirty() && file.write_failed() && error.find("could not be copied") != std::string::npos &&
            disk(save, 0x10000u) == 0x77u, "without a backup the newer save is not replaced");
        t.Expect(!core.LoadState(state, error) && error.find("last save") != std::string::npos && chip(core) == 0x44u,
            "and another state is refused while the save has no file");
        std::filesystem::remove(vault);
        t.Expect(core.FlushSave(error) && !file.dirty() && disk(save, 0x10000u) == 0x44u && disk(backup(1), 0x10000u) == 0x77u,
            "once the vault works again both are kept");
    }

    // A window that does not own the saves goes back in memory only.
    {
        emugbds::inds::Core core;
        t.Expect(boot(core, true), "a second window");
        program(core, 0x40u);
        t.Expect(core.LoadState(state, error) && chip(core) == 0xFFu && !core.memory().io().card().backup().file().rewound(), "loads a state");
        program(core, 0x11u);
        cartridge(core).Write8(0u, 0x99u);
        t.Expect(chip(core) == 0x11u && core.FlushSave(error) && disk(save, 0x10000u) == 0x44u && disk(slot2_save, 0u) == 0x33u &&
            ListVault(save).size() == 1u, "and leaves the files and backups alone");
    }

    // The GBA core, with a chip that has no command sequence at all.
    {
        emugbds::ingba::Core gba;
        auto& gba_chip = const_cast<emugbds::ingba::Backup&>(gba.bus().backup());
        t.Expect(gba.Initialize(error) && gba.LoadRom(dir / "cart.gba", error) && gba.RunFrame(error) && gba.SaveState(state, error), "a GBA state");
        gba_chip.Write8(0u, 0x55u);
        t.Expect(gba.LoadState(state, error) && gba.bus().backup().data()[0] == 0x33u && disk(slot2_save, 0u) == 0x55u,
            "a GBA state brings its save back too, and the newer one is in the file");
        gba_chip.Write8(0u, 0x66u);
        t.Expect(gba.FlushSave(error) && disk(slot2_save, 0u) == 0x66u && disk(dir / "cart.sav.vault" / "previous-1.sav", 0u) == 0x55u,
            "until the GBA game saves, which keeps it as a backup");
        t.Expect(gba.LoadState(WithoutSaves(state), error) && gba.bus().backup().data()[0] == 0x66u, "an older GBA state leaves the save as it is: " + error);
        std::vector<uint8_t> again;
        t.Expect(gba.SaveState(again, error) && !emugbds::core::StateStream::HasSaves(again) && gba.Reset(error) && gba.SaveState(again, error) &&
            emugbds::core::StateStream::HasSaves(again), "a state made from there says so, until the console starts again");
        std::vector<uint8_t> bad = state;
        bad[FindTag(state, "GBKP") + 31u] ^= 0x01u; // 100h bytes more
        t.Expect(!gba.LoadState(WithChecksum(bad), error) && gba.bus().backup().data().size() == 0x8000u, "a wrong size is refused");
    }
    std::filesystem::remove_all(dir);
}


// A second window with firmware and Slot-2 saves in memory loads existing saves and never creates or changes them.
// A GBA state of a game without a save as 0.4.0 (version 6), 0.5.x (version 7) and builds before 0.6.0 wrote it.
std::vector<uint8_t> OlderGbaState(const std::vector<uint8_t>& current, uint32_t version) {
    std::vector<uint8_t> state = WithoutBiosIds(current);
    const auto erase = [&](size_t offset, size_t size) {
        state.erase(state.begin() + static_cast<ptrdiff_t>(offset), state.begin() + static_cast<ptrdiff_t>(offset + size));
    };
    if (version == 11u) {
        return Relabel(std::move(state), version);
    }
    const size_t chip = FindTag(state, "GBKP") + 30u;
    erase(chip + 11u, 1u); // which BIOS it was
    if (version == 10u) {
        return Relabel(std::move(state), version);
    }
    erase(chip + 8u, 3u); // solar sensor, VRAM wait
    if (version == 9u) {
        return Relabel(std::move(state), version);
    }
    erase(chip, 8u); // the save memory (this game has none, so only its size)
    if (version == 8u) {
        return Relabel(std::move(state), version);
    }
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
    state[kCpu + 69u] = 0xCCu; // padding was whatever the stack had
    return Relabel(std::move(state), version);
}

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

    for (const uint32_t version : {6u, 7u, 8u, 9u, 10u, 11u}) {
        const std::string name = "a version " + std::to_string(version) + " GBA state ";
        t.Expect(core.LoadState(OlderGbaState(current, version), error) && core.cpu().r[0] == saved, name + "loads: " + error);
        t.Expect(core.RunFrame(error) && core.cpu().r[0] - saved + 2u >= frame && core.cpu().r[0] - saved <= frame + 2u, name + "runs on");
        std::vector<uint8_t> again;
        std::vector<uint8_t> resaved;
        t.Expect(core.LoadState(OlderGbaState(current, version), error) && core.SaveState(again, error) && core.LoadState(again, error) &&
            core.SaveState(resaved, error) && again == resaved && again[16u + 69u] == 0u, name + "saves in the current layout");
    }
}

// Version 14, the last one without the DS clock's interrupts and the GBA's serial port. A program may have set both up already,
// and read back whatever it had written.
void TestVersion14States(TestContext& t) {
    const auto dir = MakeTempRoot() / "version-14";
    std::string error;
    {
        WriteFile(dir / "spin.gba", BuildProgramGbaRom({EncodeBranchRelativeWords(-2)}));
        emugbds::ingba::Core core;
        t.Expect(core.Initialize(error) && core.LoadRom(dir / "spin.gba", error) && core.RunFrame(error), "a GBA program");
        auto& bus = const_cast<emugbds::ingba::MemoryBus&>(core.bus());
        std::vector<uint8_t> state;
        core.SaveState(state, error);
        state = WithoutVersion15(state);
        const size_t io = FindTag(state, "GBMB") + 4u + 16u + 8u + 0x40000u + 8u + 0x8000u + 0x400u + 0x18000u + 0x400u;
        const auto poke = [&](size_t offset, uint16_t value) { std::memcpy(&state[io + offset], &value, sizeof(value)); };
        poke(0x120u, 0x1234u);
        poke(0x128u, 0xFFFFu); // UART mode, everything set
        poke(0x134u, 0x3FFFu);
        poke(0x150u, 0x5678u);
        t.Expect(core.LoadState(Relabel(state, 14u), error), "a version 14 GBA state loads: " + error);
        t.Expect(bus.Read16(0x04000120u) == 0u && bus.Read16(0x04000128u) == 0x7FAFu && bus.Read16(0x04000134u) == 0x01FFu &&
            bus.Read16(0x04000150u) == 0u, "its serial registers read as the port has them now");
        poke(0x128u, 0x5081u); // a transfer the old port never ended
        t.Expect(core.LoadState(Relabel(state, 14u), error) && core.RunFrame(error) && (bus.Read16(0x04000128u) & 0x80u) == 0u, "a transfer in it ends");
    }
    {
        WriteFile(dir / "spin.nds", BuildDualCpuNdsRom({EncodeBranchRelativeWords(-2)}, {EncodeBranchRelativeWords(-2)}));
        emugbds::inds::Core core;
        if (!BootSyntheticDs(t, core, dir / "spin.nds")) {
            return;
        }
        std::vector<uint8_t> state;
        std::vector<uint8_t> again;
        t.Expect(core.RunFrame(error) && core.SaveState(state, error) && core.LoadState(Relabel(WithoutVersion15(state), 14u), error) &&
            core.SaveState(again, error) && again == state, "a version 14 DS state loads, and saves in the current layout: " + error);
        t.Expect(core.LoadState(Relabel(WithoutVersion21(state), 20u), error) && core.SaveState(again, error) && again == state,
            "and so does a version 20 one: " + error);
        for (uint32_t version : {21u, 22u}) {
            t.Expect(core.LoadState(Relabel({state.begin(), state.end() - 8}, version), error) &&
                core.SaveState(again, error) && again == state, "the version " + std::to_string(version) + " DS state loads: " + error);
        }
    }
}


// Fills the stack the next call builds its structs on.
#if defined(_MSC_VER)
__declspec(noinline)
#else
__attribute__((noinline))
#endif
void SmearStack(uint8_t value) {
    volatile uint8_t bytes[0x8000];
    for (volatile uint8_t& byte : bytes) {
        byte = value;
    }
}


// Two machines that did the same have the same state, whatever was in their memory before (polygons ended in 3 bytes nobody set).
void TestSameRunSameState(TestContext& t) {
    using emugbds::inds::Core;
    const auto dir = MakeTempRoot() / "same-state";
    WriteFile(dir / "x.nds", BuildDualCpuNdsRom({0xE2800001u, EncodeBranchRelativeWords(-3)}, {EncodeBranchRelativeWords(-2)}));
    std::string error;
    const auto play = [&](Core& core, uint8_t leftovers) { // a frame with a triangle in it, and an unfinished command
        auto& gpu = const_cast<emugbds::inds::MemoryBus&>(core.memory()).gpu3d();
        for (const auto& [command, value] : std::initializer_list<std::pair<uint32_t, uint32_t>>{{0x29u, 0x001F00C0u}, {0x2Au, 0x00ABCDEFu},
                 {0x2Bu, 0x1234u}, {0x40u, 0u}, {0x23u, 0u}, {0x23u, 0u}, {0x23u, 0x0800u}, {0x23u, 0u}, {0x23u, 0x08000000u}, {0x23u, 0u}, {0x50u, 0u}, {0x15u, 0u}}) {
            SmearStack(leftovers);
            gpu.WriteWord(0x04000400u + command * 4u, value, 0xFFFFFFFFu);
        }
        SmearStack(leftovers);
        t.Expect(core.RunFrame(error), "a DS frame runs");
    };
    std::array<std::vector<uint8_t>, 2> halfway;
    std::array<std::vector<uint8_t>, 2> end;
    for (size_t run = 0u; run < 2u; ++run) {
        const uint8_t leftovers = run == 0u ? 0x55u : 0xAAu;
        const std::unique_ptr<void, void (*)(void*)> memory(::operator new(sizeof(Core), std::align_val_t{alignof(Core)}),
            [](void* p) { ::operator delete(p, std::align_val_t{alignof(Core)}); });
        std::memset(memory.get(), leftovers, sizeof(Core));
        const std::unique_ptr<Core, void (*)(Core*)> core(new (memory.get()) Core, [](Core* c) { c->~Core(); });
        if (!BootSyntheticDs(t, *core, dir / "x.nds")) {
            return;
        }
        play(*core, leftovers);
        t.Expect(core->SaveState(halfway[run], error), "a state halfway");
        play(*core, leftovers);
        t.Expect(core->SaveState(end[run], error), "a state at the end");
    }
    t.Expect(halfway[0] == halfway[1] && end[0] == end[1], "equal runs have equal states, to the byte");

    Core resumed;
    std::vector<uint8_t> state;
    t.Expect(BootSyntheticDs(t, resumed, dir / "x.nds") && resumed.LoadState(halfway[0], error), "the state loads: " + error);
    play(resumed, 0x33u);
    t.Expect(resumed.SaveState(state, error) && state == end[0], "going on from a state ends in the same one");

    // An older file still has the leftovers: it loads, and they are gone when it is saved again.
    std::vector<uint8_t> old = WithoutBiosIds(halfway[0]);
    const std::array<uint8_t, 8> texture = {0xEFu, 0xCDu, 0xABu, 0x00u, 0x34u, 0x12u, 0x00u, 0x00u}; // TEXIMAGE_PARAM, PLTT_BASE
    const auto polygon = std::find_end(old.begin(), old.end(), texture.begin(), texture.end());
    t.Expect(old.end() - polygon > 28 && std::all_of(polygon + 24, polygon + 28, [](uint8_t byte) { return byte == 0u; }), "the triangle is in the state");
    if (old.end() - polygon > 28) {
        std::fill(polygon + 25, polygon + 28, uint8_t{0xCCu});
        t.Expect(resumed.LoadState(Relabel(old, 9u), error) && resumed.SaveState(state, error) && state == halfway[0],
            "a version 9 state with leftovers loads and saves clean: " + error);
    }
}

// A BIOS function only goes on in the BIOS it began in, so a state says which file that was. Older ones are judged by where the CPU is.
void TestStatesNeedTheirBios(TestContext& t) {
    const auto dir = MakeTempRoot() / "state-bios";
    std::string error;
    std::vector<uint8_t> state;
    std::vector<uint8_t> before;
    std::vector<uint8_t> after;
    const std::vector<uint32_t> versions = {6u, 7u, 8u, 9u, 10u, 11u};

    // GBA: this BIOS starts the ROM, which counts. The supervisor stack is where a console's keeps the caller of a function.
    std::vector<uint8_t> rom = BuildSyntheticGbaRom();
    WriteLe32(rom, 0x00, 0xE2800001u); // ADD r0, r0, #1
    WriteLe32(rom, 0x04, EncodeBranchRelativeWords(-3));
    WriteFile(dir / "count.gba", rom);
    std::vector<uint8_t> bios(kGbaBiosSize, 0u);
    WriteLe32(bios, 0x00, 0xE3A0F302u); // MOV pc, #8000000h
    WriteFile(dir / "gba.bin", bios);
    bios[0x3000] = 1u;
    WriteFile(dir / "gba-other.bin", bios);
    const auto gba = [&](const char* file) {
        auto core = std::make_unique<emugbds::ingba::Core>();
        t.Expect(core->Initialize(error) && (file == nullptr || core->LoadBios(dir / file, error)) && core->LoadRom(dir / "count.gba", error) &&
            core->RunFrame(error), "the GBA game runs: " + error);
        return core;
    };
    const auto with_file = gba("gba.bin");
    const auto without = gba(nullptr);
    const auto other = gba("gba-other.bin");
    t.Expect(with_file->bus().HasBios() && with_file->SaveState(state, error), "a state made with a BIOS file");
    t.Expect(without->LoadState(state, error) && !without->bus().HasBios() && without->RunFrame(error) && other->LoadState(state, error),
        "outside the BIOS it goes on without the file and with another: " + error);
    std::vector<uint8_t> in_call = state;
    const std::array<uint8_t, 4> caller = {0xD4u, 0x7Fu, 0x00u, 0x03u}; // 3007FD4h: r11, r12 and r14 are on the stack
    std::copy(caller.begin(), caller.end(), in_call.begin() + static_cast<ptrdiff_t>(FindTag(in_call, "ARM_") + 4u + 13u * 4u)); // still in supervisor mode
    in_call = WithChecksum(in_call);
    t.Expect(with_file->LoadState(in_call, error) && with_file->bus().HasBios(), "a state in an interrupt during a BIOS function loads with its file: " + error);
    for (emugbds::ingba::Core* core : {without.get(), other.get()}) {
        t.Expect(core->SaveState(before, error) && !core->LoadState(in_call, error) && error.find("BIOS file") != std::string::npos &&
            core->SaveState(after, error) && before == after, "without it, or with another, the state is refused and the game goes on");
    }
    for (const uint32_t version : versions) {
        const std::string name = "a version " + std::to_string(version) + " state ";
        t.Expect(!without->LoadState(OlderGbaState(in_call, version), error) && error.find("BIOS file") != std::string::npos, name + "in a BIOS function needs a file");
        t.Expect(with_file->LoadState(OlderGbaState(in_call, version), error) && with_file->bus().HasBios(), name + "gets it: " + error);
        t.Expect(without->LoadState(OlderGbaState(state, version), error) && without->RunFrame(error), name + "outside needs none: " + error);
    }

    // The built-in BIOS waits for V-Blank its own way, which no file knows.
    WriteLe32(rom, 0x00, EncodeSwi(0x05u));
    WriteLe32(rom, 0x04, EncodeBranchRelativeWords(-3));
    WriteFile(dir / "count.gba", rom);
    const auto waits = gba(nullptr);
    const auto has_file = gba("gba.bin");
    t.Expect(waits->SaveState(state, error), "a state that waits in the built-in BIOS");
    for (const uint32_t version : {7u, 10u, 11u}) {
        t.Expect(has_file->Reset(error) && has_file->LoadState(OlderGbaState(state, version), error) && !has_file->bus().HasBios() && has_file->RunFrame(error),
            "goes on in it although there is a file by now, version " + std::to_string(version) + ": " + error);
    }

    // DS: the ARM7 halts through its BIOS, at different places in the two.
    WriteFile(dir / "halt.nds", BuildDualCpuNdsRom({EncodeBranchRelativeWords(-2)}, {EncodeSwi(0x06u), EncodeBranchRelativeWords(-3)}));
    std::vector<uint8_t> bios7(0x4000u, 0u);
    WriteLe32(bios7, 0x08u, EncodeBranchRelativeWords((0x300 - 0x10) / 4));
    WriteLe32(bios7, 0x300u, EncodeBranchRelativeWords(-2));
    WriteFile(dir / "7.bin", bios7);
    WriteFile(dir / "9.bin", std::vector<uint8_t>(0x1000u, 0u));
    bios7[0x3000] = 1u;
    WriteFile(dir / "7-other.bin", bios7);
    const auto ds = [&](const char* file7) {
        auto core = std::make_unique<emugbds::inds::Core>();
        using Path = std::optional<std::filesystem::path>;
        t.Expect(core->Configure(file7 != nullptr ? Path(dir / file7) : Path(), file7 != nullptr ? Path(dir / "9.bin") : Path(), std::nullopt,
            emugbds::core::DsBootMode::Direct, false, error) && core->Initialize(error) && core->LoadPrimaryRom(dir / "halt.nds", error) && core->RunFrame(error),
            "the DS game runs: " + error);
        return core;
    };
    const auto files = ds("7.bin");
    const auto built_in = ds(nullptr);
    const auto other7 = ds("7-other.bin");
    const auto old = [](const std::vector<uint8_t>& from) { return Relabel(WithoutBiosIds(from), 11u); };
    std::vector<uint8_t> from_files;
    std::vector<uint8_t> from_built_in;
    t.Expect(files->arm7_cpu().state().r[15] >= 0x300u && files->arm7_cpu().state().r[15] < 0x310u && files->SaveState(from_files, error) &&
        built_in->arm7_cpu().state().r[15] < 0x204u && built_in->SaveState(from_built_in, error), "both halt in their BIOS");
    for (emugbds::inds::Core* core : {built_in.get(), other7.get()}) {
        t.Expect(core->SaveState(before, error) && !core->LoadState(from_files, error) && error.find("DS BIOS files") != std::string::npos &&
            core->SaveState(after, error) && before == after, "a DS state is refused without the files it was made with, and nothing changes");
    }
    t.Expect(!built_in->LoadState(old(from_files), error) && error.find("DS BIOS files") != std::string::npos, "so is an older one that waits in them");
    t.Expect(files->LoadState(old(from_files), error) && files->memory().HasBios7(), "which loads with them: " + error);
    for (const auto& data : {from_built_in, old(from_built_in)}) {
        t.Expect(files->LoadState(data, error) && !files->memory().HasBios7() && files->RunFrame(error) && built_in->LoadState(from_built_in, error) &&
            built_in->RunFrame(error) && files->arm7_cpu().state().r[15] == built_in->arm7_cpu().state().r[15], "a state of the built-in BIOS stays in it: " + error);
        t.Expect(files->SaveState(after, error) && built_in->LoadState(after, error), "and so does one made from there");
        t.Expect(files->Reset(error) && files->memory().HasBios7() && files->memory().HasBios9(), "until the console starts again");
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

    t.Expect(parse("5-9 sun 30\n8-20 sun 100\n", script) && script.InputAt(4).sunlight == 0u && script.InputAt(5).sunlight == 30u &&
        script.InputAt(8).sunlight == 100u && script.InputAt(21).sunlight == 0u, "sun shines on its frames only, and the later line wins: " + error);

    t.Expect(parse("5-9 tilt -100 40\n", script) && script.InputAt(5).motion_x == -100 && script.InputAt(9).motion_y == 40 &&
        script.InputAt(10).motion_x == 0, "tilt leans the console on its frames only: " + error);

    t.Expect(parse("5 up\n10 loop 4\n11 a\n", script), "a loop is read");
    t.Expect(keys(5) != 0u && keys(11) != 0u && keys(12) == 0u && keys(15) != 0u && keys(4011) != 0u && keys(4012) == 0u,
        "the input from the loop's frame on repeats for ever");

    for (const char* bad : {"", "# nothing\n", "0 a", "5-4 a", "5+0 a", "x a", "5", "5 jump", "5/2 a", "5-9/0 a", "5 touch 256 0", "5 touch 1",
                            "5 shot", "5 shot ../x", "5 shot a b", "5-9 save x", "5 loop 0", "5 loop 2\n6 loop 2", "99999999999999999999 a",
                            "1-18446744073709551615 a", "5 reset now", "5 sun", "5 sun 101", "5 sun x", "5 sun 1 2", "5 tilt 1", "5 tilt 101 0", "5 tilt 0 -101"}) {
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

void TestGbRuntime(TestContext& t) {
    using namespace emugbds;
    const auto dir = MakeTempRoot() / "gb-runtime";
    const auto rom = dir / "test.gb";
    WriteFile(rom, BuildSyntheticGbRom());
    runtime::BootConfig config;
    config.gb_rom_path = rom;
    std::string error;
    auto gb = std::make_unique<cores::InHouseGbCoreAdapter>();
    auto* adapter = gb.get();
    runtime::RuntimeKernel kernel(nullptr, nullptr, std::move(gb));
    t.Expect(kernel.Boot(config, error) && kernel.active_mode() == core::EmuMode::GB, "GB runtime boots: " + error);
    if (kernel.state() != runtime::RuntimeState::Running) return;
    runtime::InputSnapshot input;
    input.gba_press_mask = input::GbaKeyMask(input::GbaKey::Right) | input::GbaKeyMask(input::GbaKey::A);
    t.Expect(kernel.InjectInput(input, error), "GB accepts shared input masks");
    // With neither group selected, pressed keys still read high.
    t.Expect((adapter->core().bus().Read8(0xFF00) & 1) == 1, "unselected joypad groups read high");
    auto& bus = const_cast<ingb::MemoryBus&>(adapter->core().bus());
    bus.Write8(0xFF00, 0x20);
    t.Expect((bus.Read8(0xFF00) & 1) == 0, "Right maps to the directional group");
    bus.Write8(0xFF00, 0x10);
    t.Expect((bus.Read8(0xFF00) & 1) == 0, "A maps to the button group");
    input.gba_release_mask = input.gba_press_mask; input.gba_press_mask = 0;
    t.Expect(kernel.InjectInput(input, error) && (bus.Read8(0xFF00) & 15) == 15, "GB releases held buttons");
    runtime::TickResult tick;
    t.Expect(kernel.Tick(tick, error), "GB frame advances: " + error);
    t.Expect(tick.output.video && tick.output.video->width == 160 && tick.output.video->height == 144 &&
        tick.output.video->pixels, "GB exposes 160 by 144 pixels");
    t.Expect(tick.output.audio && tick.output.audio->sample_rate == 32768 && tick.output.audio->channels == 2 &&
        tick.output.audio->sample_count > 0 && tick.output.audio->sample_count % 2 == 0, "GB exposes stereo audio");
    std::vector<uint8_t> state, expected, actual;
    t.Expect(adapter->SaveState(state, error) && kernel.Tick(tick, error) && adapter->SaveState(expected, error) &&
        adapter->LoadState(state, error) && kernel.Tick(tick, error) && adapter->SaveState(actual, error) && actual == expected,
        "GB save state replays the same frame: " + error);
    kernel.Shutdown();
    t.Expect(!adapter->IsRunning(), "GB shutdown releases the console");
    std::filesystem::remove_all(dir);
}

// A state load and a new 3D scale both replace the buffer the last picture was in, with no frame between them and the next poll.
void TestPictureStaysCurrent(TestContext& t) {
    const auto dir = MakeTempRoot() / "runtime-picture";
    std::vector<uint8_t> rom(0x8000u, 0u);
    rom[0x100] = 0x18; rom[0x101] = 0xFE; rom[0x146] = 3; rom[0x14B] = 0x33; // JR to itself, made for the Super Game Boy
    WriteFile(dir / "sgb.gb", rom);
    WriteFile(dir / "game.nds", BuildSyntheticNdsRom());
    std::string error;
    runtime::TickResult tick;
    runtime::OutputBundle output;
    runtime::VideoFrame now;

    auto gb = std::make_unique<cores::InHouseGbCoreAdapter>();
    auto* const gb_raw = gb.get();
    runtime::RuntimeKernel gb_kernel(nullptr, nullptr, std::move(gb));
    runtime::BootConfig config;
    config.gb_rom_path = dir / "sgb.gb";
    std::vector<uint8_t> state;
    t.Expect(gb_kernel.Boot(config, error) && gb_kernel.Tick(tick, error) && gb_raw->core().bus().sgb() != nullptr &&
        gb_raw->SaveState(state, error) && gb_raw->LoadState(state, error), "a Super Game Boy state loads: " + error);
    t.Expect(gb_kernel.PollOutputs(output) && output.video && gb_raw->GetVideoFrame(now) && output.video->pixels == now.pixels,
        "after a state load the picture is the loaded console's");

    auto ds = std::make_unique<cores::InHouseDsCoreAdapter>();
    auto* const ds_raw = ds.get();
    runtime::RuntimeKernel ds_kernel(std::move(ds), nullptr);
    config = {};
    config.nds_rom_path = dir / "game.nds";
    config.ds_3d_scale = 2;
    config.save_in_memory = config.firmware_save_in_memory = true;
    t.Expect(ds_kernel.Boot(config, error) && ds_kernel.Tick(tick, error), "a DS game runs at twice the 3D size: " + error);
    ds_raw->SetVideoOptions(4, false);
    t.Expect(ds_kernel.PollOutputs(output) && output.video && output.video->width == 1024u && ds_raw->GetVideoFrame(now) &&
        output.video->pixels == now.pixels, "a new 3D scale shows while the game is paused");
    gb_kernel.Shutdown();
    ds_kernel.Shutdown();
    std::filesystem::remove_all(dir);
}

} // namespace

std::vector<NamedTest> RuntimeTests() {
    return {
        {"firmware_and_slot2_save_in_memory", &TestFirmwareAndSlot2SaveInMemory},
        {"gb_runtime", &TestGbRuntime},
        {"picture_stays_current", &TestPictureStaysCurrent},
        {"save_states", &TestSaveStates},
        {"states_and_saves", &TestStatesAndSaves},
        {"older_gba_states", &TestOlderGbaStates},
        {"version_14_states", &TestVersion14States},
        {"states_need_their_bios", &TestStatesNeedTheirBios},
        {"same_run_same_state", &TestSameRunSameState},
        {"damaged_states", &TestDamagedStates},
        {"damaged_roms", &TestDamagedRoms},
        {"input_script", &TestInputScript},
        {"run_script", &TestRunScript},
        {"runtime_kernel_inject_input_to_gba", &TestRuntimeKernelInjectInputToGba},
        {"runtime_kernel_provides_gba_video", &TestRuntimeKernelProvidesGbaVideo},
        {"runtime_kernel_slot2_switch", &TestRuntimeKernelSlot2Switch},
        {"runtime_kernel_reject_missing_gba_rom", &TestRuntimeKernelRejectsMissingGbaRom},
    };
}

} // namespace emugbds::tests
