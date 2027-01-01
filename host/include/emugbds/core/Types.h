#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

namespace emugbds::core {

enum class EmuMode {
    DS,
    GBA,
    GB,
};

struct GbRomPatch {
    uint16_t address;
    uint8_t value;
    uint8_t compare;
    bool has_compare;
};

enum class ModeHint {
    Auto,
    DS,
    GBA,
    GB,
};

enum class DsBootMode {
    Auto,
    DsFirmware,
    Direct,
};

enum class Slot2Accessory { Auto, None, RumblePak, MemoryExpansion, GuitarGrip, Paddle, MotionPak, EasyPiano, Slide };

struct BootRequest {
    int ds_3d_scale = 1;
    bool ds_3d_texture_filter = false;
    bool ds_widescreen = false;
    Slot2Accessory slot2_accessory = Slot2Accessory::Auto;
    ModeHint mode_hint = ModeHint::Auto;
    std::optional<std::filesystem::path> nds_rom_path;
    std::optional<std::filesystem::path> gba_rom_path;
    std::optional<std::filesystem::path> gb_rom_path;
    std::optional<std::filesystem::path> gb_boot_rom_path;
    std::optional<std::filesystem::path> gbc_boot_rom_path;
    std::optional<std::filesystem::path> slot2_rom_path;
    std::optional<std::filesystem::path> nds_bios7_path;
    std::optional<std::filesystem::path> nds_bios9_path;
    std::optional<std::filesystem::path> nds_firmware_path;
    std::optional<std::filesystem::path> dsi_bios7_path;
    std::optional<std::filesystem::path> dsi_bios9_path;
    std::optional<std::filesystem::path> dsi_firmware_path;
    std::optional<std::filesystem::path> dsi_nand_path;
    bool dsi_sd_card = true;
    bool dldi_enabled = false;
    std::string dsi_sd_image;
    bool dsi_sd_write_back = false; // guest writes go into dsi_sd_image when the game is closed
    DsBootMode ds_boot_mode = DsBootMode::Auto;
    // Start the DS menu even with a Slot-1 card; the firmware then boots whichever cartridge is picked.
    bool ds_menu = false;
    // Run the DS core in Nintendo DSi (TWL) hardware mode; original NAND is always read-only on disk.
    bool dsi_mode = false;
    // Direct-boot the DSi Launcher executable from TWLN NAND.
    bool dsi_menu = false;
    // DS wifi and the GB and GBA link cables talk to other emulator windows on this PC (UDP on 127.0.0.1).
    bool local_wireless = false;
    bool ds_wfc_enabled = false;
    std::string ds_wfc_dns;
    bool gba_wireless_adapter = false;
    std::string lan_peer_ip; // and on the PCs with these addresses (see inds::UdpWifiLink); empty: this PC only
    int lan_player_slot = 0; // 1..4: this window's place among them; 0: the first free one
    bool super_game_boy = true; // for .gb games made for it
    // Another window owns the save (Slot-1 card, firmware, or Slot-2 cartridge): load it, never write it.
    bool save_in_memory = false;
    bool firmware_save_in_memory = false;
    bool slot2_save_in_memory = false;
    bool trace_transition = false;
};

struct TransitionEvent {
    EmuMode from_mode;
    EmuMode to_mode;
    std::string reason;
};

} // namespace emugbds::core
