#include "TestSupport.h"

#include "emugbds/boot/BootPolicy.h"
#include "emugbds/core/CheatEngine.h"
#include "emugbds/core/HostPerformance.h"
#include "emugbds/core/SaveVault.h"
#include "emugbds/frontend/FrameStats.h"
#include "emugbds/frontend/LogFile.h"
#include "emugbds/frontend/RewindBuffer.h"
#include "emugbds/frontend/Session.h"
#include "emugbds/frontend/Text.h"
#include "emugbds/frontend/UsageMonitor.h"

#include <sstream>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#endif

namespace emugbds::tests {
namespace {

void TestRomImage(TestContext& t) {
    using emugbds::core::RomImage;
    const auto dir = MakeTempRoot() / "rom-image";
    std::filesystem::create_directories(dir);
    std::vector<uint8_t> bytes(RomImage::kMapFrom + 0x2345u); // not a whole number of words
    for (size_t i = 0u; i < bytes.size(); ++i) {
        bytes[i] = static_cast<uint8_t>(i * 13u + (i >> 8u));
    }
    WriteFile(dir / "game.gba", bytes);
    WriteFile(dir / "empty.gba", {});
    std::string error;
    RomImage image;
    t.Expect(image.Load(dir / "game.gba", error), "a ROM image loads");
    bytes.resize(RomImage::kMapFrom + 0x2348u);
    t.Expect(image.size() == bytes.size() && std::memcmp(image.data(), bytes.data(), bytes.size()) == 0,
        "the image is the file, padded with zeros to a whole word");
    // The same bytes hash the same whether mapped or read, so a state loads after the ROM moves to a USB stick.
    t.Expect(image.Hash() == RomImage(bytes).Hash(), "mapped and in-memory images have the same hash");
    t.Expect(image[0x2344u] == bytes[0x2344u], "an image reads on after its pages were released");
    const uint8_t* data = image.data();
    RomImage moved(std::move(image));
    t.Expect(moved.data() == data && image.empty() && image.data() == nullptr, "moving an image keeps its bytes in place");
    t.Expect(!moved.Load(dir / "missing.gba", error) && !moved.Load(dir / "empty.gba", error) && moved.data() == data,
        "a failed load keeps the old image");
}

// Two windows on one save: the second is refused until the first lets go, and keeps writes in memory.
void TestSaveOwnership(TestContext& t) {
    const std::filesystem::path folder = std::filesystem::temp_directory_path() / "emugbds_save_lock_test";
    std::filesystem::create_directories(folder);
    const std::filesystem::path lock = folder / "game.sav.lock";
    emugbds::core::FileLock first;
    emugbds::core::FileLock second;
    t.Expect(first.Acquire(lock), "the first window gets the save");
    t.Expect(!second.Acquire(lock), "the second window does not");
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

std::vector<uint8_t> ReadBytes(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

std::filesystem::path FreshFolder(const char* name) {
    const auto dir = MakeTempRoot() / name;
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    return dir;
}

void TestSaveVault(TestContext& t) {
    using namespace emugbds::core;
    const auto dir = FreshFolder("save-vault");
    const auto save = dir / "game.sav";
    const auto slot = [&](int number) { return VaultFolder(save) / ("previous-" + std::to_string(number) + ".sav"); };
    std::string error;
    t.Expect(ArchivePreviousSave(save) && !std::filesystem::exists(VaultFolder(save)), "no save, nothing to keep");
    SetVaultSize(3);
    for (uint8_t i = 1u; i <= 5u; ++i) {
        WriteFile(save, {i, i});
        t.Expect(ArchivePreviousSave(save), "a save is archived");
    }
    std::vector<VaultEntry> entries = ListVault(save);
    t.Expect(entries.size() == 3u && entries[0].number == 1 && entries[0].size == 2u && std::abs(entries[0].time - std::time(nullptr)) < 60 &&
        ReadBytes(slot(1))[0] == 5u && ReadBytes(slot(3))[0] == 3u, "as many as the setting says are kept, newest first");
    SetVaultSize(5);
    std::filesystem::remove(slot(2)); // by hand
    WriteFile(save, {6u});
    t.Expect(ArchivePreviousSave(save) && ReadBytes(slot(1))[0] == 6u && ReadBytes(slot(2))[0] == 5u && ReadBytes(slot(3))[0] == 3u,
        "copies move up only as far as the first gap");
    SetVaultSize(1);
    WriteFile(save, {7u});
    t.Expect(ArchivePreviousSave(save) && ListVault(save).size() == 1u && ReadBytes(slot(1))[0] == 7u, "a lower limit drops the older ones");
    SetVaultSize(99);
    t.Expect(VaultSize() == kMaxVaultSize, "the limit has a limit");
    SetVaultSize(kDefaultVaultSize);

    WriteFile(save, {8u, 8u});
    t.Expect(RestoreSave(save, {7u}, error) && ReadBytes(save) == std::vector<uint8_t>{7u} && ReadBytes(slot(1)) == std::vector<uint8_t>({8u, 8u}),
        "a restore puts the old bytes in place and the replaced save into the vault");
    t.Expect(!RestoreSave(save, {}, error) && ReadBytes(save) == std::vector<uint8_t>{7u}, "an empty backup restores nothing");
    std::filesystem::remove_all(VaultFolder(save));
    WriteFile(VaultFolder(save), {1u}); // a file where the folder should go
    t.Expect(!RestoreSave(save, {9u}, error) && !error.empty() && ReadBytes(save) == std::vector<uint8_t>{7u},
        "a save that cannot be archived is not replaced");
#ifdef _WIN32
    std::filesystem::remove(VaultFolder(save));
    {
        const HANDLE held = CreateFileW(save.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0u, nullptr);
        t.Expect(!RestoreSave(save, {9u}, error) && ReadBytes(save) == std::vector<uint8_t>{7u}, "a save another program holds stays whole");
        CloseHandle(held);
    }
    t.Expect(ReadBytes(slot(1)) == std::vector<uint8_t>{7u}, "and is in the vault as well");
#endif
    for (const auto& entry : std::filesystem::recursive_directory_iterator(dir)) {
        t.Expect(entry.path().extension() == ".sav" || entry.path().extension() == ".vault", "nothing half-written is left behind");
    }
}

// Two sessions with one save: the second plays from memory, in GBA mode too, and a restart never lets go.
void TestSessionLocks(TestContext& t) {
    using emugbds::frontend::Session;
    const auto dir = FreshFolder("session-locks");
    std::vector<uint8_t> rom = BuildSyntheticGbaRom();
    const std::string id = "SRAM_V113";
    std::copy(id.begin(), id.end(), rom.begin() + 0x1000);
    WriteFile(dir / "game.gba", rom);
    WriteFile(dir / "game.sav", std::vector<uint8_t>(0x8000u, 0x11u));
    emugbds::runtime::BootConfig config;
    config.gba_rom_path = dir / "game.gba";
    std::string error;
    std::unique_ptr<Session> first = Session::Start(config, error);
    t.Expect(first && !first->config().save_in_memory && first->locks().Holds(dir / "." / "game.sav"), "the first session has the save, by any name");
    std::unique_ptr<Session> second = Session::Start(config, error);
    t.Expect(second != nullptr, "a second one still plays");
    t.Expect(second->config().save_in_memory && second->battery().path().empty(), "but keeps its save in memory");
    emugbds::core::SaveLocks other;
    {
        const emugbds::core::SaveLocks keep = first->locks();
        first.reset();
        t.Expect(!other.Claim(dir / "game.sav", {}), "the save stays claimed between two sessions");
        first = Session::Start(config, error, keep);
    }
    t.Expect(first && !first->config().save_in_memory, "and the new session takes it over");
    first.reset();
    t.Expect(other.Claim(dir / "game.sav", {}), "it is free when the last session ends");
    other = {};
    second.reset();
    t.Expect(ReadBytes(dir / "game.sav") == std::vector<uint8_t>(0x8000u, 0x11u), "and the save is as it was");

    // Neither cartridge may overwrite an ambiguous save, even when launched alone.
    WriteFile(dir / "game.nds", BuildSyntheticNdsRom());
    emugbds::runtime::BootConfig both;
    both.nds_rom_path = dir / "game.nds";
    both.slot2_rom_path = dir / "game.gba";
    both.ds_boot_mode = emugbds::core::DsBootMode::Direct;
    const std::unique_ptr<Session> ds = Session::Start(both, error);
    t.Expect(!ds && error.find("same save") != std::string::npos, "refuse two cartridges sharing one save");
    both.slot2_rom_path.reset();
    for (const auto& single : {config, both}) {
        const auto alone = Session::Start(single, error);
        t.Expect(alone && alone->config().save_in_memory && alone->battery().path().empty(), "a shared save is protected even when launched alone");
    }
    t.Expect(ReadBytes(dir / "game.sav") == std::vector<uint8_t>(0x8000u, 0x11u), "neither cartridge overwrites the shared save");
}

// What may sit in Slot-2 beside a DS card.
void TestSlot2Check(TestContext& t) {
    using namespace emugbds::boot;
    const auto dir = FreshFolder("slot2-check");
    std::vector<uint8_t> gba = BuildSyntheticGbaRom();
    const std::string id = "SRAM_V113";
    std::copy(id.begin(), id.end(), gba.begin() + 0x1000);
    WriteFile(dir / "pair.gba", gba);
    WriteFile(dir / "Pair.nds", BuildSyntheticNdsRom());
    WriteFile(dir / "other.nds", BuildSyntheticNdsRom());
    t.Expect(CheckSlot2(dir / "other.nds", dir / "pair.gba").empty() && CheckSlot2(std::nullopt, dir / "pair.gba").empty(),
        "a GBA cartridge goes in with a DS card and alone");
    t.Expect(CheckSlot2(dir / "gone.nds", dir / "gone.gba").find("Cannot find") == 0u, "a missing one does not");
#ifdef _WIN32
    WriteFile(dir / L"odd.\xD800", {}); // half a surrogate pair: NTFS takes it, UTF-8 cannot
    WriteFile(dir / L"odd \xD800.nds", {});
    t.Expect(CheckSlot2(dir / "Pair.nds", dir / "." / "pair.gba").find("overwrite each other") != std::string::npos,
        "two ROMs with one .sav do not go together, however their names are written");
    t.Expect(SharedSaveWarning(dir / "pair.gba").find("Pair.nds") != std::string::npos && !SharedSaveWarning(dir / "pair.gba").empty() &&
        SharedSaveWarning(dir / "other.nds").empty(), "and each alone comes with a warning");
#endif
    WriteFile(dir / "pair.sav", std::vector<uint8_t>(0x2000u, 1u)); // a DS EEPROM's size; the GBA core would fill it up to 32 KB
    t.Expect(CheckSlot2(dir / "other.nds", dir / "pair.gba").find("does not fit") != std::string::npos, "nor does one beside another game's save");
    WriteFile(dir / "pair.sav", std::vector<uint8_t>(0x8000u, 1u));
    t.Expect(CheckSlot2(dir / "other.nds", dir / "pair.gba").empty(), "its own save is fine");

    std::vector<uint8_t> ds = BuildSyntheticNdsRom();
    ds[0x15Cu] = 0x56u;
    ds[0x15Du] = 0xCFu;
    WriteFile(dir / "wrong.gba", ds);
    t.Expect(CheckSlot2(std::nullopt, dir / "wrong.gba").find("is a DS ROM") != std::string::npos, "a DS ROM named .gba is recognized");
}

void TestSaveWriteFailure(TestContext& t) {
    const auto dir = FreshFolder("save-failure");
    WriteFile(dir / "game.sav", std::vector<uint8_t>(0x8000u, 0x22u));
    std::string error;
    emugbds::ingba::Backup backup;
    t.Expect(backup.Load(emugbds::ingba::BackupType::Sram, dir / "game.sav", error), "the save loads");
    backup.Write8(0u, 0x99u);
#ifdef _WIN32
    const HANDLE held = CreateFileW((dir / "game.sav").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0u, nullptr);
    t.Expect(!backup.Flush(error) && backup.file().write_failed() && backup.file().dirty() && error.find("game.sav") != std::string::npos,
        "a failed write is reported and the change stays due");
    CloseHandle(held);
#endif
    t.Expect(backup.Flush(error) && !backup.file().write_failed() && !backup.file().dirty() && ReadBytes(dir / "game.sav")[0] == 0x99u,
        "the next try writes it");
    t.Expect(emugbds::core::ListVault(dir / "game.sav").size() == 1u, "and there is one backup, not one per try");

    std::filesystem::remove(dir / "game.sav");
    std::filesystem::create_directory(dir / "game.sav"); // stands in for anything unreadable
    emugbds::inds::Backup card;
    t.Expect(!card.Load(dir / "game.sav", error), "a DS save that cannot be read is refused, not taken for a new game");
}

void TestFileChecks(TestContext& t) {
    using namespace emugbds;
    const auto dir = FreshFolder("file-checks");
    const auto check = [&](std::vector<uint8_t> bytes, bool nds) {
        WriteFile(dir / "x", bytes);
        return boot::CheckRom(dir / "x", nds);
    };
    std::vector<uint8_t> gba = BuildSyntheticGbaRom();
    std::vector<uint8_t> nds = BuildSyntheticNdsRom();
    t.Expect(check(gba, false).error.empty() && check(gba, false).warning.empty(), "a GBA ROM passes");
    t.Expect(check(nds, true).error.empty() && check(nds, true).warning.empty(), "a DS ROM passes");
    t.Expect(!check({}, false).error.empty() && !check(std::vector<uint8_t>(0xBFu), false).error.empty() &&
        !check(std::vector<uint8_t>(0x1FFu), true).error.empty(), "files too short for a header are refused");
    t.Expect(!boot::CheckRom(dir / "none", true).error.empty(), "so is a missing file");
    WriteLe32(nds, 0x80u, 0x800u);
    t.Expect(check(nds, true).error.empty() && !check(nds, true).warning.empty(), "a ROM shorter than it says only gets a warning");
    WriteLe32(nds, 0x2Cu, 0xFFFFFFFFu);
    t.Expect(check(nds, true).error.find("cut short") != std::string::npos, "one without its whole program is refused");
    gba[0xB2u] = 0u;
    t.Expect(check(gba, false).error.empty() && !check(gba, false).warning.empty(), "a missing GBA header mark is a warning");
    nds = BuildSyntheticNdsRom();
    nds[0x12u] = 2u;
    t.Expect(check(nds, true).warning.empty(), "a DS game with DSi extras is fine");
    nds[0x12u] = 3u;
    t.Expect(check(nds, true).error.empty() && check(nds, true).warning.find("DSi only") != std::string::npos, "a DSi-only game gets a warning");
    std::vector<uint8_t> zip(0x1000u);
    std::copy_n("PK\x03\x04", 4, zip.begin());
    t.Expect(check(zip, true).error.find("archive") != std::string::npos, "an archive is recognised");

    const auto bios = dir / "bios.bin";
    WriteFile(bios, std::vector<uint8_t>(100u));
    runtime::BootConfig config;
    config.gba_bios_path = bios;
    config.nds_bios7_path = bios;
    config.nds_bios9_path = dir / "none.bin";
    config.nds_firmware_path = bios;
    std::vector<std::string> problems;
    boot::ResolveDefaultBootPaths(config, {}, &problems);
    t.Expect(problems.size() == 4u && !config.gba_bios_path && !config.nds_bios7_path && !config.nds_bios9_path && !config.nds_firmware_path &&
        config.ds_boot_mode == core::DsBootMode::Direct, "unusable BIOS files are left out, each with a reason");
    WriteFile(bios, std::vector<uint8_t>(0x4000u));
    config.gba_bios_path = bios;
    problems.clear();
    boot::ResolveDefaultBootPaths(config, {}, &problems);
    t.Expect(config.gba_bios_path == bios && std::none_of(problems.begin(), problems.end(), [](const std::string& problem) {
        return problem.rfind("GBA", 0) == 0; }), "a good one stays");

    // Of the right size, but is it the right file?
    t.Expect(boot::CheckSystemFile(bios, boot::SystemFile::GbaBios).error.find("blank") != std::string::npos && boot::CheckSystemFile(bios, boot::SystemFile::DsBios).error.find("blank") != std::string::npos,
        "a blank BIOS file is an error");
    t.Expect(!boot::CheckSystemFile(dir / "none.bin", boot::SystemFile::GbaBios).error.empty(), "so is a missing one");
    std::vector<uint8_t> image(0x4000u);
    WriteLe32(image, 0x100u, 0xBAAE187Fu); // the words' sum is all that is looked at
    WriteFile(bios, image);
    t.Expect(boot::CheckSystemFile(bios, boot::SystemFile::GbaBios).error.empty() && boot::CheckSystemFile(bios, boot::SystemFile::GbaBios).warning.empty(), "a GBA BIOS is known by its checksum");
    t.Expect(boot::CheckSystemFile(bios, boot::SystemFile::DsBios).error.find("BIOS of a GBA") != std::string::npos, "and does not pass for a DS one");
    WriteLe32(image, 0x3F0Cu, 1u); // as a DS has it in GBA mode
    WriteFile(bios, image);
    t.Expect(boot::CheckSystemFile(bios, boot::SystemFile::GbaBios).warning.empty(), "the DS's own GBA BIOS is fine as well");
    WriteLe32(image, 0x3F0Cu, 2u);
    WriteFile(bios, image);
    t.Expect(boot::CheckSystemFile(bios, boot::SystemFile::GbaBios).error.empty() && !boot::CheckSystemFile(bios, boot::SystemFile::GbaBios).warning.empty() && boot::CheckSystemFile(bios, boot::SystemFile::DsBios).error.empty(),
        "another BIOS may be used, with a word about it");
    const auto dsi_bios = dir / "biosdsi7.bin";
    WriteFile(dsi_bios, std::vector<uint8_t>(0x10000u, 0xA5u));
    t.Expect(boot::CheckSystemFile(dsi_bios, boot::SystemFile::DsiBios).error.find("blank") != std::string::npos,
        "a blank DSi BIOS is rejected");
    {
        std::vector<uint8_t> dsi_bytes(0x10000u, 0xEAu);
        dsi_bytes[0] = 0x12u;
        WriteFile(dsi_bios, dsi_bytes);
        t.Expect(boot::CheckSystemFile(dsi_bios, boot::SystemFile::DsiBios).error.empty(),
            "a 64 KiB non-blank DSi BIOS passes validation");
    }
    const auto bad_nand = dir / "bad_nand.bin";
    WriteFile(bad_nand, std::vector<uint8_t>(128u, 0x00u));
    t.Expect(!boot::CheckSystemFile(bad_nand, boot::SystemFile::DsiNand).error.empty(),
        "a truncated DSi NAND image is rejected without crashing");

    // Too large to be what they say they are: refused by their size alone, before memory is taken for them.
    const auto huge = dir / "huge";
    const auto sized = [&](uint64_t size) {
        WriteFile(huge, {1u});
        std::filesystem::resize_file(huge, size);
        return huge;
    };
    std::string error;
    std::vector<uint8_t> bytes;
    t.Expect(core::ReadWholeFile(sized(1000u), bytes, error, 1u, 1000u) && !core::ReadWholeFile(sized(1001u), bytes, error, 1u, 1000u) &&
        error.find("too large") != std::string::npos && bytes.size() == 1000u, "a size limit counts the last byte");
    t.Expect(boot::CheckSystemFile(sized(262144u), boot::SystemFile::DsFirmware).error.empty() &&
        boot::CheckSystemFile(huge, boot::SystemFile::DsBios).error.find("too large") != std::string::npos,
        "a 256 KiB DS firmware fits the firmware slot only");
    t.Expect(boot::CheckSystemFile(sized(core::kMaxFirmwareSize), boot::SystemFile::DsFirmware).error.empty() &&
        boot::CheckSystemFile(sized(core::kMaxFirmwareSize + 1u), boot::SystemFile::DsFirmware).error.find("too large") != std::string::npos,
        "the frontend enforces the firmware loader's upper limit");
    t.Expect(boot::CheckSystemFile(sized(core::kMaxBiosSize + 1u), boot::SystemFile::GbaBios).error.find("too large") != std::string::npos, "a BIOS file is not that large");
    inds::MemoryBus bus;
    t.Expect(!bus.LoadBios7(huge, error) && !bus.LoadBios9(huge, error) && !bus.LoadFirmware(sized(core::kMaxFirmwareSize + 1u), error) &&
        error.find("too large") != std::string::npos, "nor when it is loaded, nor is a firmware file");
    sized(core::kMaxSaveSize + 1u);
    inds::Backup card;
    ingba::Backup cartridge;
    t.Expect(!card.Load(huge, error) && !cartridge.Load(ingba::BackupType::Flash128K, huge, error) && error.find("larger") != std::string::npos, "nor a save");
    std::vector<uint8_t> state;
    t.Expect(!frontend::ReadSlotState(sized(0x8000001u), state, error) && state.empty(), "nor a save state");
}

void TestFrameStats(TestContext& t) {
    emugbds::frontend::FrameStats stats;
    t.Expect(stats.average_fps() == 0.0 && stats.low_fps(0.01) == 0.0, "no frames, no speed");
    for (int i = 0; i < 990; ++i) {
        stats.Add(16.0);
    }
    for (int i = 0; i < 10; ++i) {
        stats.Add(i == 0 ? 500.0 : 40.0); // one beyond the histogram
    }
    t.Expect(std::abs(stats.average_fps() - 1000.0 * 1000.0 / (990.0 * 16.0 + 860.0)) < 0.01 && stats.worst_ms() == 500.0, "average and worst are exact");
    t.Expect(stats.low_fps(0.01) > 15.0 && stats.low_fps(0.01) < 20.0 && stats.low_fps(0.5) > 55.0, "the slowest 1% are the ten long frames");
    emugbds::frontend::FrameParts parts;
    parts.events = 90.0;
    stats.Add(100.0, parts);
    const auto& slowest = stats.slowest();
    t.Expect(slowest[0].milliseconds == 500.0 && slowest[1].milliseconds == 100.0 && slowest[1].parts.events == 90.0 && slowest[7].milliseconds == 40.0,
        "the longest frames are listed in order, with their parts");
    t.Expect(std::abs(slowest[1].at_seconds - 16.8) < 0.001, "and when they were");
    t.Expect(stats.seconds().empty(), "seconds are only kept when asked for");
    stats.AddPicture(16.0);
    stats.AddPicture(300.0);
    stats.AddPicture(20.0);
    t.Expect(stats.longest_gap_ms() == 300.0 && stats.long_gaps() == 1u, "an old picture left on the screen counts, however fast the game ran");

    emugbds::frontend::FrameStats timed;
    timed.KeepSeconds(true);
    double clock = 100.0;
    for (int i = 0; i < 25; ++i) {
        clock += i == 20 ? 5.0 : 0.0; // paused
        clock += i == 3 ? 0.25 : 0.125;
        parts.emulate = i == 3 ? 8.0 : 0.0;
        timed.Add(i == 3 ? 250.0 : 125.0, parts, clock, i < 3 ? 0u : i < 20 ? 2u : 3u);
    }
    const auto& seconds = timed.seconds();
    t.Expect(seconds.size() == 4u && seconds[0].underruns_total == 2u && seconds[1].underruns_total == 2u &&
        seconds[2].underruns_total == 2u && seconds[3].underruns_total == 3u, "each interval captures the latest sound gap count");
    t.Expect(seconds.size() == 4u && seconds[0].begin == 100.0 && seconds[0].end == 101.0 && seconds[1].begin == 101.0 && seconds[2].end == 102.625 &&
        seconds[3].begin == 107.625, "seconds follow each other, and a pause is in none");
    t.Expect(seconds[0].frames == 7u && seconds[0].worst_ms == 250.0 && seconds[1].worst_ms == 125.0 && seconds[0].sum.Per(seconds[0].frames).emulate == 8.0 / 7.0,
        "each with its own frames and parts");

    // Late wake-ups: the window's thread runs three frames in the time of four, and the game plays the fourth without it.
    emugbds::frontend::FrameStats late;
    late.KeepSeconds(true);
    parts.look = 12.0;
    using emugbds::frontend::WindowState;
    for (int i = 0; i < 6; ++i) {
        late.Add(i % 3 == 0 ? 50.0 : 25.0, parts, 200.0 + 0.1 * (i / 3) + (i % 3 == 0 ? 0.05 : i % 3 == 1 ? 0.075 : 0.1), 0u, i % 3 == 0 ? 1u : 0u,
            i < 3 ? WindowState::Background : WindowState::Minimized);
    }
    t.Expect(std::abs(late.average_fps() - 30.0) < 0.01 && std::abs(late.game_fps() - 40.0) < 0.01, "the game's speed is told apart from the window's");
    t.Expect(late.seconds().size() == 2u && late.seconds()[0].window == WindowState::Background && late.seconds()[0].covered == 1u &&
        late.seconds()[1].window == WindowState::Minimized && late.seconds()[1].frames == 3u, "a window that is minimized starts a new entry");
    t.Expect(late.slowest()[0].covered == 1u && late.average_parts().look == 12.0, "a slow frame says how much of it was covered");
}

#ifdef _WIN32
// Windows 11 rounds every sleep up to 15.6 ms in a process that is minimized or covered and plays no sound, unless it asks not to.
void TestTimerResolution(TestContext& t) {
    emugbds::core::PreferPerformanceCores();
    PROCESS_POWER_THROTTLING_STATE state{};
    state.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    if (!GetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &state, sizeof(state))) {
        return; // before Windows 11 22H2 it cannot be asked
    }
    t.Expect((state.ControlMask & PROCESS_POWER_THROTTLING_EXECUTION_SPEED) != 0u, "never slowed down");
    t.Expect((state.ControlMask & PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION) != 0u, "sleeps stay exact while nobody sees the window");
    t.Expect(state.StateMask == 0u, "both are opted out of, not into");
}
#endif

void TestUsageMonitor(TestContext& t) {
    using emugbds::frontend::ProcessUsage;
    using emugbds::frontend::UsageMonitor;
    constexpr uint64_t kMib = 1024u * 1024u;
    UsageMonitor monitor;
    t.Expect(monitor.Due(5.0), "the first reading is due at once");
    monitor.Add({10.0, 8, 50u * kMib, 60u * kMib, 40u * kMib}, 5.0);
    t.Expect(!monitor.cpu_share() && !monitor.Due(5.9) && monitor.Due(6.0), "one reading says nothing about the CPU, and the next is a second away");
    monitor.Add({12.0, 8, 51u * kMib, 60u * kMib, 41u * kMib}, 6.0);
    t.Expect(monitor.cpu_share() && std::abs(*monitor.cpu_share() - 0.25) < 1e-9, "two of eight processors busy are 25%");
    monitor.Add({100.0, 8, 51u * kMib, 60u * kMib, 41u * kMib}, 7.0);
    t.Expect(monitor.cpu_share() == 1.0, "never more than all of them");
    for (int i = 0; i < 500; ++i) {
        monitor.Add({100.0, 8, static_cast<uint64_t>(i) * kMib, 600u * kMib, kMib}, 8.0 + i);
    }
    t.Expect(monitor.working_set().size() == UsageMonitor::kHistory && monitor.private_bytes().size() == UsageMonitor::kHistory &&
        monitor.working_set().front() == 380.0f && monitor.working_set().back() == 499.0f, "the history keeps only the newest readings, in order");
    monitor.Add({900.0, 8, 7u * kMib, 600u * kMib, kMib}, 1000.0);
    t.Expect(!monitor.cpu_share() && monitor.working_set() == std::vector<float>{7.0f}, "after a while unseen it starts over");
    monitor.Add({}, 1001.0);
    monitor.Add({}, 1002.0);
    t.Expect(!monitor.cpu_share() && !monitor.usage().working_set && monitor.working_set().size() == 1u, "what the system does not tell stays unknown, not zero");
    monitor.Add({1.0, 0, {}, {}, {}}, 1003.0);
    monitor.Add({2.0, 0, {}, {}, {}}, 1004.0);
    t.Expect(!monitor.cpu_share(), "nor is anything divided by an unknown number of processors");
}

void TestLogFile(TestContext& t) {
    const auto dir = FreshFolder("log-file");
    WriteFile(dir / "x.log", std::vector<uint8_t>(emugbds::frontend::LogFile::kMaxSize + 1u, 'x'));
    std::ostringstream console;
    std::streambuf* real = std::cerr.rdbuf(console.rdbuf());
    {
        const emugbds::frontend::LogFile log(dir / "x.log");
        std::cerr << "one " << 1 << "\n" << "two\n";
        const std::string line(1000u, 'y');
        for (int i = 0; i < 400; ++i) {
            std::cerr << line << "\n";
        }
    }
    std::cerr << "after\n";
    std::cerr.rdbuf(real);
    const std::vector<uint8_t> bytes = ReadBytes(dir / "x.log");
    const std::string text(bytes.begin(), bytes.end());
    t.Expect(console.str().find("one 1\ntwo\n") == 0u && console.str().find("after\n") != std::string::npos, "the console still gets everything");
    t.Expect(text.find("  one 1") != std::string::npos && text.find("after") == std::string::npos, "the file gets it while the log is open");
    t.Expect(text.size() < emugbds::frontend::LogFile::kMaxSize + 2000u && std::filesystem::exists(dir / "x.log.old"), "and stays small");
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
    t.Expect(missing.gba_scale == 3 && missing.ds_scale == 2 && missing.keys[0] == "Z" && missing.keys[3] == "Return" && missing.sunlight == 0,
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
    settings.dsi_bios7 = "D:/dsi/biosdsi7.bin";
    settings.dsi_bios9 = "D:/dsi/biosdsi9.bin";
    settings.dsi_firmware = "D:/dsi/dsifirmware.bin";
    settings.dsi_nand = "D:/dsi/dsinand.bin";
    t.Expect(Settings{}.dsi_sd_card && Settings{}.dsi_sd_image.empty(), "DSi SD defaults to an in-memory card");
    settings.dsi_sd_card = false;
    settings.dsi_sd_image = "D:/dsi/my card.img";
    t.Expect(!Settings{}.dsi_sd_write_back, "and never writes an image unless told to");
    settings.dsi_sd_write_back = true;
    t.Expect(!Settings{}.prefer_dsi_mode, "DSi mode defaults to off so DS stays the default");
    settings.prefer_dsi_mode = true;
    settings.last_directory = "D:/roms";
    settings.ds_scale = 4;
    settings.ds_layout = DsLayout::Horizontal;
    settings.fast_forward_speed = 0;
    settings.gba_via_ds_firmware = true;
    settings.keys[3] = "Space";
    settings.pad[0] = "a";
    settings.volume = 35;
    settings.muted = true;
    settings.sunlight = 65;
    settings.pause_on_focus_loss = true;
    settings.slot2_carts["D:/roms/dp.nds"] = "D:/roms/emerald.gba";
    settings.theme = emugbds::frontend::Theme::Light;
    settings.pinned_roms = {"rom9.gba"};
    settings.playtime["D:/roms/a=b.gba"] = 7261;
    settings.window_position = {-1200, 40};
    settings.ds_gap = 90;
    settings.ds_swap = true;
    settings.integer_scaling = true;
    using namespace emugbds::frontend;
    settings.graphics_backend = GraphicsBackend::Vulkan;
    settings.video_filter = VideoFilter::SubpixelLcd;
    settings.filter_strength = 73;
    settings.color_correction = true;
    settings.lcd_ghosting = true;
    settings.vsync = VsyncMode::Adaptive;
    settings.vault_size = 12;
    settings.hotkeys[0] = "Ctrl+Shift+Keypad +";
    settings.hotkeys[1].clear();
    settings.show_status_bar = false;
    settings.show_frame_times = true;
    t.Expect(!Settings{}.show_console, "debug console defaults to off");
    settings.show_console = true;
    settings.last_bios_directory = "D:/firmware";
    emugbds::frontend::GameOverrides& quiet = settings.games["D:/roms/dp.nds"];
    quiet.volume = 0;
    quiet.muted = false; // false is a choice too: this game stays on when the rest is muted
    quiet.ds_layout = DsLayout::Vertical;
    emugbds::frontend::GameOverrides& own_keys = settings.games["D:/roms/a=b.gba"];
    own_keys.scale = 6;
    own_keys.keys = settings.keys;
    (*own_keys.keys)[0] = "Keypad |";
    own_keys.pad = settings.pad;
    settings.games["D:/roms/same.gba"]; // nothing of its own: not worth a line
    t.Expect(settings.Save(path, error), "settings save");
    t.Expect(!std::filesystem::exists(dir / "emugbds.ini.tmp"), "saving leaves no temporary file");
    Settings reloaded;
    t.Expect(reloaded.Load(path, error), "saved settings load");
    t.Expect(reloaded.gba_bios == settings.gba_bios && reloaded.nds_firmware == "fw.bin" &&
        reloaded.dsi_bios7 == settings.dsi_bios7 && reloaded.dsi_bios9 == settings.dsi_bios9 &&
        reloaded.dsi_firmware == settings.dsi_firmware && reloaded.dsi_nand == settings.dsi_nand &&
        !reloaded.dsi_sd_card && reloaded.dsi_sd_write_back && reloaded.dsi_sd_image == settings.dsi_sd_image &&
        reloaded.prefer_dsi_mode &&
        reloaded.nds_bios7.empty() && reloaded.last_directory == "D:/roms" &&
        reloaded.recent_roms == settings.recent_roms && reloaded.ds_scale == 4 &&
        reloaded.ds_layout == DsLayout::Horizontal && reloaded.fast_forward_speed == 0 &&
        reloaded.gba_via_ds_firmware && reloaded.keys == settings.keys && reloaded.pad == settings.pad &&
        reloaded.volume == 35 && reloaded.muted && reloaded.sunlight == 65 && reloaded.pause_on_focus_loss &&
        reloaded.slot2_carts == settings.slot2_carts && reloaded.theme == emugbds::frontend::Theme::Light && reloaded.pinned_roms == settings.pinned_roms &&
        reloaded.playtime == settings.playtime && reloaded.window_position == settings.window_position && reloaded.ds_gap == 90 &&
        reloaded.ds_swap && reloaded.integer_scaling && reloaded.vault_size == 12 && reloaded.hotkeys == settings.hotkeys && !reloaded.show_status_bar &&
        reloaded.show_frame_times && !reloaded.show_fps && reloaded.show_console && reloaded.last_bios_directory == "D:/firmware",
        "every setting survives a save and load");
    t.Expect(reloaded.graphics_backend == GraphicsBackend::Vulkan && reloaded.video_filter == VideoFilter::SubpixelLcd &&
        reloaded.filter_strength == 73 && reloaded.color_correction && reloaded.lcd_ghosting && reloaded.vsync == VsyncMode::Adaptive,
        "all video settings survive a save and load");
    for (int filter = 0; filter < 7; ++filter) {
        for (int sync = 0; sync < 3; ++sync) {
            Settings video;
            video.video_filter = static_cast<VideoFilter>(filter);
            video.vsync = static_cast<VsyncMode>(sync);
            video.graphics_backend = static_cast<GraphicsBackend>((filter + sync) % 3);
            video.gpu_device = sync == 0 ? "" : "Example GPU = Discrete";
            video.filter_strength = filter == 0 ? 0 : 100;
            t.Expect(video.Save(path, error), "video settings save");
            Settings loaded;
            t.Expect(loaded.Load(path, error) && loaded.video_filter == video.video_filter && loaded.vsync == video.vsync &&
                loaded.graphics_backend == video.graphics_backend && loaded.gpu_device == video.gpu_device && loaded.filter_strength == video.filter_strength &&
                !loaded.color_correction && !loaded.lcd_ghosting, "every filter, VSync mode, backend and intensity limit round trips");
        }
    }
    t.Expect(reloaded.games.size() == 2u, "only games with their own settings are kept");
    const auto& game = reloaded.games["D:/roms/dp.nds"];
    t.Expect(game.volume == 0 && game.muted == false && game.ds_layout == DsLayout::Vertical && !game.scale && !game.keys &&
        !game.pad, "a game's own sound and layout survive, and the rest still follows the settings for all games");
    const auto& remapped = reloaded.games["D:/roms/a=b.gba"];
    t.Expect(remapped.scale == 6 && remapped.keys == own_keys.keys && remapped.pad == own_keys.pad && !remapped.volume,
        "a game's own controls survive, whatever characters the path and key names have");

    {
        std::ofstream edited(path, std::ios::trunc);
        edited << "gba_scale=99\nsunlight=101\nds_scale=x\nds_layout=diagonal\nfast_forward_speed=-1\nkey.A=\n"
               << "graphics_backend=unknown\nvideo_filter=unknown\nfilter_strength=101\nvsync=unknown\ncolor_correction=x\nlcd_ghosting=x\n"
               << "not a setting\n# key.B=W\nkey.B=Q\r\nkey.Nope=Z\n"
               << "game.scale=x.gba|9\ngame.volume=x.gba|loud\ngame.muted=|1\ngame.scale=x.gba\ngame.nope=x.gba|1\n"
               << "game.ds_layout=x.gba|diagonal\n";
    }
    Settings hand_edited;
    t.Expect(hand_edited.Load(path, error), "a hand-edited settings file loads");
    t.Expect(hand_edited.gba_scale == 3 && hand_edited.ds_scale == 2 && hand_edited.ds_layout == DsLayout::Vertical &&
        hand_edited.fast_forward_speed == 4 && hand_edited.sunlight == 0 && hand_edited.keys[0] == "Z",
        "out-of-range, malformed, and empty values keep the defaults");
    t.Expect(hand_edited.graphics_backend == GraphicsBackend::OpenGL && hand_edited.video_filter == VideoFilter::Nearest &&
        hand_edited.vsync == VsyncMode::Off && hand_edited.filter_strength == 50 && !hand_edited.color_correction && !hand_edited.lcd_ghosting,
        "invalid video settings keep safe defaults");
    t.Expect(hand_edited.keys[1] == "Q", "a CRLF line still sets its key");
    t.Expect(hand_edited.games.empty(), "malformed settings of one game are ignored");

    // Multiplayer is opt-in, and so are other PCs.
    Settings lan;
    t.Expect(!lan.ds_wfc_enabled && lan.ds_wfc_dns.empty(), "WFC is strictly opt-in, with no DNS override");
    lan.ds_wfc_enabled = true;
    lan.ds_wfc_dns = "127.0.0.1";
    t.Expect(!lan.local_wireless && lan.lan_peer_ip.empty() && lan.lan_player_slot == 0, "multiplayer is off at first, and for this PC only");
    lan.local_wireless = true;
    lan.lan_peer_ip = "192.168.1.42, 192.168.1.43";
    lan.lan_player_slot = 2;
    t.Expect(lan.Save(path, error), "LAN settings save");
    Settings lan_loaded;
    t.Expect(lan_loaded.Load(path, error) && lan_loaded.ds_wfc_enabled && lan_loaded.ds_wfc_dns == "127.0.0.1", "WFC enabled and numeric DNS settings round-trip");
    t.Expect(lan_loaded.Load(path, error) && lan_loaded.local_wireless && lan_loaded.lan_peer_ip == lan.lan_peer_ip && lan_loaded.lan_player_slot == 2,
        "and come back");
    std::ofstream(path, std::ios::trunc) << "lan_player_slot=5\n";
    Settings lan_odd;
    t.Expect(lan_odd.Load(path, error) && lan_odd.lan_player_slot == 0, "a player who cannot be is Auto");
    std::ofstream(path, std::ios::trunc) << "ds_wfc_dns=example.invalid\n";
    Settings invalid_wfc;
    t.Expect(invalid_wfc.Load(path, error) && invalid_wfc.ds_wfc_dns.empty() && !invalid_wfc.ds_wfc_enabled, "a DNS name is rejected without a host lookup");
    invalid_wfc.ds_wfc_dns = "127.0.0.1\nds_wfc_enabled=1";
    t.Expect(invalid_wfc.Save(path, error), "an invalid DNS value cannot inject settings");
    Settings safe_wfc;
    t.Expect(safe_wfc.Load(path, error) && !safe_wfc.ds_wfc_enabled && safe_wfc.ds_wfc_dns.empty(), "invalid DNS is not persisted");

    // Development builds of 0.6.0 could update themselves. Their settings are dropped, the rest of the file is kept.
    std::ofstream(path) << "update_check=1\nupdate_download=1\nupdate_days=7\nupdate_checked=1234567890\nupdate_seen=1\nupdate_skip=0.6.1\nvolume=40\n";
    Settings from_updater;
    t.Expect(from_updater.Load(path, error) && from_updater.volume == 40 && from_updater.Save(path, error), "a file with updater settings loads");
    std::ostringstream rewritten;
    rewritten << std::ifstream(path).rdbuf();
    t.Expect(rewritten.str().find("volume=40") != std::string::npos && rewritten.str().find("update_") == std::string::npos, "and they are gone once it is saved");

    // Pinned games are never pushed out of the list, and a list of only pinned games still takes a new one.
    Settings pins;
    for (int i = 0; i < 8; ++i) {
        pins.AddRecentRom("pin" + std::to_string(i));
    }
    pins.pinned_roms = {"pin0", "pin1"};
    pins.AddRecentRom("new");
    t.Expect(pins.recent_roms.size() == 8u && pins.recent_roms.front() == "new" && pins.recent_roms.back() == "pin0" &&
        std::count(pins.recent_roms.begin(), pins.recent_roms.end(), "pin2") == 0, "the oldest unpinned game makes room");
    pins.pinned_roms = {pins.recent_roms.begin(), pins.recent_roms.end()};
    pins.AddRecentRom("one more");
    t.Expect(pins.recent_roms.size() == 9u && pins.recent_roms.front() == "one more", "pinned games all stay");
    pins.RemoveRecentRom("pin0");
    t.Expect(pins.recent_roms.size() == 8u && pins.pinned_roms.count("pin0") == 0u, "a removed game is no longer pinned");

    // A file full of zeros (a power cut) or of something else entirely is recognised; an odd one is not blamed.
    bool damaged = false;
    WriteFile(path, std::vector<uint8_t>(500u, 0u));
    t.Expect(Settings{}.Load(path, error, &damaged) && damaged, "a file of zeros counts as damaged");
    WriteFile(path, {'a', 'b', '=', '1', '\n'});
    t.Expect(Settings{}.Load(path, error, &damaged) && !damaged, "settings of another version do not");
    WriteFile(path, {});
    t.Expect(Settings{}.Load(path, error, &damaged) && !damaged, "nor does an empty file");
#ifdef _WIN32
    // u8path throws on a byte that is not UTF-8, which once ended the program at every start.
    const std::string bad = "recent=D:/a.gb\nrecent=D:/\xFF\xFE.gb\ngba_bios=D:/\xC3\ndsi_sd_image=\xED\xA0\x80\nvolume=40\n";
    WriteFile(path, {bad.begin(), bad.end()});
    Settings some;
    t.Expect(some.Load(path, error, &damaged) && !damaged && some.recent_roms == std::vector<std::string>{"D:/a.gb"} && some.gba_bios.empty() &&
        some.dsi_sd_image.empty() && some.volume == 40, "only the lines that are not UTF-8 are left out");
#endif
    std::filesystem::remove_all(dir);
}

// Built-in DS firmware: valid header/wifi/AP/user-settings CRCs per GBATEK, direct boot
// copies user settings to 27FFC80h, touch calibration maps pixels 1:1, channel table loads,
// MAC delta recomputes CRC, and writes never touch disk.
void TestControllerProfiles(TestContext& t) {
    using namespace emugbds::frontend;
    const auto dir = FreshFolder("controller-profiles");
    const auto path = dir / "emugbds.ini";
    std::string error;
    t.Expect(CleanProfileName("  Arcade.stick=2|#\n ") == "Arcadestick2" && CleanProfileName("T\xC3\xA9st - 1_b") == "T\xC3\xA9st - 1_b",
        "a name keeps what the settings file can hold");
    t.Expect(CleanProfileName(" .=") .empty() && CleanProfileName("DEFAULT").empty(), "an empty or reserved name is none");
    t.Expect(CleanProfileName(std::string(31u, 'a') + "\xC3\xA9") == std::string(31u, 'a'), "a long name is not cut inside a character");

    Settings settings;
    settings.keys[0] = "Q";
    settings.keys[1] = "=";
    settings.pad[2] = "guide";
    settings.profiles["Arcade stick"] = {settings.keys, settings.pad};
    settings.profiles["key"] = {Settings{}.keys, settings.pad};
    settings.profile = "Arcade stick";
    settings.keys[0] = "W"; // changed since
    t.Expect(settings.Save(path, error), "profiles save");
    Settings loaded;
    t.Expect(loaded.Load(path, error) && loaded.profiles.size() == 2u && loaded.profile == "Arcade stick" && loaded.keys == settings.keys &&
        loaded.profiles["Arcade stick"].keys == settings.profiles["Arcade stick"].keys && loaded.profiles["Arcade stick"].pad == settings.pad &&
        loaded.profiles["key"].keys == Settings{}.keys && loaded.profiles["key"].pad == settings.pad, "and come back, apart from the controls in use");

    std::ofstream(path, std::ios::trunc) << "volume=40\nkey.A=Q\npad.B=y\ngame.key.A=x.gba|K\n"; // before 0.8.0
    Settings old;
    t.Expect(old.Load(path, error) && old.profiles.empty() && old.profile.empty() && old.volume == 40 && old.keys[0] == "Q" && old.pad[1] == "y" &&
        old.games.at("x.gba").keys, "a file without profiles loads as before");
    t.Expect(old.Save(path, error), "it saves");
    Settings again;
    t.Expect(again.Load(path, error) && again.profiles.empty() && again.keys == old.keys && again.pad == old.pad, "and its controls stay");

    std::ofstream(path, std::ios::trunc) << "profile=Gone\nprofile..key.A=Q\nprofile.x\nprofile.x.nope.A=Q\nprofile.Default.key.A=Q\nprofile.Half.key.A=Q\n";
    Settings odd;
    t.Expect(odd.Load(path, error) && odd.profile.empty() && odd.profiles.size() == 1u && odd.profiles["Half"].keys[0] == "Q" &&
        odd.profiles["Half"].keys[1] == Settings{}.keys[1] && odd.profiles["Half"].pad == Settings{}.pad, "odd lines are ignored and gaps have the defaults");
    std::filesystem::remove_all(dir);
}

void TestSaveSlots(TestContext& t) {
    using namespace emugbds::frontend;
    const auto dir = MakeTempRoot() / "save-slots";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const auto first = dir / "Game 1.0-ABCD.state";
    std::string error;
    t.Expect(SlotPath(first, 1) == first && SlotPath(first, 3).filename() == "Game 1.0-ABCD-slot3.state",
        "slot 1 is the file 0.4.0 used and the others are named after it");
    t.Expect(!ReadSlotInfo(first).used, "a missing file is an empty slot");

    // A 0.4.0 file: the state alone.
    const std::vector<uint8_t> state = {'E', 'G', 'S', 'T', 1, 2, 3, 4, 5, 6, 7, 8, 9, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 42};
    WriteFile(first, state);
    SlotInfo info = ReadSlotInfo(first);
    std::vector<uint8_t> loaded;
    const int64_t now = static_cast<int64_t>(std::time(nullptr));
    t.Expect(info.played == 0u, "a 0.4.0 state says nothing about playing time");
    t.Expect(info.used && info.name.empty() && info.pixels.empty() && std::abs(info.time - now) < 60,
        "a 0.4.0 state shows its file time and no picture");
    t.Expect(ReadSlotState(first, loaded, error) && loaded == state, "a 0.4.0 state reads back whole");
    t.Expect(RenameSlot(first, "Before the boss", error) && ReadSlotState(first, loaded, error) && loaded == state &&
        ReadSlotInfo(first).name == "Before the boss" && ReadSlotInfo(first).time == info.time,
        "naming a 0.4.0 state keeps the state and its time");

    // A 4x2 frame becomes 2x1: each pixel the average of a 2x2 block.
    const std::vector<uint32_t> frame = {0xFF0000FFu, 0xFF0000FFu, 0xFF101010u, 0xFF101010u,
                                         0xFF000001u, 0xFF000001u, 0xFF303030u, 0xFF303030u};
    SlotInfo fresh;
    fresh.time = 1234567890;
    fresh.played = 7265u;
    SetSlotPicture(fresh, frame.data(), 4u, 2u);
    t.Expect(fresh.width == 2u && fresh.height == 1u && fresh.pixels == std::vector<uint32_t>{0xFF000080u, 0xFF202020u},
        "the picture is a half-size copy of the frame");
    fresh.name = std::string(kMaxSlotName - 1u, 'x') + "\xC3\xA9"; // the limit falls inside the last character
    const auto third = SlotPath(first, 3);
    t.Expect(WriteSlot(third, state, fresh, error) && ReadSlotState(third, loaded, error) && loaded == state,
        "a slot gives back exactly the state it was given");
    info = ReadSlotInfo(third);
    t.Expect(info.time == 1234567890 && info.pixels == fresh.pixels && info.name == std::string(kMaxSlotName - 1u, 'x'),
        "picture, time and name come back, the name cut between characters");
    t.Expect(ReadSlotInfo(first).name == "Before the boss", "slots do not touch each other");
    t.Expect(info.played == 7265u && RenameSlot(third, "later", error) && ReadSlotInfo(third).played == 7265u && ReadSlotInfo(third).time == 1234567890,
        "the playing time comes back, and a new name leaves it alone");
    // 0.5 wrote zero where the playing time is now. The footer keeps its size and everything else its place.
    std::vector<uint8_t> older = ReadBytes(third);
    t.Expect(older.size() == state.size() + 4u * fresh.pixels.size() + 5u + 40u && older[older.size() - 12u] == (7265u & 0xFFu), "the file has the layout 0.5 reads");
    std::fill_n(older.end() - 12, 4, uint8_t{0});
    WriteFile(third, older);
    info = ReadSlotInfo(third);
    t.Expect(info.played == 0u && info.name == "later" && info.pixels == fresh.pixels && ReadSlotState(third, loaded, error) && loaded == state,
        "a 0.5 slot loads whole, without a playing time");
    t.Expect(PlaytimeText(59) == "under 1 min" && PlaytimeText(3599) == "59 min" && PlaytimeText(7265) == "2 h 1 min", "playing time in words");

    // A torn file: no footer, so the core sees the bytes as they are and its checksum refuses them.
    std::vector<uint8_t> bytes;
    t.Expect(emugbds::core::ReadWholeFile(third, bytes, error), "the slot file reads");
    bytes.resize(bytes.size() - 7u);
    WriteFile(third, bytes);
    t.Expect(ReadSlotState(third, loaded, error) && loaded == bytes && ReadSlotInfo(third).pixels.empty(),
        "a torn slot file is not mistaken for a complete one");
    t.Expect(!RenameSlot(dir / "none.state", "x", error) && !std::filesystem::exists(dir / "none.state"),
        "naming an empty slot creates nothing");
    bool leftovers = false;
    for (const auto& entry : std::filesystem::directory_iterator(dir)) {
        leftovers |= entry.path().extension() == ".tmp";
    }
    t.Expect(!leftovers, "writing slots leaves no temporary files");
    std::filesystem::remove_all(dir);
}

void TestGbSession(TestContext& t) {
    using namespace emugbds;
    const auto dir = MakeTempRoot() / "gb-session";
    const auto rom = dir / "clock.gbc";
    WriteFile(rom, BuildSyntheticGbRom(true, true));
    std::string error;
    runtime::BootConfig config;
    config.gb_rom_path = rom;
    auto first = frontend::Session::Start(config, error);
    t.Expect(first != nullptr, "GBC session starts: " + error);
    if (!first) return;
    t.Expect(first->gb().core().model() == ingb::GbModel::Cgb && first->gb().header().rtc,
        "CGB cartridge and clock are exposed");
    t.Expect(first->locks().Holds(rom) && first->locks().Holds(dir / "clock.rtc"), "stem lock protects RAM and RTC together");
    auto second = frontend::Session::Start(config, error);
    t.Expect(second && second->config().save_in_memory && second->battery().path().empty(), "second window detaches saves");
    if (second) {
        auto& cart = const_cast<ingb::Cartridge&>(second->gb().core().bus().cartridge());
        cart.Write8(0x0000, 0x0A); cart.Write8(0xA000, 0x56);
        cart.Write8(0x4000, 8); cart.Write8(0xA000, 12);
        t.Expect(second->kernel().active_core()->FlushSave(error) && !std::filesystem::exists(dir / "clock.sav") &&
            !std::filesystem::exists(dir / "clock.rtc"), "in-memory sessions detach RAM and RTC writes");
    }
    second.reset();
    // Cartridge writes pass through the same BatteryFile and Save Vault as the other cores.
    auto& cart = const_cast<ingb::Cartridge&>(first->gb().core().bus().cartridge());
    cart.Write8(0x0000, 0x0A); cart.Write8(0xA000, 0x12);
    t.Expect(first->kernel().active_core()->FlushSave(error), "GB battery flushes");
    first.reset();
    first = frontend::Session::Start(config, error);
    t.Expect(first != nullptr, "GB session restarts with its save");
    if (first) {
        auto& next = const_cast<ingb::Cartridge&>(first->gb().core().bus().cartridge());
        next.Write8(0x0000, 0x0A);
        t.Expect(next.Read8(0xA000) == 0x12, "GB battery survives restart");
        next.Write8(0xA000, 0x34);
        t.Expect(first->kernel().active_core()->FlushSave(error) && !core::ListVault(dir / "clock.sav").empty(),
            "GB overwrites archive the previous save");
    }
    first.reset();
    std::vector<uint8_t> dmg_boot(256, 0), cgb_boot(2304, 0);
    dmg_boot[0] = cgb_boot[0] = 0xC3; // JP 0000h keeps this synthetic boot ROM mapped.
    WriteFile(dir / "dmg.bin", dmg_boot); WriteFile(dir / "cgb.bin", cgb_boot);
    config.gb_boot_rom_path = dir / "dmg.bin";
    config.gbc_boot_rom_path = dir / "cgb.bin";
    for (bool color : {false, true}) {
        config.gb_rom_path = dir / (color ? "color.gbc" : "mono.gb");
        WriteFile(*config.gb_rom_path, BuildSyntheticGbRom(color));
        auto booted = frontend::Session::Start(config, error);
        t.Expect(booted && booted->gb().core().bus().boot_mapped() &&
            booted->gb().core().model() == (color ? ingb::GbModel::Cgb : ingb::GbModel::Dmg),
            "runtime selects the boot ROM for the cartridge model: " + error);
    }
    for (const char* a : {".gb", ".gbc", ".gba", ".nds"}) {
        const auto one = dir / (std::string("shared") + a);
        WriteFile(one, {0});
        for (const char* b : {".gb", ".gbc", ".gba", ".nds"}) {
            if (std::string(a) == b) continue;
            const auto other = dir / (std::string("shared") + b);
            WriteFile(other, {0});
            t.Expect(!boot::SharedSaveWarning(one).empty(), std::string(a) + " detects shared saves with " + b);
            std::filesystem::remove(other);
        }
        std::filesystem::remove(one);
    }
    WriteFile(dir / "boot.bin", std::vector<uint8_t>(256, 0));
    t.Expect(!boot::CheckSystemFile(dir / "boot.bin", boot::SystemFile::GbBoot).error.empty(), "blank GB boot ROM is refused");
    WriteFile(dir / "boot.bin", BuildBytes(256, 1));
    t.Expect(boot::CheckSystemFile(dir / "boot.bin", boot::SystemFile::GbBoot).error.empty() &&
        !boot::CheckSystemFile(dir / "boot.bin", boot::SystemFile::GbcBoot).error.empty(), "boot ROM sizes are checked");
    frontend::Settings settings, loaded;
    settings.gb_scale = 5; settings.gb_boot_rom = "dmg.bin"; settings.gbc_boot_rom = "cgb.bin";
    settings.ds_layout = frontend::DsLayout::Hybrid;
    settings.ds_rotation = 90;
    settings.ds_3d_scale = 3;
    settings.ds_3d_texture_filter = true;
    t.Expect(!settings.ds_custom_textures && !settings.ds_dump_textures, "texture packs and dumps are off at first");
    settings.ds_custom_textures = settings.ds_dump_textures = true;
    settings.slot2_accessory = core::Slot2Accessory::EasyPiano;
    frontend::GameOverrides ov;
    ov.video_filter = frontend::VideoFilter::LcdGrid;
    ov.color_correction = true;
    ov.lcd_ghosting = true;
    ov.ds_3d_scale = 2;
    ov.ds_3d_texture_filter = true;
    ov.ds_custom_textures = false;
    ov.ds_rotation = 270;
    settings.games["C:/roms/demo.nds"] = ov;
    t.Expect(settings.Save(dir / "settings.ini", error) && loaded.Load(dir / "settings.ini", error) && loaded.gb_scale == 5 &&
        loaded.gb_boot_rom == "dmg.bin" && loaded.gbc_boot_rom == "cgb.bin" &&
        loaded.ds_layout == frontend::DsLayout::Hybrid && loaded.ds_rotation == 90 &&
        loaded.ds_3d_scale == 3 && loaded.ds_3d_texture_filter && loaded.ds_custom_textures && loaded.ds_dump_textures &&
        loaded.slot2_accessory == core::Slot2Accessory::EasyPiano &&
        loaded.games.count("C:/roms/demo.nds") == 1u &&
        loaded.games["C:/roms/demo.nds"].video_filter == frontend::VideoFilter::LcdGrid &&
        loaded.games["C:/roms/demo.nds"].color_correction == true &&
        loaded.games["C:/roms/demo.nds"].lcd_ghosting == true &&
        loaded.games["C:/roms/demo.nds"].ds_3d_scale == 2 &&
        loaded.games["C:/roms/demo.nds"].ds_3d_texture_filter == true &&
        loaded.games["C:/roms/demo.nds"].ds_custom_textures == false &&
        loaded.games["C:/roms/demo.nds"].ds_rotation == 270, "GB, HD 3D, layout, rotation, Slot-2, and per-game settings persist");
    std::filesystem::remove_all(dir);
}

// What the system says this process has allocated; 0 where it is not asked.
uint64_t PrivateBytes() {
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS_EX memory{};
    GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), sizeof(memory));
    return memory.PrivateUsage;
#else
    return 0u;
#endif
}

void TestRewindAndCheats(TestContext& t) {
    // 1. Lossless XOR-RLE RewindBuffer
    frontend::RewindBuffer rw;
    rw.Configure(10u);
    std::vector<uint8_t> s0(4096u, 0x11u);
    std::vector<uint8_t> s1 = s0; s1[100] = 0x22u; s1[101] = 0x33u;
    std::vector<uint8_t> s2 = s1; s2[2000] = 0x44u;
    rw.Push(s0);
    rw.Push(s1);
    rw.Push(s2);
    t.Expect(rw.count() == 2u && rw.memory_bytes() < s0.size() * 2u, "RewindBuffer compresses deltas far below raw state size");
    std::vector<uint8_t> out;
    t.Expect(rw.Pop(out) && out == s1, "first rewind pop restores s1 exactly");
    t.Expect(rw.Pop(out) && out == s0, "second rewind pop restores s0 exactly");
    t.Expect(!rw.Pop(out), "rewinding past oldest snapshot returns false");

    // The cap is about allocated memory: 250 nearly equal 4 MiB states need about 32 KiB each, and all of them fit.
    constexpr size_t kCap = 16u * 1024u * 1024u;
    rw.Clear();
    rw.Configure(1000u, kCap);
    std::vector<uint8_t> big(4u * 1024u * 1024u, 0x5Au);
    const uint64_t private_before = PrivateBytes();
    size_t most = 0u;
    for (uint32_t i = 0u; i < 250u; ++i) {
        big[i * 4001u] ^= 0xFFu;
        rw.Push(big);
        most = std::max(most, rw.memory_bytes());
    }
    t.Expect(rw.count() == 249u && most <= kCap, "small deltas do not hold on to spare capacity");
    t.Expect(PrivateBytes() <= private_before + 2u * kCap, "and the process does not grow past the cap either");
    uint32_t noise = 1u;
    std::vector<uint8_t> before_last;
    for (uint32_t i = 0u; i < 250u; ++i) {
        before_last = big;
        for (size_t at = 0u; at < 1200000u; ++at) {
            noise = noise * 1664525u + 1013904223u;
            big[at] = static_cast<uint8_t>(noise >> 24u);
        }
        rw.Push(big);
        most = std::max(most, rw.memory_bytes());
    }
    t.Expect(most <= kCap && rw.count() >= 5u && rw.count() < 249u, "large deltas push out the oldest ones within the cap");
    t.Expect(rw.Pop(out) && out == before_last, "and rewinding is still exact");
    rw.Clear();
    t.Expect(rw.memory_bytes() == 0u, "a cleared buffer keeps no memory");

    // 2. CheatEngine: GB GameShark, GBA CodeBreaker, and DS Action Replay (0/1/2/5/B/C/D/E opcodes)
    std::vector<uint8_t> ram(0x10000u, 0u);
    auto make_mem = [&](uint32_t base) {
        core::CheatMemory m{};
        m.read8 = [&ram, base](uint32_t a) -> uint8_t { return (a >= base && a - base < ram.size()) ? ram[a - base] : 0u; };
        m.read16 = [&ram, base](uint32_t a) -> uint16_t {
            const uint8_t lo = (a >= base && a - base < ram.size()) ? ram[a - base] : 0u;
            const uint8_t hi = (a + 1u >= base && a + 1u - base < ram.size()) ? ram[a + 1u - base] : 0u;
            return static_cast<uint16_t>(lo | (uint16_t(hi) << 8u));
        };
        m.read32 = [&ram, base](uint32_t a) -> uint32_t {
            uint32_t v = 0u;
            for (uint32_t i = 0u; i < 4u; ++i) {
                if (a + i >= base && a + i - base < ram.size()) v |= uint32_t(ram[a + i - base]) << (i * 8u);
            }
            return v;
        };
        m.write8 = [&ram, base](uint32_t a, uint8_t v) { if (a >= base && a - base < ram.size()) ram[a - base] = v; };
        m.write16 = [&ram, base](uint32_t a, uint16_t v) {
            if (a >= base && a - base < ram.size()) ram[a - base] = static_cast<uint8_t>(v);
            if (a + 1u >= base && a + 1u - base < ram.size()) ram[a + 1u - base] = static_cast<uint8_t>(v >> 8u);
        };
        m.write32 = [&ram, base](uint32_t a, uint32_t v) {
            for (uint32_t i = 0u; i < 4u; ++i) {
                if (a + i >= base && a + i - base < ram.size()) ram[a + i - base] = static_cast<uint8_t>(v >> (i * 8u));
            }
        };
        return m;
    };

    // GB GameShark: 01 63 34 C0 -> write 0x63 to 0xC034
    auto gb_mem = make_mem(0xC000u);
    core::CheatEngine::Apply(core::EmuMode::GB, {{"HP", "016334C0", true}}, gb_mem);
    t.Expect(gb_mem.read8(0xC034u) == 0x63u, "GB GameShark writes byte to little-endian WRAM address");

    // GBA conditional + 16-bit write
    std::fill(ram.begin(), ram.end(), 0u);
    auto gba_mem = make_mem(0x02000000u);
    gba_mem.write16(0x02000010u, 0x0005u);
    core::CheatEngine::Apply(core::EmuMode::GBA, {{"Cond", "D0000010 0005\n82000020 03E7", true}}, gba_mem);
    t.Expect(gba_mem.read16(0x02000020u) == 999u, "GBA conditional 16-bit cheat applies when match holds");

    // Known answers generated from the published AR v3 encryption equations.
    const std::string ar3 =
        "6CA22FC4 86FE7743\n" // write 12345678 to 02000040
        "C7C99C00 099F3A8A\n" // if that 32-bit word matches
        "6F628B60 D5A3DFE4\n" // slide 16 bits starting at 02000050
        "3A173D17 4BAEA592";   // AA, AC, AE
    core::CheatEngine::Apply(core::EmuMode::GBA, {{"Encrypted AR3", ar3, true}}, gba_mem);
    t.Expect(core::CheatEngine::ParseLineCount(core::EmuMode::GBA, ar3) == 4u &&
        gba_mem.read32(0x02000040u) == 0x12345678u && gba_mem.read16(0x02000050u) == 0xAAu &&
        gba_mem.read16(0x02000052u) == 0xACu && gba_mem.read16(0x02000054u) == 0xAEu,
        "standard-key AR v3 decrypts and executes 32-bit writes, conditions and 16-bit slides");

    const std::string ar3_raw =
        "AR3RAW\n"
        "00200060 0000017F\n" // fill two bytes
        "02200062 00001357\n"
        "08200060 00000000\n" // false: skip the whole slide, including its payload
        "00000000 84200068\n"
        "04200070 01010001\n" // payload would be a RAM write if interpreted as a command
        "88200060 00000000\n" // false block with an else
        "04200074 FFFFFFFF\n"
        "00000000 60000000\n"
        "04200074 76543210\n"
        "00000000 40000000";
    core::CheatEngine::Apply(core::EmuMode::GBA, {{"Decrypted AR3", ar3_raw, true}}, gba_mem);
    t.Expect(core::CheatEngine::ParseLineCount(core::EmuMode::GBA, ar3_raw) == 10u &&
        gba_mem.read32(0x02000060u) == 0x13577F7Fu && gba_mem.read32(0x02000068u) == 0u &&
        gba_mem.read32(0x02000070u) == 0u && gba_mem.read32(0x02000074u) == 0x76543210u,
        "decrypted v3 fills RAM, skips slide payloads and executes else blocks");

    const std::string collision = "0302B7A2 775983B9";
    auto iwram = make_mem(0x03020000u);
    core::CheatEngine::Apply(core::EmuMode::GBA, {{"Literal IWRAM", collision, true}}, iwram);
    t.Expect(iwram.read32(0x0302B7A0u) == 0x775983B9u, "untagged 03 with an eight-digit value is a raw word write");
    core::CheatEngine::Apply(core::EmuMode::GBA,
        {{"Explicit AR3", "AR3\n" + collision, true}, {"Literal EWRAM", "02000084 89ABCDEF", true}}, gba_mem);
    t.Expect(gba_mem.read32(0x02000080u) == 0xB3u && gba_mem.read32(0x02000084u) == 0x89ABCDEFu,
        "AR3 resolves the raw-address collision and untagged 02 stays a raw word write");

    // DS Action Replay: 32-bit write, 32-bit equal conditional, pointer deref (B), loop (C/D1), E-patch block
    std::fill(ram.begin(), ram.end(), 0u);
    auto ds_mem = make_mem(0x02000000u);
    ds_mem.write32(0x02000100u, 0x02000200u);
    const std::string ar_code =
        "02000040 12345678\n"
        "52000040 12345678\n"
        "B2000100 00000000\n"
        "10000004 0000BEEF\n"
        "D2000000 00000000\n"
        "E2000300 00000006\n"
        "AABBCCDD 0000EEFF\n";
    core::CheatEngine::Apply(core::EmuMode::DS, {{"ARDS", ar_code, true}}, ds_mem);
    t.Expect(ds_mem.read32(0x02000040u) == 0x12345678u &&
        ds_mem.read16(0x02000204u) == 0xBEEFu &&
        ds_mem.read8(0x02000300u) == 0xDDu && ds_mem.read8(0x02000305u) == 0xEEu,
        "DS Action Replay executes 0/5/B/1/D2/E opcodes cleanly");

    // Malformed codes change nothing and are not counted as valid lines.
    const auto refused = [&](core::EmuMode mode, uint32_t base, const std::string& code) {
        std::fill(ram.begin(), ram.end(), 0u);
        core::CheatEngine::Apply(mode, {{"Bad", code, true}}, make_mem(base));
        return core::CheatEngine::ParseLineCount(mode, code) == 0u &&
            std::all_of(ram.begin(), ram.end(), [](uint8_t byte) { return byte == 0u; });
    };
    t.Expect(refused(core::EmuMode::GB, 0u, "FFA501C0") && refused(core::EmuMode::GB, 0u, "01A50080") && refused(core::EmuMode::GB, 0u, "01A500E0"),
        "GameShark codes of another type or outside cartridge and work RAM are refused");
    std::fill(ram.begin(), ram.end(), 0u);
    core::CheatEngine::Apply(core::EmuMode::GB, {{"Edges", "011100A0\n0122FFDF", true}}, make_mem(0u));
    t.Expect(ram[0xA000u] == 0x11u && ram[0xDFFFu] == 0x22u, "both ends of that range work");
    t.Expect(refused(core::EmuMode::GBA, 0x02000000u, "82006002 A55A garbage") && refused(core::EmuMode::GBA, 0x02000000u, "82006002"),
        "GBA lines with something after the value, or without one, are refused");
    t.Expect(refused(core::EmuMode::GBA, 0x02000000u, "AR3RAW\n00000000 82200050") &&
        refused(core::EmuMode::GBA, 0x02000000u, "AR3\n6F628B60 D5A3DFE4\n3A173D17 4BAEA59G") &&
        refused(core::EmuMode::GBA, 0x02000000u, "AR3RAW\n04A00070 DEADBEEF"),
        "GBA v3 refuses incomplete slides, malformed payloads and reserved address bits");
    t.Expect(refused(core::EmuMode::DS, 0x02000000u, "02006004"), "an Action Replay line without a value is refused");
    t.Expect(refused(core::EmuMode::DS, 0x02000000u, "E2000300 00000010\nAABBCCDD 11223344") && refused(core::EmuMode::DS, 0x02000000u, "E2000300 FFFFFFFF") &&
        refused(core::EmuMode::DS, 0x02000000u, "E2000300 00000010\nAABBCCDD 11223344\n55667788") &&
        refused(core::EmuMode::DS, 0x02000000u, "E2000300 00000010\nAABBCCDD 11223344\n5566778G 00000000"), "a cut-off patch block is not applied in part");
    std::fill(ram.begin(), ram.end(), 0u);
    core::CheatEngine::Apply(core::EmuMode::GBA, {{"Shift", "D0000010 0005\n82000020 03E7 garbage\n82000030 0007", true}}, make_mem(0x02000000u));
    t.Expect(ram[0x20u] == 0u && ram[0x30u] == 7u, "a condition skips the malformed line after it, not the next good one");
    std::fill(ram.begin(), ram.end(), 0u);
    core::CheatEngine::Apply(core::EmuMode::DS, {{"Typo", "E2000300 00000008\nAABBCCDG 11223344\n02000040 00000009", true}}, make_mem(0x02000000u));
    t.Expect(ram[0x300u] == 0u && ram[0x40u] == 9u, "a typo in a patch block does not make the next code its data");
    std::fill(ram.begin(), ram.end(), 0u);
    core::CheatEngine::Apply(core::EmuMode::GBA, {{"Titled", "D0000010 0000\nInfinite Health\n82000020 0007\n", true}}, make_mem(0x02000000u));
    t.Expect(ram[0x20u] == 7u, "a title between codes is still ignored");

    // GBA CodeBreaker master code (0000xxxx) must not corrupt EWRAM, and 42xxxxxx slide code writes stepped values without misreading line 2.
    std::fill(ram.begin(), ram.end(), 0xAAu);
    core::CheatEngine::Apply(core::EmuMode::GBA, {{"MasterAndSlide", "00006777 000A\n42000040 0010\n00010003 0002", true}}, make_mem(0x02000000u));
    t.Expect(ram[0x6777u] == 0xAAu && ram[0x0016u] == 0xAAu &&
        ram[0x40u] == 0x10u && ram[0x42u] == 0x11u && ram[0x44u] == 0x12u,
        "GBA master codes do not corrupt RAM and 42xxxxxx slide codes execute cleanly");
    const std::string legacy = "DEADFACE 00000000\n320000A0 0067\n720000A0 AA67\n220000A4 00345678";
    core::CheatEngine::Apply(core::EmuMode::GBA, {{"CodeBreaker", legacy, true}}, gba_mem);
    t.Expect(core::CheatEngine::ParseLineCount(core::EmuMode::GBA, legacy) == 4u &&
        gba_mem.read16(0x020000A0u) == 0xAA67u && gba_mem.read32(0x020000A4u) == 0x00345678u,
        "CodeBreaker retains seed, byte write, comparison and eight-digit value handling");

    // GBC banked WRAM GameShark (9xVVAAAA) switches SVBK around the write and restores it.
    uint8_t svbk = 1u;
    std::array<uint8_t, 8> banked_d4ed{};
    core::CheatMemory gbc_mem{};
    gbc_mem.read8 = [&](uint32_t a) -> uint8_t { return a == 0xFF70u ? svbk : (a == 0xD4EDu ? banked_d4ed[svbk & 7u] : 0u); };
    gbc_mem.read16 = [&](uint32_t) -> uint16_t { return 0u; };
    gbc_mem.read32 = [&](uint32_t) -> uint32_t { return 0u; };
    gbc_mem.write8 = [&](uint32_t a, uint8_t v) {
        if (a == 0xFF70u) svbk = (v & 7u) == 0u ? 1u : (v & 7u);
        else if (a == 0xD4EDu) banked_d4ed[svbk & 7u] = v;
    };
    gbc_mem.write16 = [&](uint32_t, uint16_t) {};
    gbc_mem.write32 = [&](uint32_t, uint32_t) {};
    core::CheatEngine::Apply(core::EmuMode::GB, {{"Banked", "920FEDD4", true}}, gbc_mem);
    t.Expect(banked_d4ed[2] == 0x0Fu && banked_d4ed[1] == 0u && svbk == 1u,
        "GBC 9x GameShark writes the requested WRAM bank and restores SVBK");
    const std::string game_genie = "A51-23F\n00A17BC49\n01A500C0\nC001:22\n00A-17B-CB9\n000-007";
    t.Expect(core::CheatEngine::ParseLineCount(core::EmuMode::GB, game_genie) == 4u,
        "GB counts valid Game Genie, GameShark and raw codes and rejects bad checks and addresses");
    const auto patches = core::CheatEngine::GbRomPatches({{"GB mixed", game_genie, true}});
    t.Expect(patches.size() == 2u && patches[0].address == 0x0123u && patches[0].value == 0xA5u &&
        !patches[0].has_compare && patches[1].address == 0x4A17u && patches[1].value == 0u &&
        patches[1].has_compare && patches[1].compare == 0xC8u, "six-digit and nine-digit Game Genie decoding");

    // .cht file persistence
    const auto dir = FreshFolder("cheats-test");
    std::string error;
    std::vector<core::CheatEntry> saved = {{"Widescreen", "E2000300 00000004\n11223344 00000000", true}, {"Disabled", "02000000 00000001", false}};
    std::vector<core::CheatEntry> loaded;
    t.Expect(core::CheatEngine::SaveFile(dir / "game.cht", saved, error) &&
        core::CheatEngine::LoadFile(dir / "game.cht", loaded, error) &&
        loaded.size() == 2u && loaded[0].name == "Widescreen" && loaded[0].enabled && !loaded[1].enabled,
        "cheat files save and load cleanly");
    const auto dsi_title = dir / core::CheatEngine::DsiTitleFileName(0x0003000441424344ull);
    const auto dsi_other = dir / core::CheatEngine::DsiTitleFileName(0x00030015484E4245ull);
    t.Expect(dsi_title.filename() == "DSi-0003000441424344.cht" &&
        core::CheatEngine::SaveFile(dsi_title, saved, error) &&
        core::CheatEngine::LoadFile(dsi_other, loaded, error) && loaded.empty() &&
        core::CheatEngine::LoadFile(dsi_title, loaded, error) && loaded.size() == 2u &&
        core::CheatEngine::LoadFile(dir / "DSi menu.cht", loaded, error) && loaded.empty(),
        "switching DSi cheat files clears old cheats, including when the destination file is absent");
    std::filesystem::remove_all(dir);
}

void TestDsPeripheralsSettings(TestContext& t) {
    const auto path = FreshFolder("ds-peripherals-settings") / "emugbds.ini";
    frontend::Settings settings;
    t.Expect(!settings.dldi_enabled, "default settings leave DLDI patching off without an image");
    settings.dldi_enabled = true;
    settings.dsi_sd_card = false;
    settings.dsi_sd_image = "virtual cards/homebrew.img";
    settings.dsi_sd_write_back = true;
    std::string error;
    for (const auto accessory : {core::Slot2Accessory::Paddle, core::Slot2Accessory::Slide}) {
        settings.slot2_accessory = accessory;
        frontend::Settings loaded;
        t.Expect(settings.Save(path, error) && loaded.Load(path, error) && loaded.slot2_accessory == accessory &&
            loaded.dldi_enabled && !loaded.dsi_sd_card && loaded.dsi_sd_image == settings.dsi_sd_image &&
            loaded.dsi_sd_write_back, "the accessory and shared SD settings survive an INI round-trip");
    }
}

} // namespace

std::vector<NamedTest> FrontendTests() {
    return {
        {"gb_session", &TestGbSession},
        {"rewind_and_cheats", &TestRewindAndCheats},
        {"frontend_settings", &TestFrontendSettings},
        {"ds_peripherals_settings", &TestDsPeripheralsSettings},
        {"controller_profiles", &TestControllerProfiles},
        {"save_slots", &TestSaveSlots},
        {"save_ownership", &TestSaveOwnership},
        {"save_vault", &TestSaveVault},
        {"session_locks", &TestSessionLocks},
        {"slot2_check", &TestSlot2Check},
        {"save_write_failure", &TestSaveWriteFailure},
        {"file_checks", &TestFileChecks},
        {"frame_stats", &TestFrameStats},
        {"usage_monitor", &TestUsageMonitor},
#ifdef _WIN32
        {"timer_resolution", &TestTimerResolution},
#endif
        {"log_file", &TestLogFile},
        {"rom_image", &TestRomImage},
    };
}

} // namespace emugbds::tests
