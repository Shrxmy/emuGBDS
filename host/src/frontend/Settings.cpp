#include "emugbds/frontend/Settings.h"

#include "emugbds/core/SaveFile.h"
#include "emugbds/frontend/Text.h"
#include "emugbds/inds/WfcAccessPoint.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <fstream>
#include <iterator>
#include <locale>
#include <sstream>
#include <string_view>
#include <system_error>

namespace emugbds::frontend {
namespace {

constexpr size_t kMaxListed = 64u; // recent games read back: eight, and any number of pinned ones
constexpr int kFarAway = 100000;   // no screen reaches here
constexpr std::array<const char*, 3> kThemeNames = {"system", "dark", "light"};
constexpr std::array<const char*, 3> kBackendNames = {"opengl", "vulkan", "software"};
constexpr std::array<const char*, 7> kFilterNames = {
    "nearest", "bilinear", "sharp_bilinear", "lcd_grid", "subpixel_lcd", "crt_scanlines", "edge_smooth"};
constexpr std::array<const char*, 4> kLayoutNames = {"vertical", "horizontal", "hybrid", "single"};
constexpr std::array<const char*, 9> kSlot2Names = {"auto", "none", "rumble", "ram", "guitar", "paddle", "motion", "piano", "slide"};
constexpr std::array<const char*, 3> kVsyncNames = {"off", "on", "adaptive"};

constexpr std::array<std::pair<const char*, bool Settings::*>, 27> kFlags = {{
    {"ds_swap", &Settings::ds_swap},
    {"ds_3d_texture_filter", &Settings::ds_3d_texture_filter},
    {"ds_widescreen", &Settings::ds_widescreen},
    {"ds_custom_textures", &Settings::ds_custom_textures},
    {"ds_dump_textures", &Settings::ds_dump_textures},
    {"use_webcam", &Settings::use_webcam},
    {"integer_scaling", &Settings::integer_scaling},
    {"color_correction", &Settings::color_correction},
    {"lcd_ghosting", &Settings::lcd_ghosting},
    {"fast_forward_toggles", &Settings::fast_forward_toggles},
    {"rewind_enabled", &Settings::rewind_enabled},
    {"gba_via_ds_firmware", &Settings::gba_via_ds_firmware},
    {"dsi_sd_card", &Settings::dsi_sd_card},
    {"dldi_enabled", &Settings::dldi_enabled},
    {"dsi_sd_write_back", &Settings::dsi_sd_write_back},
    {"prefer_dsi_mode", &Settings::prefer_dsi_mode},
    {"muted", &Settings::muted},
    {"pause_on_focus_loss", &Settings::pause_on_focus_loss},
    {"use_microphone", &Settings::use_microphone},
    {"local_wireless", &Settings::local_wireless},
    {"ds_wfc_enabled", &Settings::ds_wfc_enabled},
    {"gba_wireless_adapter", &Settings::gba_wireless_adapter},
    {"super_game_boy", &Settings::super_game_boy},
    {"show_status_bar", &Settings::show_status_bar},
    {"show_fps", &Settings::show_fps},
    {"show_frame_times", &Settings::show_frame_times},
    {"show_console", &Settings::show_console},
}};

template <typename T>
void ReadNumber(const std::string& text, T min, T max, T& out) {
    T value = 0;
    const auto [end, result] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (result == std::errc{} && end == text.data() + text.size() && value >= min && value <= max) {
        out = value;
    }
}


void ReadLayout(const std::string& text, DsLayout& out) {
    const auto name = std::find(kLayoutNames.begin(), kLayoutNames.end(), text);
    if (name != kLayoutNames.end()) out = static_cast<DsLayout>(name - kLayoutNames.begin());
}

const char* LayoutName(DsLayout layout) {
    return kLayoutNames[static_cast<size_t>(layout)];
}

// "A=Z" style settings: `name` is the game button after "key." or "pad.".
void ReadBinding(const std::string& name, const std::string& value, Bindings& out) {
    for (size_t i = 0; i < kButtonCount && !value.empty(); ++i) {
        if (name == Settings::kButtonNames[i]) {
            out[i] = value;
        }
    }
}

// What follows "profile.": <name>.key.<button> or <name>.pad.<button>.
void ReadProfile(const std::string& key, const std::string& value, Settings& settings) {
    const size_t dot = key.find('.'); // cannot appear in a name
    const std::string name = key.substr(0, dot);
    if (dot == std::string::npos || name.empty() || CleanProfileName(name) != name) {
        return;
    }
    const std::string kind = key.substr(dot + 1u, 4u);
    if (kind != "key." && kind != "pad.") {
        return;
    }
    ControllerProfile& profile = settings.profiles.try_emplace(name, ControllerProfile{Settings{}.keys, Settings{}.pad}).first->second;
    ReadBinding(key.substr(dot + 5u), value, kind == "key." ? profile.keys : profile.pad);
}

// One "game.<name>=<ROM path>|<value>" line.
void ReadGameSetting(const std::string& name, const std::string& value, Settings& settings) {
    const size_t bar = value.find('|'); // cannot appear in a Windows path
    if (bar == std::string::npos || bar == 0u || bar + 1u >= value.size()) {
        return;
    }
    const std::string text = value.substr(bar + 1u);
    GameOverrides game;
    if (const auto known = settings.games.find(value.substr(0, bar)); known != settings.games.end()) {
        game = known->second;
    }
    const auto read_int = [&](int min, int max, std::optional<int>& out) {
        int number = min - 1;
        ReadNumber(text, min, max, number);
        if (number >= min) {
            out = number;
        }
    };
    if (name == "scale") {
        read_int(1, Settings::kMaxScale, game.scale);
    } else if (name == "ds_3d_scale") {
        read_int(1, 4, game.ds_3d_scale);
    } else if (name == "ds_rotation") {
        if (text == "0" || text == "90" || text == "180" || text == "270") read_int(0, 270, game.ds_rotation);
    } else if (name == "ds_3d_texture_filter" || name == "ds_widescreen" || name == "ds_custom_textures" ||
        name == "color_correction" || name == "lcd_ghosting") {
        if (text == "0" || text == "1") {
            auto& flag = name == "color_correction" ? game.color_correction
                : name == "lcd_ghosting" ? game.lcd_ghosting
                : name == "ds_custom_textures" ? game.ds_custom_textures
                : name == "ds_widescreen" ? game.ds_widescreen : game.ds_3d_texture_filter;
            flag = text == "1";
        }
    } else if (name == "video_filter") {
        const auto item = std::find(kFilterNames.begin(), kFilterNames.end(), text);
        if (item != kFilterNames.end()) game.video_filter = static_cast<VideoFilter>(item - kFilterNames.begin());
    } else if (name == "volume") {
        read_int(0, 100, game.volume);
    } else if (name == "muted") {
        game.muted = text == "1";
    } else if (name == "ds_layout" && (std::find(kLayoutNames.begin(), kLayoutNames.end(), text) != kLayoutNames.end())) {
        ReadLayout(text, game.ds_layout.emplace());
    } else if (name.rfind("key.", 0) == 0) {
        ReadBinding(name.substr(4), text, game.keys ? *game.keys : game.keys.emplace(Settings{}.keys));
    } else if (name.rfind("pad.", 0) == 0) {
        ReadBinding(name.substr(4), text, game.pad ? *game.pad : game.pad.emplace(Settings{}.pad));
    }
    if (!game.empty()) {
        settings.games[value.substr(0, bar)] = std::move(game);
    }
}

void WriteGame(std::ostream& output, const std::string& rom, const GameOverrides& game) {
    const auto line = [&](const std::string& name) -> std::ostream& {
        return output << "game." << name << "=" << rom << "|";
    };
    if (game.video_filter) line("video_filter") << kFilterNames[static_cast<size_t>(*game.video_filter)] << "\n";
    if (game.color_correction) line("color_correction") << (*game.color_correction ? 1 : 0) << "\n";
    if (game.lcd_ghosting) line("lcd_ghosting") << (*game.lcd_ghosting ? 1 : 0) << "\n";
    if (game.ds_3d_scale) line("ds_3d_scale") << *game.ds_3d_scale << "\n";
    if (game.ds_3d_texture_filter) line("ds_3d_texture_filter") << (*game.ds_3d_texture_filter ? 1 : 0) << "\n";
    if (game.ds_widescreen) line("ds_widescreen") << (*game.ds_widescreen ? 1 : 0) << "\n";
    if (game.ds_custom_textures) line("ds_custom_textures") << (*game.ds_custom_textures ? 1 : 0) << "\n";
    if (game.ds_rotation) line("ds_rotation") << *game.ds_rotation << "\n";
    if (game.scale) {
        line("scale") << *game.scale << "\n";
    }
    if (game.ds_layout) {
        line("ds_layout") << LayoutName(*game.ds_layout) << "\n";
    }
    if (game.volume) {
        line("volume") << *game.volume << "\n";
    }
    if (game.muted) {
        line("muted") << (*game.muted ? 1 : 0) << "\n";
    }
    for (size_t i = 0; i < kButtonCount; ++i) {
        if (game.keys) {
            line(std::string("key.") + Settings::kButtonNames[i]) << (*game.keys)[i] << "\n";
        }
        if (game.pad) {
            line(std::string("pad.") + Settings::kButtonNames[i]) << (*game.pad)[i] << "\n";
        }
    }
}

} // namespace

std::string CleanProfileName(const std::string& name) {
    std::string clean;
    for (const char c : name) {
        const auto byte = static_cast<unsigned char>(c);
        if (byte >= 0x80u || std::isalnum(byte) || c == '-' || c == '_' || (c == ' ' && !clean.empty())) {
            clean += c;
        }
    }
    if (clean.size() > kMaxProfileName) {
        size_t end = kMaxProfileName;
        while (end > 0u && (static_cast<unsigned char>(clean[end]) & 0xC0u) == 0x80u) {
            --end; // not in the middle of a UTF-8 character
        }
        clean.resize(end);
    }
    while (!clean.empty() && clean.back() == ' ') {
        clean.pop_back();
    }
    return Lower(clean) == "default" ? std::string() : clean;
}


std::vector<std::pair<size_t, size_t>> FindBindingConflicts(const std::vector<BindingAction>& actions) {
    std::vector<std::pair<size_t, size_t>> conflicts;
    for (size_t i = 0; i < actions.size(); ++i) {
        for (size_t j = i + 1; j < actions.size(); ++j) {
            const auto& a = actions[i];
            const auto& b = actions[j];
            if (a.input == b.input && (!a.modifiers || !b.modifiers || a.modifiers == b.modifiers)) {
                conflicts.emplace_back(i, j);
            }
        }
    }
    return conflicts;
}

HotkeyNames DefaultHotkeys() {
    HotkeyNames names;
    std::transform(kHotkeys.begin(), kHotkeys.end(), names.begin(), [](const HotkeyInfo& info) { return info.preset; });
    return names;
}


void Settings::AddRecentRom(const std::string& path) {
    recent_roms.erase(std::remove(recent_roms.begin(), recent_roms.end(), path), recent_roms.end());
    recent_roms.insert(recent_roms.begin(), path);
    while (recent_roms.size() > kMaxRecentRoms) {
        const auto oldest = std::find_if(recent_roms.rbegin(), recent_roms.rend() - 1,
            [this](const std::string& rom) { return pinned_roms.count(rom) == 0u; });
        if (oldest == recent_roms.rend() - 1) {
            break; // everything else is pinned
        }
        recent_roms.erase(std::next(oldest).base());
    }
}


void Settings::RemoveRecentRom(const std::string& path) {
    recent_roms.erase(std::remove(recent_roms.begin(), recent_roms.end(), path), recent_roms.end());
    pinned_roms.erase(path);
}


bool Settings::Load(const std::filesystem::path& path, std::string& error, bool* damaged) {
    std::error_code exists_error;
    if (!std::filesystem::exists(path, exists_error)) {
        return true;
    }
    std::ifstream input(path);
    if (!input.is_open()) {
        error = "Failed to open settings file: " + path.u8string();
        return false;
    }
    std::vector<std::string> recent;
    bool any = false; // a line this program could have written
    bool content = false;
    std::string line;
    while (std::getline(input, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        content |= !line.empty() && line[0] != '#';
        const size_t equals = line.find('=');
        if (line.empty() || line[0] == '#' || equals == std::string::npos) {
            continue;
        }
        try {
            (void)std::filesystem::u8path(line);
        } catch (const std::system_error&) {
            continue; // not UTF-8 (a bad disk, another editor): as a path it would throw again later, with nobody to catch it
        }
        const std::string key = line.substr(0, equals);
        const std::string value = line.substr(equals + 1u);
        const auto flag = std::find_if(kFlags.begin(), kFlags.end(), [&key](const auto& known) { return std::string_view(key) == known.first; });
        any |= std::all_of(key.begin(), key.end(), [](unsigned char c) { return c > 0x20u && c < 0x7Fu; });
        if (flag != kFlags.end()) {
            this->*(flag->second) = value == "1";
            continue;
        }
        if (key == "gb_boot_rom") {
            gb_boot_rom = value;
        } else if (key == "gbc_boot_rom") {
            gbc_boot_rom = value;
        } else if (key == "gb_scale") {
            ReadNumber(value, 1, kMaxScale, gb_scale);
        } else if (key == "gba_bios") {
            gba_bios = value;
        } else if (key == "nds_bios7") {
            nds_bios7 = value;
        } else if (key == "nds_bios9") {
            nds_bios9 = value;
        } else if (key == "nds_firmware") {
            nds_firmware = value;
        } else if (key == "dsi_bios7") {
            dsi_bios7 = value;
        } else if (key == "dsi_bios9") {
            dsi_bios9 = value;
        } else if (key == "dsi_firmware") {
            dsi_firmware = value;
        } else if (key == "dsi_sd_image") {
            dsi_sd_image = value;
        } else if (key == "dsi_nand") {
            dsi_nand = value;
        } else if (key == "last_directory") {
            last_directory = value;
        } else if (key == "last_bios_directory") {
            last_bios_directory = value;
        } else if (key == "recent") {
            if (!value.empty() && recent.size() < kMaxListed) {
                recent.push_back(value);
            }
        } else if (key == "pinned") {
            pinned_roms.insert(value);
        } else if (key == "playtime") {
            const size_t bar = value.find('|');
            int64_t seconds = 0;
            if (bar != std::string::npos && bar > 0u) {
                ReadNumber<int64_t>(value.substr(bar + 1u), 1, int64_t{1} << 40, seconds);
            }
            if (seconds > 0) {
                playtime[value.substr(0, bar)] = seconds;
            }
        } else if (key == "window_position") {
            const size_t comma = value.find(',');
            std::pair<int, int> at(-kFarAway, -kFarAway);
            if (comma != std::string::npos) {
                ReadNumber(value.substr(0, comma), 1 - kFarAway, kFarAway, at.first);
                ReadNumber(value.substr(comma + 1u), 1 - kFarAway, kFarAway, at.second);
            }
            if (at.first != -kFarAway && at.second != -kFarAway) {
                window_position = at;
            }
        } else if (key.rfind("hotkey.", 0) == 0) {
            for (size_t i = 0; i < kHotkeyCount && !value.empty(); ++i) {
                if (key.compare(7u, std::string::npos, kHotkeys[i].key) == 0) {
                    hotkeys[i] = value == "None" ? "" : value;
                }
            }
        } else if (key == "slot2") {
            const size_t bar = value.find('|'); // "|" cannot appear in a Windows path
            if (bar != std::string::npos && bar > 0u && bar + 1u < value.size()) {
                slot2_carts[value.substr(0, bar)] = value.substr(bar + 1u);
            }
        } else if (key == "gba_scale") {
            ReadNumber(value, 1, kMaxScale, gba_scale);
        } else if (key == "ds_3d_scale") {
            ReadNumber(value, 1, 4, ds_3d_scale);
        } else if (key == "ds_rotation") {
            if (value == "0" || value == "90" || value == "180" || value == "270") ReadNumber(value, 0, 270, ds_rotation);
        } else if (key == "slot2_accessory") {
            const auto name = std::find(kSlot2Names.begin(), kSlot2Names.end(), value);
            if (name != kSlot2Names.end()) slot2_accessory = static_cast<Slot2Accessory>(name - kSlot2Names.begin());
        } else if (key == "ds_scale") {
            ReadNumber(value, 1, kMaxScale, ds_scale);
        } else if (key == "ds_layout") {
            ReadLayout(value, ds_layout);
        } else if (key == "fast_forward_speed") {
            ReadNumber(value, 0, 16, fast_forward_speed);
        } else if (key == "rewind_seconds") {
            ReadNumber(value, 5, 60, rewind_seconds);
        } else if (key == "ds_gap") {
            ReadNumber(value, 0, kMaxDsGap, ds_gap);
        } else if (key == "vault_size") {
            ReadNumber(value, core::kMinVaultSize, core::kMaxVaultSize, vault_size);
        } else if (key == "volume") {
            ReadNumber(value, 0, 100, volume);
        } else if (key == "sunlight") {
            ReadNumber(value, 0, 100, sunlight);
        } else if (key == "theme") {
            const auto name = std::find(kThemeNames.begin(), kThemeNames.end(), value);
            if (name != kThemeNames.end()) {
                theme = static_cast<Theme>(name - kThemeNames.begin());
            }
        } else if (key == "lan_peer_ip") {
            lan_peer_ip = value;
        } else if (key == "ds_wfc_dns") {
            if (inds::WfcAccessPoint::ParseDns(value)) ds_wfc_dns = value;
        } else if (key == "lan_player_slot") {
            ReadNumber(value, 0, 4, lan_player_slot);
        } else if (key == "gpu_device") {
            gpu_device = value;
        } else if (key == "graphics_backend") {
            const auto name = std::find(kBackendNames.begin(), kBackendNames.end(), value);
            if (name != kBackendNames.end()) {
                graphics_backend = static_cast<GraphicsBackend>(name - kBackendNames.begin());
            }
        } else if (key == "video_filter") {
            const auto name = std::find(kFilterNames.begin(), kFilterNames.end(), value);
            if (name != kFilterNames.end()) {
                video_filter = static_cast<VideoFilter>(name - kFilterNames.begin());
            }
        } else if (key == "filter_strength") {
            ReadNumber(value, 0, 100, filter_strength);
        } else if (key == "vsync") {
            const auto name = std::find(kVsyncNames.begin(), kVsyncNames.end(), value);
            if (name != kVsyncNames.end()) {
                vsync = static_cast<VsyncMode>(name - kVsyncNames.begin());
            }
        } else if (key.rfind("key.", 0) == 0) {
            ReadBinding(key.substr(4), value, keys);
        } else if (key.rfind("pad.", 0) == 0) {
            ReadBinding(key.substr(4), value, pad);
        } else if (key.rfind("profile.", 0) == 0) {
            ReadProfile(key.substr(8), value, *this);
        } else if (key == "profile") {
            profile = value;
        } else if (key.rfind("game.", 0) == 0) {
            ReadGameSetting(key.substr(5), value, *this);
        }
    }
    if (input.bad()) {
        error = "Failed to read settings file: " + path.u8string();
        return false;
    }
    if (!recent.empty()) {
        recent_roms = recent;
    }
    if (profiles.count(profile) == 0u) {
        profile.clear();
    }
    if (damaged != nullptr) {
        *damaged = content && !any;
    }
    return true;
}


bool Settings::Save(const std::filesystem::path& path, std::string& error) const {
    std::ostringstream output;
    output.imbue(std::locale::classic());
    const auto flag = [&output](const char* key, bool on) { output << key << "=" << (on ? 1 : 0) << "\n"; };
    output << "# emuGBDS settings\n"
           << "gb_boot_rom=" << gb_boot_rom << "\n"
           << "gbc_boot_rom=" << gbc_boot_rom << "\n"
           << "gb_scale=" << gb_scale << "\n"
           << "gba_bios=" << gba_bios << "\n"
           << "nds_bios7=" << nds_bios7 << "\n"
           << "nds_bios9=" << nds_bios9 << "\n"
           << "nds_firmware=" << nds_firmware << "\n"
           << "dsi_bios7=" << dsi_bios7 << "\n"
           << "dsi_bios9=" << dsi_bios9 << "\n"
           << "dsi_firmware=" << dsi_firmware << "\n"
           << "dsi_sd_image=" << dsi_sd_image << "\n"
           << "dsi_nand=" << dsi_nand << "\n"
           << "last_directory=" << last_directory << "\n"
           << "last_bios_directory=" << last_bios_directory << "\n";
    for (const std::string& rom : recent_roms) {
        output << "recent=" << rom << "\n";
    }
    for (const std::string& rom : pinned_roms) {
        output << "pinned=" << rom << "\n";
    }
    for (const auto& [rom, seconds] : playtime) {
        output << "playtime=" << rom << "|" << seconds << "\n";
    }
    for (const auto& [nds, gba] : slot2_carts) {
        output << "slot2=" << nds << "|" << gba << "\n";
    }
    output << "gba_scale=" << gba_scale << "\n"
           << "ds_3d_scale=" << ds_3d_scale << "\n"
           << "ds_rotation=" << ds_rotation << "\n"
           << "slot2_accessory=" << kSlot2Names[static_cast<size_t>(slot2_accessory)] << "\n"
           << "ds_scale=" << ds_scale << "\n"
           << "ds_layout=" << LayoutName(ds_layout) << "\n"
           << "ds_gap=" << ds_gap << "\n"
           << "fast_forward_speed=" << fast_forward_speed << "\n"
           << "rewind_seconds=" << rewind_seconds << "\n"
           << "volume=" << volume << "\n"
           << "sunlight=" << sunlight << "\n"
           << "vault_size=" << vault_size << "\n"
           << "theme=" << kThemeNames[static_cast<size_t>(theme)] << "\n"
           << "graphics_backend=" << kBackendNames[static_cast<size_t>(graphics_backend)] << "\n"
           << "gpu_device=" << gpu_device << "\n"
           << "lan_peer_ip=" << lan_peer_ip << "\n"
           << "ds_wfc_dns=" << (inds::WfcAccessPoint::ParseDns(ds_wfc_dns) ? ds_wfc_dns : "") << "\n"
           << "lan_player_slot=" << lan_player_slot << "\n"
           << "video_filter=" << kFilterNames[static_cast<size_t>(video_filter)] << "\n"
           << "filter_strength=" << filter_strength << "\n"
           << "vsync=" << kVsyncNames[static_cast<size_t>(vsync)] << "\n";
    if (window_position) {
        output << "window_position=" << window_position->first << "," << window_position->second << "\n";
    }
    for (const auto& [key, member] : kFlags) {
        flag(key, this->*member);
    }
    for (size_t i = 0; i < kHotkeyCount; ++i) {
        output << "hotkey." << kHotkeys[i].key << "=" << (hotkeys[i].empty() ? "None" : hotkeys[i]) << "\n";
    }
    for (size_t i = 0; i < kButtonCount; ++i) {
        output << "key." << kButtonNames[i] << "=" << keys[i] << "\n";
    }
    for (size_t i = 0; i < kButtonCount; ++i) {
        output << "pad." << kButtonNames[i] << "=" << pad[i] << "\n";
    }
    output << "profile=" << profile << "\n";
    for (const auto& [name, saved] : profiles) {
        for (size_t i = 0; i < kButtonCount; ++i) {
            output << "profile." << name << ".key." << kButtonNames[i] << "=" << saved.keys[i] << "\n"
                   << "profile." << name << ".pad." << kButtonNames[i] << "=" << saved.pad[i] << "\n";
        }
    }
    for (const auto& [rom, game] : games) {
        WriteGame(output, rom, game);
    }
    const std::string text = output.str();
    return core::WriteFileReplacing(path, {text.begin(), text.end()}, error);
}

} // namespace emugbds::frontend
