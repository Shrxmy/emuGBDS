#pragma once

#include "emugbds/core/Types.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace emugbds::runtime {

enum class RuntimeState {
    Uninitialized,
    Booting,
    Running,
    Transitioning,
    Stopped,
    Error,
};

enum class TransitionTrigger {
    CoreSignal,
    UserRequest,
    Unknown,
};

struct BootConfig {
    int ds_3d_scale = 1;
    bool ds_3d_texture_filter = false;
    core::Slot2Accessory slot2_accessory = core::Slot2Accessory::Auto;
    core::ModeHint mode_hint = core::ModeHint::Auto;
    std::optional<std::filesystem::path> nds_rom_path;
    std::optional<std::filesystem::path> gba_rom_path;
    std::optional<std::filesystem::path> gb_rom_path;
    std::optional<std::filesystem::path> gb_boot_rom_path;
    std::optional<std::filesystem::path> gbc_boot_rom_path;
    std::optional<std::filesystem::path> slot2_rom_path;
    std::optional<std::filesystem::path> gba_bios_path;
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
    core::DsBootMode ds_boot_mode = core::DsBootMode::Auto;
    bool ds_menu = false; // see core::BootRequest::ds_menu
    bool dsi_mode = false; // see core::BootRequest::dsi_mode
    bool dsi_menu = false; // see core::BootRequest::dsi_menu
    bool local_wireless = false; // see core::BootRequest::local_wireless
    bool ds_wfc_enabled = false;
    std::string ds_wfc_dns;
    bool gba_wireless_adapter = false;
    std::string lan_peer_ip; // see core::BootRequest::lan_peer_ip
    int lan_player_slot = 0; // see core::BootRequest::lan_player_slot
    bool super_game_boy = true; // see core::BootRequest::super_game_boy
    bool save_in_memory = false; // see core::BootRequest::save_in_memory
    bool firmware_save_in_memory = false;
    bool slot2_save_in_memory = false;
    bool trace_transition = false;
};

struct TransitionIntent {
    core::EmuMode from_mode = core::EmuMode::DS;
    core::EmuMode to_mode = core::EmuMode::GBA;
    TransitionTrigger trigger = TransitionTrigger::Unknown;
    std::string reason;
};

struct RuntimeStats {
    RuntimeState state = RuntimeState::Uninitialized;
    uint64_t frame_index = 0;
};

enum class PixelFormat {
    ABGR8888,
};

struct VideoFrame {
    PixelFormat format = PixelFormat::ABGR8888;
    uint32_t width = 0;
    uint32_t height = 0;
    const uint32_t* pixels = nullptr;
};

struct AudioChunk {
    uint32_t sample_rate = 0;
    uint32_t channels = 0;
    const int16_t* samples = nullptr;
    size_t sample_count = 0; // Total int16 values; channels are interleaved.
};

struct OutputBundle {
    core::EmuMode active_mode = core::EmuMode::DS;
    RuntimeStats stats{};
    std::optional<TransitionIntent> transition;
    std::optional<VideoFrame> video;
    std::optional<AudioChunk> audio;
};

enum class TickStatus {
    FrameAdvanced,
    Transitioned,
    NoFrame,
    Stopped,
};

struct TickResult {
    TickStatus status = TickStatus::NoFrame;
    OutputBundle output{};
};

struct InputSnapshot {
    // Bit masks use emugbds::input::GbaKey values.
    uint32_t gba_press_mask = 0;
    uint32_t gba_release_mask = 0;
    // DS touchscreen: the pen position on the bottom screen in pixels.
    bool touch_down = false;
    uint32_t touch_x = 0;
    uint32_t touch_y = 0;
    uint32_t sunlight = 0; // percent, for GBA cartridges with a solar sensor
    // How the console is moved, -100 to 100 %, for GBA cartridges with a gyro (x: turned clockwise) or tilt sensor (x: to
    // the right, y: towards the player).
    int32_t motion_x = 0;
    int32_t motion_y = 0;
    std::optional<uint16_t> paddle_position;
    int32_t slide_dx = 0;
    int32_t slide_dy = 0;
    // DS microphone: PC microphone samples since the last input (signed 16-bit, mono).
    std::vector<int16_t> microphone;
};

} // namespace emugbds::runtime
