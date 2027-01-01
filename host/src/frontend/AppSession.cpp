#include "AppWindow.h"
#include "emugbds/boot/BootPolicy.h"

namespace emugbds::frontend {

void App::OpenRom(const std::filesystem::path& rom) {
    const std::string extension = Lower(rom.extension().u8string());
    if (extension != ".gb" && extension != ".gbc" && extension != ".gba" && extension != ".nds") {
        ShowError("Not a GB, GBC, GBA or DS ROM (.gb / .gbc / .gba / .nds): " + rom.u8string());
        return;
    }
    std::error_code exists_error;
    if (!std::filesystem::is_regular_file(rom, exists_error)) {
        recents_stale_ = true;
        ShowError("Cannot find " + rom.u8string() + ". It may have been moved, or its drive is not connected."); // the running game goes on
        return;
    }
    runtime::BootConfig config;
    std::string slot2_problem;
    if (extension == ".nds") {
        config.mode_hint = core::ModeHint::DS;
        config.nds_rom_path = rom;
        config.slot2_rom_path = RememberedSlot2(rom); // a GBA cartridge left in Slot-2 for this game goes back in
        if (config.slot2_rom_path) {
            slot2_problem = boot::CheckSlot2(rom, *config.slot2_rom_path);
        }
        if (!slot2_problem.empty()) {
            config.slot2_rom_path.reset(); // the DS game does not need it
        }
    } else if (extension == ".gb" || extension == ".gbc") {
        config.mode_hint = core::ModeHint::GB;
        config.gb_rom_path = rom;
    } else if (settings_.gba_via_ds_firmware) {
        config.mode_hint = core::ModeHint::DS;
        config.slot2_rom_path = rom;
        config.ds_boot_mode = core::DsBootMode::DsFirmware;
    } else {
        config.mode_hint = core::ModeHint::GBA;
        config.gba_rom_path = rom;
    }
    std::vector<std::string> problems = ResolvePaths(config);
    if (extension == ".nds" && settings_.prefer_dsi_mode) {
        if (MissingDsiFiles(config).empty()) {
            config.dsi_mode = true;
            config.slot2_rom_path.reset(); // Nintendo DSi has no GBA Slot-2
        } else {
            problems.push_back("Nintendo DSi mode needs DSi BIOS, firmware and NAND in Settings > BIOS files. Running in DS mode instead.");
        }
    }
    if (!slot2_problem.empty() && !config.dsi_mode) {
        problems.push_back("Slot-2 is empty this time. " + slot2_problem);
    }
    Boot(config, problems);
    if (session_ && config.nds_rom_path && config.slot2_rom_path && session_->config().nds_rom_path == rom) {
        ShowStatus("In Slot-2: " + config.slot2_rom_path->stem().u8string());
    }
}


std::vector<std::string> App::ResolvePaths(runtime::BootConfig& config) const {
    const auto fill = [](std::optional<std::filesystem::path>& path, const std::string& setting) {
        if (!path.has_value() && !setting.empty()) {
            path = std::filesystem::u8path(setting);
        }
    };
    fill(config.gba_bios_path, settings_.gba_bios);
    fill(config.gb_boot_rom_path, settings_.gb_boot_rom);
    fill(config.gbc_boot_rom_path, settings_.gbc_boot_rom);
    fill(config.nds_bios7_path, settings_.nds_bios7);
    fill(config.nds_bios9_path, settings_.nds_bios9);
    fill(config.nds_firmware_path, settings_.nds_firmware);
    fill(config.dsi_bios7_path, settings_.dsi_bios7);
    fill(config.dsi_bios9_path, settings_.dsi_bios9);
    fill(config.dsi_firmware_path, settings_.dsi_firmware);
    fill(config.dsi_nand_path, settings_.dsi_nand);
    // Besides the working folder, look for bios/ next to the executable and two folders up
    // (a build folder such as build/Release inside the project).
    std::filesystem::path base = BasePath();
    if (!base.has_filename()) {
        base = base.parent_path(); // SDL's base path ends with a separator
    }
    std::vector<std::string> problems;
    boot::ResolveDefaultBootPaths(config, {base, base.parent_path(), base.parent_path().parent_path()}, &problems);
    for (std::string& problem : problems) {
        if (problem.rfind("DSi ", 0) != 0) {
            problem += " The built-in replacement is used.";
        }
    }
    if (options_.no_gba_bios) {
        config.gba_bios_path.reset();
    }
    if (options_.no_gb_bios) {
        config.gb_boot_rom_path.reset();
        config.gbc_boot_rom_path.reset();
    }
    return problems;
}


std::string App::MissingDsFiles(const runtime::BootConfig& config) {
    std::string missing;
    for (const auto& [path, name] : {std::make_pair(&config.nds_bios7_path, "ARM7 BIOS (biosnds7.bin)"),
             std::make_pair(&config.nds_bios9_path, "ARM9 BIOS (biosnds9.bin)"), std::make_pair(&config.nds_firmware_path, "firmware (dsfirmware.bin)")}) {
        if (!path->has_value()) {
            missing += (missing.empty() ? "" : ", ") + std::string(name);
        }
    }
    return missing;
}


void App::ShowMissingDsFiles(const std::string& missing) {
    ShowError("The DS menu needs files from a real DS, and these are missing or unusable: " + missing +
        ".\n\nPut them in bios\\nds-bios\\ next to emugbds.exe, or choose them in Settings > BIOS files. "
        "DS games also start without them, straight from File > Open ROM.", ErrorAction::BiosSettings);
}


std::string App::MissingDsiFiles(const runtime::BootConfig& config) {
    std::string missing;
    for (const auto& [path, name] : {
             std::make_pair(&config.dsi_bios7_path, "DSi ARM7 BIOS (biosdsi7.bin)"),
             std::make_pair(&config.dsi_bios9_path, "DSi ARM9 BIOS (biosdsi9.bin)"),
             std::make_pair(&config.dsi_firmware_path, "DSi firmware (dsifirmware.bin)"),
             std::make_pair(&config.dsi_nand_path, "DSi NAND (dsinand.bin)")}) {
        if (!path->has_value()) {
            missing += (missing.empty() ? "" : ", ") + std::string(name);
        }
    }
    return missing;
}


void App::ShowMissingDsiFiles(const std::string& missing) {
    ShowError("Nintendo DSi mode needs files from a real DSi, and these are missing or unusable: " + missing +
        ".\n\nPut them in bios\\dsi-bios\\ next to emugbds.exe, or choose them in Settings > BIOS files. "
        "Your original NAND file is opened read-only and never modified.", ErrorAction::BiosSettings);
}


void App::StartDsiMenu() {
    runtime::BootConfig config;
    config.mode_hint = core::ModeHint::DS;
    config.dsi_mode = true;
    config.dsi_menu = true;
    ResolvePaths(config);
    Boot(config);
}


bool App::KeepSaves() {
    const bool saved = KeepBatterySaves(); // both are tried, so that one try to close reports all that is wrong
    std::string error;
    if (!session_ || session_->ds().FlushDsiSd(error)) {
        sd_warned_ = false;
        return saved;
    }
    if (std::exchange(sd_warned_, true)) {
        return saved;
    }
    save_trouble_ = true;
    ShowError((error_popup_ ? error_ + "\n\n" : std::string()) + error + ".\n\nThe game stays open so that nothing on the SD card is lost. "
        "Free some disk space or check write access, then close it again. What still cannot be written then is dropped.");
    return false;
}


bool App::KeepBatterySaves() {
    core::IEmuCore* core = session_ ? session_->kernel().active_core() : nullptr;
    std::string error;
    if (core == nullptr || core->FlushSave(error)) {
        return true;
    }
    save_trouble_ = true;
    std::string copies;
    for (const core::UnsavedFile& file : core->UnsavedSaves()) {
        const std::string stamp = LocalTime(static_cast<int64_t>(std::time(nullptr)), "-%Y%m%d-%H%M%S");
        const std::filesystem::path copy = NewOutputFile("rescued-saves", file.path.stem().u8string() + stamp, ".sav");
        std::string copy_error;
        if (!core::WriteFileReplacing(copy, file.bytes, copy_error)) {
            ShowError("The game's save could not be written, so the game stays open. " + error + ".\n\nA copy failed as well: " + copy_error +
                ".\n\nFree some disk space or check write access, then try again.");
            return false;
        }
        copies += "\n" + copy.u8string();
    }
    ShowError("The game's save could not be written. " + error + ".\n\nYour progress is safe in:" + copies +
        "\n\nWhen the problem is solved, copy it over the game's .sav file.");
    return true;
}


// Frames between two rewind snapshots. A DSi state is about 19 MiB: making one every 4th frame stutters.
uint32_t App::RewindStride() const {
    return ShowingDs() && session_->ds().core().memory().model() == inds::ConsoleModel::Dsi ? 16u : 4u;
}


void App::ConfigureRewind() {
    if (!settings_.rewind_enabled) {
        rewind_.Clear();
    } else {
        rewind_.Configure((static_cast<size_t>(settings_.rewind_seconds) * 60u + RewindStride() - 1u) / RewindStride());
    }
}


void App::EndSession() {
    if (!session_) {
        return;
    }
    SaveSettings(); // while game_key_ still says whose playing time it was
    played_ = 0.0;
    pad_paused_ = false;
    rewind_hold_ = false;
    rewind_.Clear();
    cheats_.clear();
    show_cheats_ = false;
    session_.reset();
}


void App::Boot(const runtime::BootConfig& config, const std::vector<std::string>& problems, core::SaveLocks keep) {
    const bool ds_boot = runtime::RuntimeKernel::ResolveMode(config) == core::EmuMode::DS;
    if (ds_boot && config.dsi_mode) {
        if (const std::string missing = MissingDsiFiles(config); !missing.empty()) {
            ShowMissingDsiFiles(missing);
            return;
        }
    } else if (ds_boot && (config.ds_menu || config.ds_boot_mode == core::DsBootMode::DsFirmware)) {
        if (const std::string missing = MissingDsFiles(config); !missing.empty()) {
            ShowMissingDsFiles(missing);
            return;
        }
    }
    // Only the files this console reads: a GBA game does not care about the DS firmware.
    const bool uses_gba_bios = (!ds_boot && !config.gb_rom_path) || config.slot2_rom_path;
    std::vector<std::string> notices;
    std::copy_if(problems.begin(), problems.end(), std::back_inserter(notices), [&](const std::string& problem) {
        if (problem.rfind("GBA BIOS", 0) == 0) return uses_gba_bios;
        if (problem.rfind("DSi ", 0) == 0) return ds_boot && config.dsi_mode;
        if (problem.rfind("DS ", 0) == 0) return ds_boot && !config.dsi_mode;
        if (problem.rfind("GB boot ROM", 0) == 0 || problem.rfind("GBC boot ROM", 0) == 0) return config.gb_rom_path.has_value();
        return true;
    });
    using boot::SystemFile;
    for (const auto& [file, used, kind] : {std::make_tuple(&config.gba_bios_path, uses_gba_bios, SystemFile::GbaBios),
             std::make_tuple(&config.nds_bios7_path, ds_boot && !config.dsi_mode, SystemFile::DsBios),
             std::make_tuple(&config.nds_bios9_path, ds_boot && !config.dsi_mode, SystemFile::DsBios),
             std::make_tuple(&config.nds_firmware_path, ds_boot && !config.dsi_mode, SystemFile::DsFirmware),
             std::make_tuple(&config.dsi_bios7_path, ds_boot && config.dsi_mode, SystemFile::DsiBios),
             std::make_tuple(&config.dsi_bios9_path, ds_boot && config.dsi_mode, SystemFile::DsiBios),
             std::make_tuple(&config.dsi_firmware_path, ds_boot && config.dsi_mode, SystemFile::DsiFirmware),
             std::make_tuple(&config.dsi_nand_path, ds_boot && config.dsi_mode, SystemFile::DsiNand)}) {
        if (used && *file) {
            if (const boot::RomCheck check = boot::CheckSystemFile(**file, kind); !check.error.empty()) {
                notices.push_back(check.error + " Games may not start (Settings > BIOS files).");
            }
        }
    }
    for (const auto* rom : {&config.nds_rom_path, &config.gba_rom_path, &config.slot2_rom_path, &config.gb_rom_path}) {
        if (rom->has_value()) {
            const boot::RomCheck check = boot::CheckRom(**rom, rom == &config.nds_rom_path);
            if (!check.error.empty()) {
                ShowError(check.error); // the running game goes on
                return;
            }
            if (!check.warning.empty()) {
                notices.push_back(check.warning);
            }
            if (std::string shared = boot::SharedSaveWarning(**rom); !shared.empty()) {
                notices.push_back(std::move(shared));
            }
        }
    }
    if (ds_boot && config.slot2_rom_path) {
        if (const std::string problem = boot::CheckSlot2(config.nds_rom_path, *config.slot2_rom_path); !problem.empty()) {
            ShowError(problem);
            return;
        }
    }
    if (!KeepSaves()) {
        return;
    }
    // The old session goes first: it writes its save file before the new one reads it. Its save locks
    // are handed over, so no other window slips in when the same game restarts.
    const bool from_start_page = !session_;
    using Carts = decltype(carts_);
    const auto inserted = [](const runtime::BootConfig& c) { return Carts{c.nds_rom_path, c.slot2_rom_path}; };
    const std::optional<Carts> carts_before = DsSession() ? std::optional(inserted(session_->config())) : std::nullopt;
    if (session_) {
        keep = session_->locks();
    }
    EndSession();
    const auto old_layout = std::make_tuple(Scale(), Layout(), Rotation(), Widescreen());
    game_key_.clear();
    slots_stale_ = true;
    vault_stale_ = true;
    recents_stale_ = true;
    have_frame_ = false;
    uploaded_picture_.clear();
    has_prev_ = false;
    previous_mask_ = 0u;
    previous_touch_ = false;
    paddle_motion_ = slide_dx_ = slide_dy_ = 0;
    became_gba_ = false;
    quit_warned_ = false;
    sd_warned_ = false;
    rewind_noted_ = false;
    notices_.clear();
    frame_stats_ = {};
    frame_stats_.KeepSeconds(!options_.frame_stats.empty());
    frame_stats_skip_ = 60u;
    underruns_ = 0u;
    covered_ = 0u;
    bios_calls_warned_ = false;
    std::string error;
    runtime::BootConfig boot = config;
    const auto& video_rom = config.nds_rom_path;
    const auto video_game = video_rom ? settings_.games.find(AbsoluteKey(*video_rom)) : settings_.games.end();
    const auto video = video_game == settings_.games.end() ? GameOverrides{} : video_game->second;
    boot.ds_3d_scale = video.ds_3d_scale.value_or(settings_.ds_3d_scale);
    boot.ds_3d_texture_filter = video.ds_3d_texture_filter.value_or(settings_.ds_3d_texture_filter);
    boot.slot2_accessory = settings_.slot2_accessory;
    boot.local_wireless = settings_.local_wireless;
    boot.ds_wfc_enabled = settings_.ds_wfc_enabled;
    boot.ds_wfc_dns = settings_.ds_wfc_dns;
    boot.gba_wireless_adapter = settings_.gba_wireless_adapter;
    boot.lan_peer_ip = settings_.lan_peer_ip;
    boot.lan_player_slot = settings_.lan_player_slot;
    boot.super_game_boy = settings_.super_game_boy;
    // From the options, not `config`: on a restart that has the card of the session before.
    const bool own_card = options_.boot.dsi_sd_image.empty();
    boot.dsi_sd_card = options_.boot.dsi_sd_card && (!own_card || settings_.dsi_sd_card);
    boot.dldi_enabled = settings_.dldi_enabled;
    boot.dsi_sd_image = own_card ? settings_.dsi_sd_image : options_.boot.dsi_sd_image;
    const bool uses_sd = ds_boot && (boot.dsi_mode ? boot.dsi_sd_card : boot.nds_rom_path.has_value());
    boot.dsi_sd_write_back = own_card && settings_.dsi_sd_write_back && uses_sd && !boot.dsi_sd_image.empty();
    session_ = Session::Start(boot, error, keep);
    keep = {};
    const auto& rom = config.gb_rom_path ? config.gb_rom_path : config.nds_rom_path ? config.nds_rom_path : config.gba_rom_path ? config.gba_rom_path : config.slot2_rom_path;
    if (!session_) {
        RebuildBindings();
        SDL_SetWindowTitle(window_, kTitle);
        error_rom_ = rom.value_or(std::filesystem::path());
        const bool backups = rom && !core::ListVault(std::filesystem::path(*rom).replace_extension(".sav")).empty();
        ShowError("Could not start the game: " + error, backups ? ErrorAction::SaveBackups : ErrorAction::None);
        return;
    }
    if (DsSession() && carts_before != inserted(config)) { // a plain restart leaves what is being set up in the window
        carts_ = inserted(config);
    }
    carts_stale_ = true;
    if (!config.ds_menu && !config.dsi_menu) {
        game_key_ = rom ? AbsoluteKey(*rom) : std::string();
    }
    RebuildBindings();
    ApplyDsVideo();
    if (old_layout != std::make_tuple(Scale(), Layout(), Rotation(), Widescreen()) || (from_start_page && Scale() < 2)) {
        ResizeWindow();
    }
    paused_ = false;
    auto_paused_ = false;
    const runtime::BootConfig& started = session_->config();
    std::vector<const char*> unkept;
    const auto& primary = started.gb_rom_path ? started.gb_rom_path : ds_boot ? started.nds_rom_path : started.gba_rom_path;
    if (started.save_in_memory && primary && boot::SharedSaveWarning(*primary).empty()) {
        unkept.push_back("this game's save");
    }
    if (started.slot2_save_in_memory && started.slot2_rom_path && boot::SharedSaveWarning(*started.slot2_rom_path).empty()) {
        unkept.push_back("the Slot-2 cartridge's save");
    }
    if (started.firmware_save_in_memory && !started.dsi_mode) {
        unkept.push_back("the DS firmware's settings");
    }
    if (boot.dsi_sd_write_back && !started.dsi_sd_write_back) {
        notices.push_back("Changes to the SD card will NOT be kept: its image is read-only, open in another window, or not a formatted SD card image.");
    }
    if (!unkept.empty()) {
        std::string names;
        for (size_t i = 0; i < unkept.size(); ++i) {
            if (i != 0) {
                names += i + 1 == unkept.size() ? " and " : ", ";
            }
            names += unkept[i];
        }
        std::string warning = "Another window is using " + names + ", so changes to " +
            (unkept.size() == 1 ? "it" : "them") + " will NOT be kept in this window.";
        if (started.save_in_memory || started.slot2_save_in_memory) {
            warning += " To play side by side, copy the ROM under another name with its own .sav.";
        }
        notices.push_back(std::move(warning));
    }
    for (std::string& notice : notices) {
        ShowNotice(std::move(notice));
    }
    const std::string name = GameName();
    SDL_SetWindowTitle(window_, (std::string(kTitle) + " - " + name).c_str());
    std::cerr << "[emugbds] started a " << (session_->kernel().active_mode() == core::EmuMode::GB ? "GB" : session_->kernel().active_mode() == core::EmuMode::GBA ? "GBA" : "DS") << " game\n";
    if (rom) {
        const std::filesystem::path stored = std::filesystem::u8path(AbsoluteKey(*rom));
        settings_.AddRecentRom(stored.u8string()); // absolute, so the list works from any working folder
        settings_.last_directory = stored.parent_path().u8string();
    }
    rewind_.Clear();
    rewind_frame_tick_ = 0u;
    ConfigureRewind();
    LoadCheats();
    SaveSettings();
}


// The DS restarted as a GBA with the Slot-2 cartridge: from here on it is that game, with its own settings and states.
void App::EnterGbaMode() {
    const std::filesystem::path rom = GameRom().value();
    SaveSettings(); // while game_key_ still says whose playing time it was
    played_ = 0.0;
    game_key_ = AbsoluteKey(rom);
    slots_stale_ = true;
    vault_stale_ = true;
    rewind_noted_ = false;
    rewind_.Clear();
    rewind_frame_tick_ = 0u;
    LoadCheats();
    previous_mask_ = 0u; // the button that picked the game is not pressed in it
    RebuildBindings();
    frame_stats_skip_ = 60u;
    SDL_SetWindowTitle(window_, (std::string(kTitle) + " - " + GameName()).c_str());
    settings_.AddRecentRom(game_key_);
    recents_stale_ = true;
    SaveSettings();
}


void App::ResetGame() {
    if (session_) {
        const runtime::BootConfig config = session_->config();
        Boot(config);
        ShowStatus("Restarted");
    }
}


std::string App::AbsoluteKey(const std::filesystem::path& path) {
    std::error_code error;
    const std::filesystem::path absolute = std::filesystem::absolute(path, error);
    return (error ? path : absolute).u8string();
}


bool App::DsSession() const {
    return session_ && session_->config().mode_hint == core::ModeHint::DS;
}


void App::CloseGame() {
    if (!KeepSaves()) {
        return;
    }
    EndSession();
    game_key_.clear();
    notices_.clear();
    recents_stale_ = true;
    RebuildBindings();
    have_frame_ = false;
    uploaded_picture_.clear();
    has_prev_ = false;
    SDL_SetWindowTitle(window_, kTitle);
}


std::optional<std::filesystem::path> App::GameRom() const {
    if (!session_) {
        return std::nullopt;
    }
    const runtime::BootConfig& config = session_->config();
    return session_->kernel().active_mode() == core::EmuMode::GB ? config.gb_rom_path
        : session_->kernel().active_mode() == core::EmuMode::DS ? config.nds_rom_path
        : config.gba_rom_path ? config.gba_rom_path : config.slot2_rom_path;
}


// For the status bar: what became of the running game's battery save.
std::string App::SaveStatus() const {
    const std::optional<std::filesystem::path> rom = GameRom();
    if (!rom.has_value()) {
        return {};
    }
    const core::BatteryFile& battery = session_->battery();
    if (battery.path().empty()) {
        const runtime::BootConfig& config = session_->config();
        return config.save_in_memory || config.slot2_save_in_memory ? "Save: not kept after closing" : "Save: none";
    }
    if (battery.write_failed()) {
        return "Save: CANNOT BE WRITTEN";
    }
    if (battery.dirty()) {
        return "Save: writing";
    }
    if (battery.archive_failed()) {
        return "Saved without backup";
    }
    std::error_code error;
    return std::filesystem::exists(battery.path(), error) ? "Save: on disk" : "Save: none yet";
}


std::string App::GameName() const {
    if (!session_) {
        return {};
    }
    const std::optional<std::filesystem::path> rom = GameRom();
    if (session_->config().dsi_menu && session_->kernel().active_mode() == core::EmuMode::DS) {
        return "DSi menu";
    }
    const bool menu = session_->config().ds_menu && session_->kernel().active_mode() == core::EmuMode::DS;
    return menu || !rom ? "DS menu" : rom->stem().u8string();
}


std::optional<std::filesystem::path> App::DsSavePath() const {
    if (!session_ || !session_->config().nds_rom_path.has_value()) {
        return std::nullopt;
    }
    std::filesystem::path path = *session_->config().nds_rom_path;
    path.replace_extension(".sav"); // as inds::Core::LoadPrimaryRom
    return path;
}


void App::RecreateSave(const std::filesystem::path& save, uint32_t size) {
    // The dialog named this file; a ROM dropped while it was open may have started another game.
    if (DsSavePath() != save) {
        ShowError("A different game is running now; no save was replaced.");
        return;
    }
    if (ReplaceSave(save, std::vector<uint8_t>(size, 0xFFu))) { // an erased chip reads FFh
        ShowStatus("New save chip created; the game restarted");
    }
}


// Puts `bytes` in place of `save`, whose game may be running here: then it ends first (its last changes
// go to the backups), and starts again with the new save. The lock is held throughout.
bool App::ReplaceSave(const std::filesystem::path& save, const std::vector<uint8_t>& bytes) {
    constexpr const char* kElsewhere = "Another emuGBDS window has this game open. Close it there first; the save was not changed.";
    core::SaveLocks locks;
    std::optional<runtime::BootConfig> restart;
    if (session_) {
        const runtime::BootConfig& config = session_->config();
        for (const auto* rom : {&config.nds_rom_path, &config.gba_rom_path, &config.slot2_rom_path, &config.gb_rom_path}) {
            if (rom->has_value() && AbsoluteKey(std::filesystem::path(**rom).replace_extension(".sav")) == AbsoluteKey(save)) {
                restart = config;
            }
        }
        if (restart) {
            locks = session_->locks();
        }
    }
    if (restart ? !locks.Holds(save) : !locks.Claim(save, {})) {
        ShowError(kElsewhere);
        return false;
    }
    if (restart) {
        if (!KeepSaves()) {
            return false;
        }
        EndSession();
    }
    std::string error;
    const bool replaced = core::RestoreSave(save, bytes, error);
    vault_stale_ = true;
    if (restart) {
        Boot(*restart, {}, locks);
    }
    if (!replaced) {
        ShowError(error);
    }
    return replaced && (!restart || session_);
}

} // namespace emugbds::frontend
