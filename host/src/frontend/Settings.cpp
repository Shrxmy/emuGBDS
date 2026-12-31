#include "emugbds/frontend/Settings.h"

#include "emugbds/core/SaveFile.h"

#include <algorithm>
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
constexpr std::array<const char*, 3> kVsyncNames = {"off", "on", "adaptive"};

constexpr std::array<std::pair<const char*, bool Settings::*>, 16> kFlags = {{
    {"ds_swap", &Settings::ds_swap},
    {"integer_scaling", &Settings::integer_scaling},
    {"color_correction", &Settings::color_correction},
    {"lcd_ghosting", &Settings::lcd_ghosting},
    {"fast_forward_toggles", &Settings::fast_forward_toggles},
    {"gba_via_ds_firmware", &Settings::gba_via_ds_firmware},
    {"dsi_sd_card", &Settings::dsi_sd_card},
    {"prefer_dsi_mode", &Settings::prefer_dsi_mode},
    {"muted", &Settings::muted},
    {"pause_on_focus_loss", &Settings::pause_on_focus_loss},
    {"use_microphone", &Settings::use_microphone},
    {"local_wireless", &Settings::local_wireless},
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
    if (text == "vertical") {
        out = DsLayout::Vertical;
    } else if (text == "horizontal") {
        out = DsLayout::Horizontal;
    }
}

const char* LayoutName(DsLayout layout) {
    return layout == DsLayout::Horizontal ? "horizontal" : "vertical";
}

// "A=Z" style settings: `name` is the game button after "key." or "pad.".
void ReadBinding(const std::string& name, const std::string& value, Bindings& out) {
    for (size_t i = 0; i < kButtonCount && !value.empty(); ++i) {
        if (name == Settings::kButtonNames[i]) {
            out[i] = value;
        }
    }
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
    } else if (name == "volume") {
        read_int(0, 100, game.volume);
    } else if (name == "muted") {
        game.muted = text == "1";
    } else if (name == "ds_layout" && (text == "vertical" || text == "horizontal")) {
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
        } else if (key == "ds_scale") {
            ReadNumber(value, 1, kMaxScale, ds_scale);
        } else if (key == "ds_layout") {
            ReadLayout(value, ds_layout);
        } else if (key == "fast_forward_speed") {
            ReadNumber(value, 0, 16, fast_forward_speed);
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
           << "ds_scale=" << ds_scale << "\n"
           << "ds_layout=" << LayoutName(ds_layout) << "\n"
           << "ds_gap=" << ds_gap << "\n"
           << "fast_forward_speed=" << fast_forward_speed << "\n"
           << "volume=" << volume << "\n"
           << "sunlight=" << sunlight << "\n"
           << "vault_size=" << vault_size << "\n"
           << "theme=" << kThemeNames[static_cast<size_t>(theme)] << "\n"
           << "graphics_backend=" << kBackendNames[static_cast<size_t>(graphics_backend)] << "\n"
           << "gpu_device=" << gpu_device << "\n"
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
    for (const auto& [rom, game] : games) {
        WriteGame(output, rom, game);
    }
    const std::string text = output.str();
    return core::WriteFileReplacing(path, {text.begin(), text.end()}, error);
}

} // namespace emugbds::frontend
