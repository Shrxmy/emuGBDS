#include "emugbds/boot/BootPolicy.h"

#include "emugbds/core/RomImage.h"
#include "emugbds/core/SaveFile.h"
#include "emugbds/gba/GbaCartridgeHeader.h"
#include "emugbds/ingba/Backup.h"
#include "emugbds/ingb/Cartridge.h"
#include "emugbds/inds/DsiNand.h"
#include "emugbds/nds/NdsCartridgeHeader.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <fstream>
#include <string_view>
#include <system_error>
#include <tuple>

namespace emugbds::boot {
namespace {

std::optional<std::filesystem::path> Find(const std::filesystem::path& relative,
                                          const std::vector<std::filesystem::path>& extra_roots) {
    std::error_code error;
    if (std::filesystem::exists(relative, error)) {
        return relative;
    }
    for (const std::filesystem::path& root : extra_roots) {
        const std::filesystem::path candidate = root / relative;
        if (std::filesystem::exists(candidate, error)) {
            return candidate;
        }
    }
    return std::nullopt;
}

void DropUnusable(std::optional<std::filesystem::path>& path, const char* what, uint64_t smallest, uint64_t largest,
                  std::vector<std::string>& problems) {
    if (!path.has_value()) {
        return;
    }
    std::error_code error;
    const uint64_t size = std::filesystem::file_size(*path, error);
    const std::string start = std::string(what) + " not used: " + path->u8string();
    if (error || !std::ifstream(*path, std::ios::binary).is_open()) {
        problems.push_back(start + " cannot be opened.");
    } else if (size < smallest || size > largest) {
        problems.push_back(start + " has " + std::to_string(size) + " bytes instead of " + std::to_string(smallest) +
            (largest != smallest ? " to " + std::to_string(largest) : std::string()) + ".");
    } else {
        return;
    }
    path.reset();
}

// The DS header's logo checksum, the same in every licensed ROM (GBATEK "DS Cartridge Header", 15Ch).
bool IsNdsRom(std::ifstream& input) {
    std::array<char, 2> checksum{};
    input.clear();
    input.seekg(0x15C);
    return input.read(checksum.data(), checksum.size()) && checksum == std::array<char, 2>{'\x56', '\xCF'};
}

} // namespace

std::optional<std::filesystem::path> DetectDefaultGbaBios(const std::vector<std::filesystem::path>& extra_roots) {
    return Find(std::filesystem::path("bios") / "gb-bios" / "gba_bios.bin", extra_roots);
}

std::optional<std::filesystem::path> DetectDefaultNdsBios7(const std::vector<std::filesystem::path>& extra_roots) {
    return Find(std::filesystem::path("bios") / "nds-bios" / "biosnds7.bin", extra_roots);
}

std::optional<std::filesystem::path> DetectDefaultNdsBios9(const std::vector<std::filesystem::path>& extra_roots) {
    return Find(std::filesystem::path("bios") / "nds-bios" / "biosnds9.bin", extra_roots);
}

std::optional<std::filesystem::path> DetectDefaultNdsFirmware(const std::vector<std::filesystem::path>& extra_roots) {
    return Find(std::filesystem::path("bios") / "nds-bios" / "dsfirmware.bin", extra_roots);
}

std::optional<std::filesystem::path> DetectDefaultDsiBios7(const std::vector<std::filesystem::path>& extra_roots) {
    auto path = Find(std::filesystem::path("bios") / "dsi-bios" / "biosdsi7.bin", extra_roots);
    return path ? path : Find(std::filesystem::path("bios") / "nds-bios" / "biosdsi7.bin", extra_roots);
}

std::optional<std::filesystem::path> DetectDefaultDsiBios9(const std::vector<std::filesystem::path>& extra_roots) {
    auto path = Find(std::filesystem::path("bios") / "dsi-bios" / "biosdsi9.bin", extra_roots);
    return path ? path : Find(std::filesystem::path("bios") / "nds-bios" / "biosdsi9.bin", extra_roots);
}

std::optional<std::filesystem::path> DetectDefaultDsiFirmware(const std::vector<std::filesystem::path>& extra_roots) {
    auto path = Find(std::filesystem::path("bios") / "dsi-bios" / "dsifirmware.bin", extra_roots);
    return path ? path : Find(std::filesystem::path("bios") / "nds-bios" / "dsifirmware.bin", extra_roots);
}

std::optional<std::filesystem::path> DetectDefaultDsiNand(const std::vector<std::filesystem::path>& extra_roots) {
    auto path = Find(std::filesystem::path("bios") / "dsi-bios" / "dsinand.bin", extra_roots);
    return path ? path : Find(std::filesystem::path("bios") / "nds-bios" / "dsinand.bin", extra_roots);
}

std::optional<std::filesystem::path> DetectDefaultGbBoot(const std::vector<std::filesystem::path>& roots) {
    auto path = Find(std::filesystem::path("bios") / "gb-bios" / "dmg_rom.bin", roots);
    return path ? path : Find(std::filesystem::path("bios") / "gb-bios" / "mgb_boot.bin", roots);
}

std::optional<std::filesystem::path> DetectDefaultGbcBoot(const std::vector<std::filesystem::path>& roots) {
    auto path = Find(std::filesystem::path("bios") / "gb-bios" / "cgb_boot.bin", roots);
    return path ? path : Find(std::filesystem::path("bios") / "gb-bios" / "cgb0_boot.bin", roots);
}

RomCheck CheckGbRom(const std::filesystem::path& rom) {
    RomCheck check;
    std::vector<uint8_t> bytes;
    if (!core::ReadWholeFile(rom, bytes, check.error, 1, 0x800000)) return check;
    ingb::Cartridge cartridge;
    if (!cartridge.Load(bytes, check.error)) return check;
    if (!cartridge.header().header_checksum_valid) {
        check.warning = rom.filename().u8string() + " has an invalid GB header checksum; a boot ROM may refuse it.";
    }
    return check;
}

RomCheck CheckRom(const std::filesystem::path& rom, bool nds) {
    std::string extension = rom.extension().u8string();
    std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (extension == ".gb" || extension == ".gbc") return CheckGbRom(rom);
    RomCheck check;
    const std::string name = rom.filename().u8string();
    std::error_code size_error;
    const uint64_t size = std::filesystem::file_size(rom, size_error);
    std::ifstream input(rom, std::ios::binary);
    if (size_error || !input.is_open()) {
        check.error = "Cannot open " + rom.u8string() + ". Check that the file is still there and may be read.";
        return check;
    }
    if (size > core::kMaxRomSize) {
        check.error = name + " is too large to be a ROM (" + std::to_string(size) + " bytes). The largest cartridges have 512 MiB.";
        return check;
    }
    std::array<char, 6> magic{};
    input.read(magic.data(), magic.size());
    const std::string_view start(magic.data(), magic.size());
    for (const std::string_view archive : {"PK\x03\x04", "7z\xBC\xAF", "Rar!", "\x1F\x8B\x08"}) {
        if (start.substr(0, archive.size()) == archive) {
            check.error = name + " is a compressed archive. Extract the ROM from it first.";
            return check;
        }
    }
    gba::GbaCartridgeHeaderInfo gba_header;
    const bool gba_rom = gba::InspectGbaCartridgeHeader(rom, gba_header, check.error) && gba_header.logo_valid && gba_header.fixed_byte_valid;
    check.error.clear(); // too short for one: said below
    if (nds) {
        if (gba_rom) {
            check.error = name + " is a GBA ROM, not a DS one. Give it the ending .gba to play it.";
            return check;
        }
        nds::NdsCartridgeHeaderInfo header;
        if (size < 0x200u || !nds::InspectNdsCartridgeHeader(rom, header, check.error)) {
            check.error = name + " is too small to be a DS ROM (" + std::to_string(size) + " bytes). Copy it again from your own cartridge.";
            return check;
        }
        const uint64_t needed = std::max(uint64_t{header.arm9_rom_offset} + header.arm9_size, uint64_t{header.arm7_rom_offset} + header.arm7_size);
        if (needed > size) {
            check.error = name + " is damaged or cut short: its programs end at byte " + std::to_string(needed) +
                ", but the file has only " + std::to_string(size) + ". Copy it again from your own cartridge.";
        } else if (header.unit_code == 3u) { // GBATEK "DS Cartridge Header", 012h
            check.warning = name + " is made for the Nintendo DSi only. Turn on Nintendo DSi mode in Settings > Nintendo DS (or pass --dsi) to run it.";
        } else if (header.used_size > size) {
            check.warning = name + " is shorter than its header says, so it may stop or misbehave later on.";
        }
        return check;
    }
    if (size < 0xC0u) {
        check.error = name + " is too small to be a GBA ROM (" + std::to_string(size) + " bytes). Copy it again from your own cartridge.";
    } else if (!gba_header.fixed_byte_valid && IsNdsRom(input)) {
        check.error = name + " is a DS ROM, not a GBA one. Give it the ending .nds to play it.";
    } else if (!gba_header.fixed_byte_valid) {
        check.warning = name + " has no valid GBA header, so it may be damaged or not a GBA game.";
    }
    return check;
}


RomCheck CheckSystemFile(const std::filesystem::path& file, SystemFile kind) {
    if (kind == SystemFile::DsiNand) {
        // Strictly read-only inspection (reads only the footer and MBR, never the whole 240 MiB image).
        RomCheck check;
        inds::DsiNand nand;
        if (!nand.Open(file, check.error)) {
            return check;
        }
        std::error_code size_error;
        const uint64_t size = std::filesystem::file_size(file, size_error);
        if (!nand.has_footer() && (size_error || size < 16ull * 1024ull * 1024ull)) {
            check.error = file.filename().u8string() + " is not a DSi NAND image (missing NO$GBA footer and smaller than 16 MiB).";
            return check;
        }
        if (!nand.identity()) {
            check.warning = file.filename().u8string() + " has no NO$GBA CID/ConsoleID footer; encrypted partitions cannot be unlocked.";
        } else if (!nand.VerifyDecryptedMbr()) {
            check.warning = file.filename().u8string() + " decrypted MBR signature is invalid; NAND footer or encryption may not match.";
        }
        return check;
    }
    if (kind == SystemFile::GbBoot || kind == SystemFile::GbcBoot) {
        RomCheck check;
        const size_t expected = kind == SystemFile::GbBoot ? 256u : 2304u;
        std::vector<uint8_t> bytes;
        if (!core::ReadWholeFile(file, bytes, check.error, 1, expected)) return check;
        if (bytes.size() != expected) check.error = file.filename().u8string() + " must have " + std::to_string(expected) + " bytes.";
        else if (std::all_of(bytes.begin(), bytes.end(), [&](uint8_t b) { return b == bytes[0]; }))
            check.error = file.filename().u8string() + " is blank.";
        return check;
    }
    if (kind == SystemFile::DsiBios) {
        RomCheck check;
        std::vector<uint8_t> bytes;
        if (!core::ReadWholeFile(file, bytes, check.error, 1, 0x10000u)) return check;
        const std::string name = file.filename().u8string();
        if (bytes.size() != 0x10000u) {
            check.error = name + " must have 65536 bytes.";
        } else if (std::all_of(bytes.begin(), bytes.end(), [&](uint8_t b) { return b == bytes[0]; })) {
            check.error = name + " is blank.";
        } else if (std::all_of(bytes.begin() + 0x8000, bytes.end(), [](uint8_t b) { return b == 0; })) {
            check.warning = name + " is a post-boot dump (upper 32 KiB Stage-1 area is blank): DSi games work, but the retail DSi menu needs full Stage-1 dumps for signature checks.";
        }
        return check;
    }
    const bool gba = kind == SystemFile::GbaBios;
    const size_t limit = (kind == SystemFile::DsFirmware || kind == SystemFile::DsiFirmware) ? core::kMaxFirmwareSize : core::kMaxBiosSize;
    // GBATEK, SWI 0Dh: the sum of all words of the BIOS, on a GBA and on a DS in GBA mode.
    constexpr uint32_t kGbaSum = 0xBAAE187Fu;
    RomCheck check;
    std::vector<uint8_t> bytes;
    if (!core::ReadWholeFile(file, bytes, check.error, sizeof(uint32_t), limit)) {
        return check;
    }
    const std::string name = file.filename().u8string();
    uint32_t sum = 0u;
    for (size_t i = 0u; i < bytes.size(); ++i) {
        sum += static_cast<uint32_t>(bytes[i]) << (i % 4u * 8u);
    }
    const bool gba_bios = sum == kGbaSum || sum == kGbaSum + 1u;
    if (std::all_of(bytes.begin(), bytes.end(), [&bytes](uint8_t byte) { return byte == bytes[0]; })) {
        check.error = name + " is blank. Dump it again, or remove it to use the built-in replacement.";
    } else if (!gba && gba_bios) {
        check.error = name + " is the BIOS of a GBA, not of a DS.";
    } else if (gba && !gba_bios) {
        check.warning = name + " is not a known GBA BIOS. If games do not start, remove it to use the built-in replacement.";
    }
    return check;
}


std::string CheckSlot2(const std::optional<std::filesystem::path>& nds, const std::filesystem::path& gba) {
    const std::string name = gba.filename().u8string();
    std::error_code error;
    if (!std::filesystem::is_regular_file(gba, error)) {
        return "Cannot find " + gba.u8string() + ". It may have been moved, or its drive is not connected.";
    }
    if (const RomCheck check = CheckRom(gba, false); !check.error.empty()) {
        return check.error;
    }
    const std::filesystem::path save = std::filesystem::path(gba).replace_extension(".sav");
    const std::string save_name = save.filename().u8string();
    if (nds.has_value() && core::SameSave(*nds, gba)) {
        return nds->filename().u8string() + " and " + name + " would both save to " + save_name +
            " and overwrite each other. Rename one of the ROMs, together with the .sav that belongs to it.";
    }
    const uint64_t size = std::filesystem::file_size(save, error);
    if (error) {
        return {}; // no save yet
    }
    core::RomImage image;
    std::string problem;
    if (!image.Load(gba, problem)) {
        return problem;
    }
    const ingba::BackupType chip = ingba::Backup::Detect(image);
    if (chip != ingba::BackupType::None && !ingba::Backup::ValidSize(chip, size)) {
        return save_name + " (" + std::to_string(size) + " bytes) does not fit the save chip of " + name +
            ". It may belong to another game, so it is not touched.";
    }
    return {};
}


std::string SharedSaveWarning(const std::filesystem::path& rom) {
    // Paths, not text: the folder can hold names that are not Unicode, and u8string throws on those.
    const auto lower_extension = [](const std::filesystem::path& path) {
        auto text = path.extension().native();
        for (auto& c : text) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        return std::filesystem::path(text);
    };
    const auto extension = lower_extension(rom);
    std::error_code error;
    const auto folder = rom.has_parent_path() ? rom.parent_path() : std::filesystem::path(".");
    for (std::filesystem::directory_iterator it(folder, error), end; !error && it != end; it.increment(error)) {
        const auto& other = it->path();
        const auto ext = lower_extension(other);
        if (ext == extension || (ext != ".gb" && ext != ".gbc" && ext != ".gba" && ext != ".nds") ||
            !core::SameSave(rom, other) || !it->is_regular_file(error)) continue;
        return rom.filename().u8string() + " and " + other.filename().u8string() + " share one save file, " +
            std::filesystem::path(rom).replace_extension(".sav").filename().u8string() +
            ". In-game saves for this cartridge will stay in memory and be lost on close. Rename one ROM and its own .sav before playing.";
    }
    return {};
}


void ResolveDefaultBootPaths(runtime::BootConfig& config, const std::vector<std::filesystem::path>& extra_roots,
                             std::vector<std::string>* problems) {
    if (!config.gb_boot_rom_path) config.gb_boot_rom_path = DetectDefaultGbBoot(extra_roots);
    if (!config.gbc_boot_rom_path) config.gbc_boot_rom_path = DetectDefaultGbcBoot(extra_roots);
    if (!config.gba_bios_path.has_value()) {
        config.gba_bios_path = DetectDefaultGbaBios(extra_roots);
    }
    if (!config.nds_bios7_path.has_value()) {
        config.nds_bios7_path = DetectDefaultNdsBios7(extra_roots);
    }
    if (!config.nds_bios9_path.has_value()) {
        config.nds_bios9_path = DetectDefaultNdsBios9(extra_roots);
    }
    if (!config.nds_firmware_path.has_value()) {
        config.nds_firmware_path = DetectDefaultNdsFirmware(extra_roots);
    }
    if (!config.dsi_bios7_path.has_value()) {
        config.dsi_bios7_path = DetectDefaultDsiBios7(extra_roots);
    }
    if (!config.dsi_bios9_path.has_value()) {
        config.dsi_bios9_path = DetectDefaultDsiBios9(extra_roots);
    }
    if (!config.dsi_firmware_path.has_value()) {
        config.dsi_firmware_path = DetectDefaultDsiFirmware(extra_roots);
    }
    if (!config.dsi_nand_path.has_value()) {
        config.dsi_nand_path = DetectDefaultDsiNand(extra_roots);
    }

    if (problems != nullptr) {
        for (auto [path, kind, name] : {std::make_tuple(&config.gb_boot_rom_path, SystemFile::GbBoot, "GB boot ROM"),
                 std::make_tuple(&config.gbc_boot_rom_path, SystemFile::GbcBoot, "GBC boot ROM")}) {
            if (*path) {
                const auto check = CheckSystemFile(**path, kind);
                if (!check.error.empty()) { problems->push_back(std::string(name) + " not used: " + check.error); path->reset(); }
            }
        }
        // Sizes from GBATEK. Some ARM9 BIOS dumps have the whole 32 KiB area.
        DropUnusable(config.gba_bios_path, "GBA BIOS", 0x4000u, 0x4000u, *problems);
        DropUnusable(config.nds_bios7_path, "DS ARM7 BIOS", 0x4000u, 0x4000u, *problems);
        DropUnusable(config.nds_bios9_path, "DS ARM9 BIOS", 0x1000u, 0x8000u, *problems);
        DropUnusable(config.nds_firmware_path, "DS firmware", 0x20000u, 0x80000u, *problems);
        DropUnusable(config.dsi_bios7_path, "DSi ARM7 BIOS", 0x10000u, 0x10000u, *problems);
        DropUnusable(config.dsi_bios9_path, "DSi ARM9 BIOS", 0x10000u, 0x10000u, *problems);
        DropUnusable(config.dsi_firmware_path, "DSi firmware", 0x20000u, 0x80000u, *problems);
        if (config.dsi_nand_path) {
            const auto check = CheckSystemFile(*config.dsi_nand_path, SystemFile::DsiNand);
            if (!check.error.empty()) {
                problems->push_back("DSi NAND not used: " + check.error);
                config.dsi_nand_path.reset();
            }
        }
    }

    if (config.ds_boot_mode != core::DsBootMode::Auto) {
        return;
    }

    if (config.nds_bios7_path.has_value() &&
        config.nds_bios9_path.has_value() &&
        config.nds_firmware_path.has_value()) {
        config.ds_boot_mode = core::DsBootMode::DsFirmware;
    } else {
        config.ds_boot_mode = core::DsBootMode::Direct;
    }
}

} // namespace emugbds::boot
