#include "emugbds/boot/BootPolicy.h"

#include "emugbds/gba/GbaCartridgeHeader.h"
#include "emugbds/nds/NdsCartridgeHeader.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <fstream>
#include <string_view>
#include <system_error>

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

RomCheck CheckRom(const std::filesystem::path& rom, bool nds) {
    RomCheck check;
    const std::string name = rom.filename().u8string();
    std::error_code size_error;
    const uint64_t size = std::filesystem::file_size(rom, size_error);
    std::ifstream input(rom, std::ios::binary);
    if (size_error || !input.is_open()) {
        check.error = "Cannot open " + rom.u8string() + ". Check that the file is still there and may be read.";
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
    if (nds) {
        nds::NdsCartridgeHeaderInfo header;
        if (size < 0x200u || !nds::InspectNdsCartridgeHeader(rom, header, check.error)) {
            check.error = name + " is too small to be a DS ROM (" + std::to_string(size) + " bytes). Copy it again from your own cartridge.";
            return check;
        }
        const uint64_t needed = std::max(uint64_t{header.arm9_rom_offset} + header.arm9_size, uint64_t{header.arm7_rom_offset} + header.arm7_size);
        if (needed > size) {
            check.error = name + " is damaged or cut short: its programs end at byte " + std::to_string(needed) +
                ", but the file has only " + std::to_string(size) + ". Copy it again from your own cartridge.";
        } else if (header.used_size > size) {
            check.warning = name + " is shorter than its header says, so it may stop or misbehave later on.";
        }
        return check;
    }
    gba::GbaCartridgeHeaderInfo header;
    if (size < 0xC0u || !gba::InspectGbaCartridgeHeader(rom, header, check.error)) {
        check.error = name + " is too small to be a GBA ROM (" + std::to_string(size) + " bytes). Copy it again from your own cartridge.";
    } else if (!header.fixed_byte_valid) {
        check.warning = name + " has no valid GBA header, so it may be damaged or not a GBA game.";
    }
    return check;
}


void ResolveDefaultBootPaths(runtime::BootConfig& config, const std::vector<std::filesystem::path>& extra_roots,
                             std::vector<std::string>* problems) {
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

    if (problems != nullptr) {
        // Sizes from GBATEK. Some ARM9 BIOS dumps have the whole 32 KiB area.
        DropUnusable(config.gba_bios_path, "GBA BIOS", 0x4000u, 0x4000u, *problems);
        DropUnusable(config.nds_bios7_path, "DS ARM7 BIOS", 0x4000u, 0x4000u, *problems);
        DropUnusable(config.nds_bios9_path, "DS ARM9 BIOS", 0x1000u, 0x8000u, *problems);
        DropUnusable(config.nds_firmware_path, "DS firmware", 0x20000u, 0x80000u, *problems);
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
