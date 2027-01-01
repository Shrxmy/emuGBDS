#pragma once

// Settings for the interactive app, stored as `key=value` lines (emugbds.ini
// next to the executable). Paths are UTF-8. Unknown keys and malformed values
// are ignored so an old or hand-edited file still loads.

#include "emugbds/core/SaveVault.h"
#include "emugbds/core/Types.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace emugbds::frontend {

enum class DsLayout { Vertical, Horizontal, Hybrid, Single };
using Slot2Accessory = core::Slot2Accessory;
enum class Theme { System, Dark, Light }; // System: what Windows' apps use
enum class GraphicsBackend { OpenGL, Vulkan, Software };
enum class VideoFilter { Nearest, Bilinear, SharpBilinear, LcdGrid, SubpixelLcd, CrtScanlines, EdgeSmooth };
enum class VsyncMode { Off, On, Adaptive };

// What the keyboard shortcuts do. "Fast-forward" is held or pressed, see Settings::fast_forward_toggles.
enum class Hotkey { OpenRom, Settings, Restart, Pause, Step, FastForward, Rewind, Mute, SaveState, LoadState, States, SwapScreens,
    Fullscreen, ShowFps, Screenshot, Debug, Count };
constexpr size_t kHotkeyCount = static_cast<size_t>(Hotkey::Count);
struct HotkeyInfo {
    const char* key;   // in the settings file
    const char* label; // in the Settings window
    const char* preset;
};
constexpr std::array<HotkeyInfo, kHotkeyCount> kHotkeys = {{
    {"open", "Open ROM", "Ctrl+O"},
    {"settings", "Settings", "Ctrl+,"},
    {"restart", "Restart the game", "Ctrl+R"},
    {"pause", "Pause", "P"},
    {"step", "Step one frame", "N"},
    {"fast_forward", "Fast-forward", "Tab"},
    {"rewind", "Rewind", "Backspace"},
    {"mute", "Mute", "M"},
    {"save_state", "Save state (slot 1)", "F5"},
    {"load_state", "Load state (slot 1)", "F7"},
    {"states", "All save states", "F6"},
    {"swap_screens", "Swap the DS screens", "F8"},
    {"fullscreen", "Fullscreen", "F11"},
    {"show_fps", "Show the speed", "F3"},
    {"screenshot", "Screenshot", "F12"},
    {"debug", "CPU / IO panel", "F1"},
}};
using HotkeyNames = std::array<std::string, kHotkeyCount>; // "Ctrl+Shift+F1"; empty: none
HotkeyNames DefaultHotkeys();

constexpr size_t kButtonCount = 13u;
using Bindings = std::array<std::string, kButtonCount>; // one per game button

struct BindingAction {
    int input; // resolved key or button within a single device
    std::optional<int> modifiers; // shortcuts carry modifiers, game buttons match regardless
    const char* label;
    std::string name;
};
std::vector<std::pair<size_t, size_t>> FindBindingConflicts(const std::vector<BindingAction>& actions);

// A saved set of controls. "Default" stands for the ones the program comes with.
struct ControllerProfile {
    Bindings keys;
    Bindings pad;
};
constexpr size_t kMaxProfileName = 32u; // bytes
// `name` without what the settings file cannot hold in a key; empty if nothing usable is left.
std::string CleanProfileName(const std::string& name);

// What one game does differently. An empty field follows the settings for all games.
struct GameOverrides {
    std::optional<VideoFilter> video_filter;
    std::optional<bool> color_correction;
    std::optional<bool> lcd_ghosting;
    std::optional<int> ds_3d_scale;
    std::optional<bool> ds_3d_texture_filter;
    std::optional<bool> ds_widescreen;
    std::optional<bool> ds_custom_textures;
    std::optional<int> ds_rotation;
    std::optional<int> scale;
    std::optional<DsLayout> ds_layout;
    std::optional<int> volume;
    std::optional<bool> muted;
    std::optional<Bindings> keys;
    std::optional<Bindings> pad;

    bool empty() const noexcept { return !scale && !ds_layout && !volume && !muted && !keys && !pad &&
        !video_filter && !color_correction && !lcd_ghosting && !ds_3d_scale && !ds_3d_texture_filter && !ds_widescreen &&
        !ds_custom_textures && !ds_rotation; }
};

struct Settings {
    static constexpr size_t kButtonCount = frontend::kButtonCount;
    static constexpr size_t kMaxRecentRoms = 8u;
    static constexpr int kMaxScale = 6;
    static constexpr int kMaxDsGap = 128; // about 90 is what the hinge hides
    // Game buttons in input::GbaKey bit order ("Mic" = blowing into the DS microphone).
    static constexpr std::array<const char*, kButtonCount> kButtonNames = {
        "A", "B", "Select", "Start", "Right", "Left", "Up", "Down", "R", "L", "X", "Y", "Mic"};

    // Empty paths fall back to the files under bios/ in the working directory or near the executable.
    std::string gb_boot_rom;
    std::string gbc_boot_rom;
    std::string gba_bios;
    std::string nds_bios7;
    std::string nds_bios9;
    std::string nds_firmware;
    std::string dsi_bios7;
    std::string dsi_bios9;
    std::string dsi_firmware;
    std::string dsi_nand;
    bool dsi_sd_card = true;
    bool dldi_enabled = false;
    std::string dsi_sd_image;
    bool dsi_sd_write_back = false; // opt-in: games change dsi_sd_image itself
    std::string last_directory;
    std::string last_bios_directory;
    std::vector<std::string> recent_roms; // most recent first
    std::set<std::string> pinned_roms;    // of recent_roms: shown first and never pushed out
    std::map<std::string, int64_t> playtime; // seconds, by the ROM's absolute path
    // GBA cartridge left in Slot-2 for a DS game: DS ROM path -> GBA ROM path.
    std::map<std::string, std::string> slot2_carts;
    std::map<std::string, GameOverrides> games; // by the ROM's absolute path
    int gb_scale = 4;
    int gba_scale = 3;
    int ds_scale = 2;
    DsLayout ds_layout = DsLayout::Vertical;
    int ds_3d_scale = 1;
    bool ds_3d_texture_filter = false;
    bool ds_widescreen = false;
    bool ds_custom_textures = false; // replacements from textures/<game code>
    bool ds_dump_textures = false;   // write the game's own to textures/<game code>/dump
    int ds_rotation = 0; // clockwise, in quarter turns
    Slot2Accessory slot2_accessory = Slot2Accessory::Auto;
    bool use_webcam = false; // opt-in PC webcam feed for DSi Camera (off by default for privacy)
    int ds_gap = 0;               // between the DS screens, in DS pixels
    bool ds_swap = false;         // the touch screen first
    bool integer_scaling = false; // whole multiples only: even pixels, with a border around them
    GraphicsBackend graphics_backend = GraphicsBackend::OpenGL;
    std::string gpu_device; // empty: automatically prefer a dedicated Vulkan GPU
    VideoFilter video_filter = VideoFilter::Nearest;
    int filter_strength = 50;     // percent, 0..100 for LCD Grid / Subpixel LCD / CRT Scanlines
    bool color_correction = false; // authentic handheld LCD gamut
    bool lcd_ghosting = false;     // subtle interframe blend for handheld motion / 60Hz flicker
    VsyncMode vsync = VsyncMode::Off;
    int fast_forward_speed = 4; // emulated frames per shown frame; 0 = unlimited
    bool fast_forward_toggles = false; // its key switches it on and off instead of being held
    bool rewind_enabled = true; // record in-memory snapshots so holding Rewind steps backwards
    int rewind_seconds = 15;    // 5..60 seconds of rewind history (capped at 128 MiB RAM)
    bool gba_via_ds_firmware = false;
    bool prefer_dsi_mode = false; // run .nds games in experimental Nintendo DSi mode when DSi files are available
    int sunlight = 0; // percent, on the solar sensor of the Boktai cartridges; dark, as the game first asks for it
    int volume = 100; // percent
    bool muted = false;
    bool pause_on_focus_loss = false;
    bool use_microphone = false; // the PC microphone feeds the DS microphone
    bool local_wireless = false; // opt-in: DS wifi and the GB and GBA link cables reach other emulator windows
    bool ds_wfc_enabled = false; // opt-in virtual AP; takes precedence over DS local wireless
    std::string ds_wfc_dns; // numeric IPv4 only; empty advertises the virtual gateway
    bool gba_wireless_adapter = false; // Link Cable by default; RFU can also detect its documented wake sequence
    std::string lan_peer_ip;     // and those on the PCs with these IPv4 addresses; empty: this PC only
    int lan_player_slot = 0;     // 1..4, or 0 for the first free one
    bool super_game_boy = true;  // colors and borders of .gb games made for it
    Theme theme = Theme::System;
    bool show_status_bar = true;
    bool show_fps = false; // over the picture, where there is no status bar
    bool show_frame_times = false; // with show_fps: frame times and sound gaps as well, also with a status bar
    bool show_console = false; // debug console window on Windows; off unless needed for debugging
    int vault_size = core::kDefaultVaultSize; // previous saves kept per game
    std::optional<std::pair<int, int>> window_position; // of the last window closed
    HotkeyNames hotkeys = DefaultHotkeys();
    // SDL scancode names, one per game button.
    Bindings keys = {
        "Z", "X", "Right Shift", "Return", "Right", "Left", "Up", "Down", "S", "A", "D", "C", "V"};
    // SDL game controller button names, one per game button. The face buttons follow their
    // position on a Nintendo pad: the right button (Xbox B) is A, the bottom one (Xbox A) is B.
    Bindings pad = {
        "b", "a", "back", "start", "dpright", "dpleft", "dpup", "dpdown", "rightshoulder", "leftshoulder", "y", "x",
        "leftstick"};
    std::map<std::string, ControllerProfile> profiles;
    std::string profile; // of profiles, the one picked last; empty: Default

    void AddRecentRom(const std::string& path);
    void RemoveRecentRom(const std::string& path);
    // A missing file leaves the defaults and succeeds. `damaged` says the file is there but holds no setting at all.
    bool Load(const std::filesystem::path& path, std::string& error, bool* damaged = nullptr);
    // Replaces the file in one step, so a crash or a full disk leaves the old one.
    bool Save(const std::filesystem::path& path, std::string& error) const;
};

} // namespace emugbds::frontend
