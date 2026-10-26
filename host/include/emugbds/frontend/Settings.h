#pragma once

// Settings for the interactive app, stored as `key=value` lines (emugbds.ini
// next to the executable). Paths are UTF-8. Unknown keys and malformed values
// are ignored so an old or hand-edited file still loads.

#include <array>
#include <cstddef>
#include <filesystem>
#include <string>
#include <map>
#include <vector>

namespace emugbds::frontend {

enum class DsLayout { Vertical, Horizontal };

struct Settings {
    static constexpr size_t kButtonCount = 13u;
    static constexpr size_t kMaxRecentRoms = 8u;
    static constexpr int kMaxScale = 6;
    // Game buttons in input::GbaKey bit order ("Mic" = blowing into the DS microphone).
    static constexpr std::array<const char*, kButtonCount> kButtonNames = {
        "A", "B", "Select", "Start", "Right", "Left", "Up", "Down", "R", "L", "X", "Y", "Mic"};

    // Empty paths fall back to the files under bios/ in the working directory or near the executable.
    std::string gba_bios;
    std::string nds_bios7;
    std::string nds_bios9;
    std::string nds_firmware;
    std::string last_directory;
    std::vector<std::string> recent_roms; // most recent first
    // GBA cartridge left in Slot-2 for a DS game: DS ROM path -> GBA ROM path.
    std::map<std::string, std::string> slot2_carts;
    int gba_scale = 3;
    int ds_scale = 2;
    DsLayout ds_layout = DsLayout::Vertical;
    int fast_forward_speed = 4; // emulated frames per shown frame; 0 = unlimited
    bool gba_via_ds_firmware = false;
    int volume = 100; // percent
    bool muted = false;
    bool pause_on_focus_loss = false;
    bool use_microphone = false; // the PC microphone feeds the DS microphone
    bool local_wireless = true;  // DS wifi reaches other emulator windows on this PC
    // SDL scancode names, one per game button.
    std::array<std::string, kButtonCount> keys = {
        "Z", "X", "Right Shift", "Return", "Right", "Left", "Up", "Down", "S", "A", "D", "C", "V"};
    // SDL game controller button names, one per game button. The face buttons follow their
    // position on a Nintendo pad: the right button (Xbox B) is A, the bottom one (Xbox A) is B.
    std::array<std::string, kButtonCount> pad = {
        "b", "a", "back", "start", "dpright", "dpleft", "dpup", "dpdown", "rightshoulder", "leftshoulder", "y", "x",
        "leftstick"};

    void AddRecentRom(const std::string& path);
    // A missing file leaves the defaults and succeeds.
    bool Load(const std::filesystem::path& path, std::string& error);
    // Writes a temporary file and renames it over `path`.
    bool Save(const std::filesystem::path& path, std::string& error) const;
};

} // namespace emugbds::frontend
