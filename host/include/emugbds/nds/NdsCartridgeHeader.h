#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>

namespace emugbds::nds {

struct NdsCartridgeHeaderInfo {
    std::string title;
    std::string game_code;
    std::string maker_code;

    uint8_t unit_code = 0;
    uint8_t device_type = 0;
    uint8_t device_capacity = 0;
    uint8_t rom_version = 0;
    uint8_t autostart = 0;

    uint32_t arm9_rom_offset = 0;
    uint32_t arm9_entry_address = 0;
    uint32_t arm9_ram_address = 0;
    uint32_t arm9_size = 0;

    uint32_t arm7_rom_offset = 0;
    uint32_t arm7_entry_address = 0;
    uint32_t arm7_ram_address = 0;
    uint32_t arm7_size = 0;

    uint32_t used_size = 0; // of the whole ROM (080h)

    uint8_t dsi_flags = 0;
    uint8_t dsi_application_flags = 0;
    uint8_t dsi_wramcnt = 0;
    uint32_t arm9i_rom_offset = 0, arm9i_load_address = 0, arm9i_size = 0;
    uint32_t arm7i_rom_offset = 0, arm7i_load_address = 0, arm7i_size = 0;
    // MBK6..8 are local registers, so both processor views are retained.
    std::array<uint32_t, 9> mbk{};
    std::array<uint32_t, 3> arm7_mbk{};
    std::array<uint32_t, 2> modcrypt_offset{}, modcrypt_size{};
    uint64_t title_id = 0;
    bool has_dsi_header = false;

    bool has_dual_arm_payload = false;
};

// Inspect a caller-owned executable without making a temporary host file.
bool InspectNdsCartridgeHeader(const uint8_t* bytes, size_t size,
    NdsCartridgeHeaderInfo& info, std::string& error);

bool InspectNdsCartridgeHeader(
    const std::filesystem::path& rom_path,
    NdsCartridgeHeaderInfo& info,
    std::string& error);

// The game's 32x32 icon as the DS menu shows it: R, G, B, A bytes, top line first (GBATEK "DS Cartridge Icon/Title").
// False when the ROM has none, or it is out of the file or empty.
bool ReadNdsBannerIcon(const std::filesystem::path& path, std::array<uint32_t, 32 * 32>& out_rgba);

} // namespace emugbds::nds
