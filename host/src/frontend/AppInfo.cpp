#include "AppWindow.h"

#include "emugbds/boot/BootPolicy.h"
#include "emugbds/gba/GbaCartridgeHeader.h"
#include "emugbds/nds/NdsCartridgeHeader.h"

#include <ctime>

namespace emugbds::frontend {
namespace {

// The fourth letter of a game code (GBATEK "GBA Cartridge Header", "DS Cartridge Header").
const char* Region(const std::string& code) {
    switch (code.size() == 4u ? code[3] : '\0') {
    case 'J': return " (Japan)";
    case 'E': return " (USA)";
    case 'P': return " (Europe)";
    case 'D': return " (Germany)";
    case 'F': return " (France)";
    case 'I': return " (Italy)";
    case 'S': return " (Spain)";
    case 'K': return " (Korea)";
    default: return "";
    }
}

std::string ExactSize(uint64_t bytes) {
    return SizeText(bytes) + (bytes < 1024u ? "" : " (" + std::to_string(bytes) + " bytes)");
}

} // namespace

int64_t App::Playtime(const std::string& key) const {
    const auto known = settings_.playtime.find(key);
    return (known != settings_.playtime.end() ? known->second : 0) + (key == game_key_ ? static_cast<int64_t>(played_) : 0);
}


// What the cartridge's header says, and what the save chip is. Nothing here names a file.
std::vector<App::InfoRow> App::CartridgeInfo(const std::filesystem::path& rom, bool title) {
    std::vector<InfoRow> rows;
    std::string error;
    std::error_code size_error;
    const uint64_t size = std::filesystem::file_size(rom, size_error);
    const auto names = [&](const auto& header, unsigned version) {
        if (title) {
            rows.push_back({"Title", header.title.empty() ? "none" : header.title});
            rows.push_back({"Game code", header.game_code.empty() ? "none" : header.game_code + Region(header.game_code)});
            rows.push_back({"Maker code", header.maker_code.empty() ? "none" : header.maker_code});
            rows.push_back({"Version", "1." + std::to_string(version)});
        }
    };
    if (Lower(rom.extension().u8string()) == ".nds") {
        nds::NdsCartridgeHeaderInfo header;
        if (nds::InspectNdsCartridgeHeader(rom, header, error)) {
            names(header, header.rom_version);
            rows.push_back({"Made for", header.unit_code == 0u ? "Nintendo DS" : header.unit_code == 2u ? "Nintendo DS, with extras on a DSi"
                : header.unit_code == 3u ? "Nintendo DSi only" : "unknown"});
        }
    } else if (const auto extension = Lower(rom.extension().u8string()); extension == ".gb" || extension == ".gbc") {
        std::vector<uint8_t> bytes;
        ingb::GbCartridgeHeaderInfo header;
        if (core::ReadWholeFile(rom, bytes, error, 1, 0x800000) && ingb::InspectGbCartridgeHeader(bytes, header, error)) {
            if (title) rows.push_back({"Title", header.title});
            rows.push_back({"Made for", (header.cgb_flag & 0x80) ? "Game Boy Color" : "Game Boy"});
            rows.push_back({"Mapper type", std::to_string(header.cartridge_type)});
            rows.push_back({"Header checksum", header.header_checksum_valid ? "OK" : "changed or damaged"});
            rows.push_back({"Battery RAM", ExactSize(header.cartridge_type == 5 || header.cartridge_type == 6 ? 512 : header.ram_size)});
            rows.push_back({"Clock", header.rtc ? "MBC3 RTC" : "none"});
        }
    } else {
        gba::GbaCartridgeHeaderInfo header;
        if (gba::InspectGbaCartridgeHeader(rom, header, error)) {
            names(header, header.software_version);
            rows.push_back({"Header", header.logo_valid && header.fixed_byte_valid && header.complement_valid ? "OK"
                : "changed or damaged: a real GBA would not start it"});
        }
        core::RomImage image;
        if (image.Load(rom, error)) {
            const ingba::BackupType chip = ingba::Backup::Detect(image);
            rows.push_back({"Save chip", chip == ingba::BackupType::None ? "none found in the ROM" : ChipName(chip)});
        }
    }
    rows.push_back({"ROM size", size_error ? "unknown" : ExactSize(size)});
    return rows;
}


void App::OpenProperties(const std::filesystem::path& rom) {
    const bool ds = Lower(rom.extension().u8string()) == ".nds";
    const std::string key = AbsoluteKey(rom);
    const std::filesystem::path save = std::filesystem::path(rom).replace_extension(".sav");
    properties_name_ = rom.stem().u8string();
    const boot::RomCheck check = boot::CheckRom(rom, ds);
    properties_error_ = check.error;
    properties_warning_ = check.warning;
    if (const std::string shared = boot::SharedSaveWarning(rom); !shared.empty()) {
        properties_warning_ += (properties_warning_.empty() ? "" : "\n") + shared;
    }
    properties_ = {{"System", ds ? "Nintendo DS" : Lower(rom.extension().u8string()) == ".gb" ? "Game Boy" : Lower(rom.extension().u8string()) == ".gbc" ? "Game Boy Color" : "Game Boy Advance"}};
    if (check.error.empty()) {
        for (InfoRow& row : CartridgeInfo(rom, true)) {
            properties_.push_back(std::move(row));
        }
    }
    std::error_code error;
    const uint64_t save_size = std::filesystem::file_size(save, error);
    properties_.push_back({"In-game save", error ? "none yet" : save.filename().u8string() + ", " + SizeText(save_size) + ", " +
        LocalTime(core::FileTime(save), kTimeFormat)});
    properties_.push_back({"Save backups", std::to_string(core::ListVault(save).size())});
    if (ds) {
        const std::optional<std::filesystem::path> slot2 = RememberedSlot2(rom);
        properties_.push_back({"In Slot-2", slot2 ? slot2->stem().u8string() : "empty"});
    }
    const int64_t played = Playtime(key);
    properties_.push_back({"Played", played > 0 ? PlaytimeText(played) : "not yet"});
    properties_.push_back({"Own settings", settings_.games.count(key) != 0u ? "yes (Settings > This game)" : "no, as for all games"});
    properties_.push_back({"File", rom.filename().u8string()});
    properties_.push_back({"Folder", std::filesystem::u8path(key).parent_path().u8string()});
    show_properties_ = true;
}


void App::DrawPropertiesWindow() {
    if (!show_properties_) {
        return;
    }
    if (BeginDialog("Game properties", &show_properties_, ImVec2(520.0f, 470.0f))) {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextUnformatted(properties_name_.c_str());
        if (!properties_error_.empty()) {
            ImGui::TextColored(ErrorColor(), "%s", properties_error_.c_str());
        }
        if (!properties_warning_.empty()) {
            ImGui::TextUnformatted(properties_warning_.c_str());
        }
        ImGui::PopTextWrapPos();
        if (ImGui::BeginTable("properties", 2, ImGuiTableFlags_RowBg)) {
            ImGui::TableSetupColumn("##name", ImGuiTableColumnFlags_WidthFixed, Px(120.0f));
            ImGui::TableSetupColumn("##value", ImGuiTableColumnFlags_WidthStretch);
            for (const auto& [name, value] : properties_) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextDisabled("%s", name.c_str());
                ImGui::TableNextColumn();
                ImGui::TextWrapped("%s", value.c_str());
            }
            ImGui::EndTable();
        }
    }
    ImGui::End();
}


// For a bug report. It is meant to be posted: no file, folder or person is in it, and the game only with `name_game`.
std::string App::Diagnostics(bool name_game) {
    std::string text = std::string(kTitle) + " diagnostic report\n";
    const auto line = [&text](const std::string& name, const std::string& value) { text += name + ": " + value + "\n"; };
    const auto gl = [](GLenum name) {
        const GLubyte* value = glGetString(name);
        return std::string(value != nullptr ? reinterpret_cast<const char*>(value) : "unknown");
    };
    const auto on = [](bool flag) { return std::string(flag ? "on" : "off"); };
    line("Written", LocalTime(static_cast<int64_t>(std::time(nullptr)), kTimeFormat));
    line("System", std::string(SDL_GetPlatform()) + ", " + std::to_string(SDL_GetNumLogicalCPUCores()) + " threads, " + std::to_string(SDL_GetSystemRAM()) + " MB");
    line("Graphics", gl(GL_RENDERER) + ", OpenGL " + gl(GL_VERSION));
    int width = 0;
    int height = 0;
    SDL_GetWindowSize(window_, &width, &height);
    line("Window", std::to_string(width) + " x " + std::to_string(height) + (fullscreen_ ? ", fullscreen" : "") + ", screen scale " +
        std::to_string(static_cast<int>(ui_scale_ * 100.0f)) + "%");
    line("Sound", (audio_failed_ ? std::string("no device") : SDL_GetCurrentAudioDriver() != nullptr ? SDL_GetCurrentAudioDriver() : "not open") +
        ", volume " + std::to_string(Volume()) + "%" + (Muted() ? ", muted" : ""));
    line("Gamepads", std::to_string(pads_.size()));
    line("Settings", "whole-number scaling " + on(settings_.integer_scaling) + ", local wireless " + on(settings_.local_wireless) +
        ", PC microphone " + on(settings_.use_microphone) + ", GBA games from the DS menu " + on(settings_.gba_via_ds_firmware));
    RefreshBios();
    for (size_t i = 0; i < bios_.size(); ++i) {
        line(kBiosNames[i], bios_[i].summary);
    }
    if (!session_) {
        line("Running", "no game");
        return text;
    }
    const bool gba = session_->kernel().active_mode() == core::EmuMode::GBA;
    line("Running", std::string(ShowingGb() ? "GB" : gba ? "GBA" : "DS") + (DsSession() && gba ? ", started from the DS menu" : session_->config().ds_menu ? " menu" : "") +
        (session_->config().slot2_rom_path && !gba ? ", with a GBA cartridge" : "") + (settings_.games.count(game_key_) != 0u ? ", with its own settings" : ""));
    if (const std::optional<std::filesystem::path> rom = GameRom()) {
        for (const auto& [name, value] : CartridgeInfo(*rom, name_game)) {
            line(name, value);
        }
        text += SaveStatus() + "\n";
    }
    char numbers[160];
    std::snprintf(numbers, sizeof(numbers), "%.2f fps, slowest 1%% %.1f fps, longest %.1f ms, %llu sound gaps, %llu pictures left out", frame_stats_.average_fps(),
        frame_stats_.low_fps(0.01), frame_stats_.worst_ms(), static_cast<unsigned long long>(underruns_), static_cast<unsigned long long>(pictures_left_out_));
    line("Frames", numbers);
    const uint64_t unknown = ShowingGb() ? 0 : gba ? session_->gba().unknown_arm_instruction_count()
        : session_->ds().core().arm9_cpu().unknown_arm_instruction_count() + session_->ds().core().arm7_cpu().unknown_arm_instruction_count();
    std::snprintf(numbers, sizeof(numbers), "%llu", static_cast<unsigned long long>(unknown));
    line("Instructions and BIOS calls not emulated", numbers);
    return text;
}


void App::OpenReport() {
    report_names_game_ = false;
    report_ = Diagnostics(false);
    report_path_.clear();
    show_report_ = true;
}


void App::DrawReportWindow() {
    if (!show_report_) {
        return;
    }
    if (BeginDialog("Diagnostic report", &show_report_, ImVec2(600.0f, 460.0f))) {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextDisabled("For a bug report. This is all of it: your PC, settings and speed, and the size and save chip of the game. No file names, folders or saves. Nothing is sent.");
        ImGui::PopTextWrapPos();
        const float footer = 2.0f * ImGui::GetFrameHeightWithSpacing();
        ImGui::InputTextMultiline("##report", report_.data(), report_.size() + 1u, ImVec2(-1.0f, -footer), ImGuiInputTextFlags_ReadOnly);
        if (ImGui::Checkbox("Name the game (title and code from its header)", &report_names_game_)) {
            report_ = Diagnostics(report_names_game_);
            report_path_.clear();
        }
        if (PrimaryButton("Save report")) {
            ExportReport();
        }
        ImGui::SameLine();
        if (ImGui::Button("Copy")) {
            ImGui::SetClipboardText(report_.c_str());
            ShowStatus("Copied; paste it into a bug report");
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(report_path_.empty());
        if (ImGui::Button("Show in folder") && !ShowInFolder(report_path_)) {
            ShowError("Could not open the folder of " + report_path_.u8string());
        }
        ImGui::EndDisabled();
    }
    ImGui::End();
}


void App::ExportReport() {
    const std::filesystem::path path = NewOutputFile("reports", "emugbds-report" + LocalTime(static_cast<int64_t>(std::time(nullptr)), "-%Y%m%d-%H%M%S"), ".txt");
    std::string error;
    if (!core::WriteFileReplacing(path, {report_.begin(), report_.end()}, error)) {
        ShowError("Could not save the report: " + error);
        return;
    }
    report_path_ = path;
    ShowStatus("Saved " + ShortPath(path));
}


// Looks at the files the next game would start with.
void App::RefreshBios() {
    using boot::SystemFile;
    constexpr std::array kinds{
        SystemFile::GbaBios, SystemFile::DsBios, SystemFile::DsBios, SystemFile::DsFirmware,
        SystemFile::GbBoot, SystemFile::GbcBoot,
        SystemFile::DsiBios, SystemFile::DsiBios, SystemFile::DsiFirmware, SystemFile::DsiNand};
    bios_stale_ = false;
    runtime::BootConfig config;
    const std::vector<std::string> problems = ResolvePaths(config);
    const std::array<const std::optional<std::filesystem::path>*, 10> paths = {
        &config.gba_bios_path, &config.nds_bios7_path, &config.nds_bios9_path, &config.nds_firmware_path,
        &config.gb_boot_rom_path, &config.gbc_boot_rom_path,
        &config.dsi_bios7_path, &config.dsi_bios9_path, &config.dsi_firmware_path, &config.dsi_nand_path};
    for (size_t i = 0; i < bios_.size(); ++i) {
        BiosView& view = bios_[i];
        view = {};
        const std::string refused = std::string(kBiosNames[i]) + " not used: ";
        const auto problem = std::find_if(problems.begin(), problems.end(), [&](const std::string& text) { return text.rfind(refused, 0) == 0; });
        if (*paths[i]) {
            const boot::RomCheck check = boot::CheckSystemFile(**paths[i], kinds[i]);
            view.text = !check.error.empty() ? check.error : !check.warning.empty() ? check.warning : "In use: " + (*paths[i])->u8string();
            view.bad = !check.error.empty();
            view.summary = view.bad ? "in use, but blank or of another console" : check.warning.empty() ? "file" : "file, not a known one";
        } else if (problem != problems.end()) {
            view.text = "Not used: " + problem->substr(refused.size());
            view.bad = true;
            view.summary = i >= 6u ? "file refused" : "file refused, built in";
        } else {
            view.text = i >= 6u ? "No file: optional, needed for Nintendo DSi mode (original NAND is never modified)."
                : i >= 4u ? "No file: the game starts after the boot animation."
                : i != 0u ? "No file: the built-in replacement is used."
                : options_.no_gba_bios ? "Turned off with --no-bios-gba." : "No file: the built-in replacement is used. The music of some games needs the file.";
            view.summary = i >= 6u ? "not set" : "built in";
        }
    }
    ds_menu_missing_ = MissingDsFiles(config);
    dsi_missing_ = MissingDsiFiles(config);
}

} // namespace emugbds::frontend
