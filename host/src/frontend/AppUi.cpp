#include "AppWindow.h"

namespace emugbds::frontend {
namespace {

constexpr int kRealDsGap = 90; // about what the hinge hides, in the screens' own pixels

constexpr std::array<const char*, 5> kLayerNames = {"BG0", "BG1", "BG2", "BG3", "OBJ"};

} // namespace

bool App::BeginDialog(const char* name, bool* open, const ImVec2& size) {
    PrepareDialogWindow(size);
    const bool visible = ImGui::Begin(name, open, ImGuiWindowFlags_NoCollapse);
    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)) {
        dialog_focus_ = true;
        if (!Capturing() && !popup_open_ && !ImGui::IsAnyItemActive() && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            *open = false;
        }
    }
    return visible;
}


void App::DrawUi() {
    dialog_focus_ = debug_focus_ = false; // the windows below say otherwise
    menu_visible_ = !fullscreen_ || (mouse_y_ >= 0 && mouse_y_ < menu_height_) ||
        ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
    if (menu_visible_) {
        DrawMenuBar();
    } else if (!ImGui::GetIO().WantCaptureMouse && SecondsSince(mouse_time_) > kPointerSeconds) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_None);
    }
    std::filesystem::path chosen;
    if (browser_.Draw(chosen)) {
        ApplyPickedFile(browse_, chosen);
    }
    DrawStatusBar();
    if (!session_) {
        DrawStartPage();
    }
    DrawSettingsWindow();
    DrawSlotsWindow();
    DrawVaultWindow();
    DrawCartsWindow();
    DrawPropertiesWindow();
    DrawReportWindow();
    DrawCheatsWindow();
    DrawDebugWindow();
    DrawMemoryWindow();
    DrawNotices();
    DrawPopups();
    popup_open_ = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
}


void App::ApplyPickedFile(Browse kind, const std::filesystem::path& chosen) {
    if (kind == Browse::Rom) {
        OpenRom(chosen);
    } else if (kind == Browse::DsiSd) {
        settings_.dsi_sd_image = chosen.u8string();
        CopyToBuffer(settings_.dsi_sd_image, sd_path_edit_.data(), sd_path_edit_.size());
        SaveSettings();
    } else if (kind == Browse::Slot1 || kind == Browse::Slot2) {
        if (chosen.has_parent_path()) {
            settings_.last_directory = chosen.parent_path().u8string();
            SaveSettings();
        }
        SetSlot(kind == Browse::Slot1 ? 1 : 2, chosen);
    } else {
        const int index = static_cast<int>(kind) - static_cast<int>(Browse::GbaBios);
        *PathSetting(index) = chosen.u8string();
        if (chosen.has_parent_path()) {
            settings_.last_bios_directory = chosen.parent_path().u8string();
        }
        bios_stale_ = true;
        CopyToBuffer(*PathSetting(index), path_edit_[static_cast<size_t>(index)].data(), path_edit_[0].size());
        SaveSettings();
    }
}


void App::OpenFilePicker(Browse kind, const std::string& title, const std::filesystem::path& initial_dir,
                         const std::vector<FileFilter>& filters, std::vector<std::string> fallback_extensions) {
    browse_ = kind;
    const bool is_bios = kind != Browse::Rom && kind != Browse::Slot1 && kind != Browse::Slot2;
    std::error_code ec;
    std::filesystem::path start = initial_dir;
    if (start.empty() || !std::filesystem::is_directory(start, ec)) {
        const std::string& remembered = is_bios ? settings_.last_bios_directory : settings_.last_directory;
        if (!remembered.empty()) {
            start = std::filesystem::u8path(remembered);
        }
    }
    if (start.empty() || !std::filesystem::is_directory(start, ec)) {
        const std::filesystem::path hint = is_bios ? std::filesystem::path("bios") : std::filesystem::path("roms");
        if (std::filesystem::is_directory(hint, ec)) {
            start = hint;
        } else if (is_bios && !settings_.last_directory.empty() &&
                   std::filesystem::is_directory(std::filesystem::u8path(settings_.last_directory), ec)) {
            start = std::filesystem::u8path(settings_.last_directory);
        } else {
            start = std::filesystem::current_path(ec);
        }
    }

    // Use the native OS file explorer for interactive runs; hidden UI tests keep the in-app picker.
    if (!options_.hidden) {
        FadeOutAudio();
        if (audio_stream_ != nullptr) {
            SDL_PauseAudioStreamDevice(audio_stream_);
        }
        std::filesystem::path chosen;
        std::filesystem::path visited;
        SDL_Window* owner = SDL_GetKeyboardFocus();
        if (owner == nullptr) {
            owner = window_;
        }
        const FileDialogResult result = OpenNativeFileDialog(owner, title, start, filters, chosen, &visited);
        if (audio_stream_ != nullptr) {
            SDL_ResumeAudioStreamDevice(audio_stream_);
        }
        // Reset frame pacing so time spent browsing in Explorer is not counted as a stall.
        last_frame_ = Clock::time_point{};
        next_frame_ = Clock::time_point{};
        if (result != FileDialogResult::Unavailable) {
            if (!visited.empty() && std::filesystem::is_directory(visited, ec)) {
                std::string& slot = is_bios ? settings_.last_bios_directory : settings_.last_directory;
                if (slot != visited.u8string()) {
                    slot = visited.u8string();
                    SaveSettings();
                }
            }
            if (result == FileDialogResult::Picked) {
                ApplyPickedFile(kind, chosen);
            }
            return;
        }
    }
    browser_.Open(title, start, std::move(fallback_extensions));
}


void App::BrowseForRom() {
    OpenFilePicker(
        Browse::Rom,
        "Open ROM",
        std::filesystem::u8path(settings_.last_directory),
        {
            {"All supported ROMs", "*.gb;*.gbc;*.gba;*.nds"},
            {"Game Boy / Game Boy Color", "*.gb;*.gbc"},
            {"Game Boy Advance", "*.gba"},
            {"Nintendo DS", "*.nds"},
            {"All files", "*.*"},
        },
        {".gb", ".gbc", ".gba", ".nds"});
}


void App::DrawMenuBar() {
    if (!ImGui::BeginMainMenuBar()) {
        return;
    }
    const bool running = session_ != nullptr;
    const bool gba_active = running && session_->kernel().active_mode() == core::EmuMode::GBA;

    if (ImGui::BeginMenu("File")) {
        if (ImGui::MenuItem("Open ROM...", HotkeyLabel(Hotkey::OpenRom))) {
            BrowseForRom();
        }
        if (ImGui::BeginMenu("Open recent", !settings_.recent_roms.empty())) {
            std::string pick;
            for (const std::string& rom : settings_.recent_roms) {
                if (ImGui::MenuItem(FileName(rom).c_str())) {
                    pick = rom;
                }
                ImGui::SetItemTooltip("%s", rom.c_str());
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Clear list (pinned games stay)")) {
                const std::vector<std::string> all = settings_.recent_roms;
                for (const std::string& rom : all) {
                    if (settings_.pinned_roms.count(rom) == 0u) {
                        settings_.RemoveRecentRom(rom);
                    }
                }
                recents_stale_ = true;
                SaveSettings();
            }
            ImGui::EndMenu();
            if (!pick.empty()) {
                OpenRom(std::filesystem::u8path(pick));
            }
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Cartridge slots...")) {
            OpenCarts();
        }
        ImGui::SetItemTooltip("A DS card and a GBA cartridge in the DS at the same time");
        if (ImGui::MenuItem("Start DS menu")) {
            StartDs(true);
        }
        ImGui::SetItemTooltip("Boots the DS menu with the cartridges in both slots");
        if (ImGui::MenuItem("Start DSi menu (experimental)")) {
            StartDsiMenu();
        }
        ImGui::SetItemTooltip("Boots the Nintendo DSi Launcher from your read-only NAND image");
        ImGui::Separator();
        if (ImGui::MenuItem("Settings...", HotkeyLabel(Hotkey::Settings))) {
            OpenSettings(settings_page_);
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Close game", nullptr, false, running)) {
            CloseGame();
        }
        if (ImGui::MenuItem("Exit", "Esc")) {
            quit_ = true;
        }
        ImGui::EndMenu();
    }

    if (ImGui::BeginMenu("Game")) {
        if (ImGui::MenuItem("Pause", HotkeyLabel(Hotkey::Pause), paused_, running)) {
            SetPaused(!paused_);
        }
        if (ImGui::MenuItem("Step frame", HotkeyLabel(Hotkey::Step), false, running && paused_)) {
            step_ = true;
        }
        const std::string fast_key = std::string(HotkeyLabel(Hotkey::FastForward)) +
            (settings_.fast_forward_toggles || *HotkeyLabel(Hotkey::FastForward) == '\0' ? "" : " (hold)");
        ImGui::MenuItem("Fast-forward", fast_key.c_str(), &fast_forward_toggle_);
        if (ImGui::MenuItem("Cheats...", nullptr, show_cheats_, running)) {
            show_cheats_ = !show_cheats_;
        }
        if (ImGui::MenuItem("Mute", HotkeyLabel(Hotkey::Mute), Muted())) {
            Muted() = !Muted();
            SaveSettings();
        }
        if (ImGui::MenuItem("Restart", HotkeyLabel(Hotkey::Restart), false, running)) {
            ResetGame();
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Save state", HotkeyLabel(Hotkey::SaveState), false, running)) {
            SaveGameState(1);
        }
        if (ImGui::MenuItem("Load state", HotkeyLabel(Hotkey::LoadState), false, running)) {
            LoadGameState(1);
        }
        if (ImGui::MenuItem("All save states...", HotkeyLabel(Hotkey::States), show_slots_, running)) {
            show_slots_ = !show_slots_;
        }
        const std::optional<std::filesystem::path> rom = GameRom();
        if (ImGui::MenuItem("Save backups...", nullptr, false, rom.has_value())) {
            OpenVault(*rom);
        }
        ImGui::SetItemTooltip("Earlier versions of the save the game itself writes");
        if (ImGui::MenuItem("Properties...", nullptr, false, rom.has_value())) {
            OpenProperties(*rom);
        }
        ImGui::Separator();
        const bool ds_active = running && session_->kernel().active_mode() == core::EmuMode::DS;
        const bool lid_closed = ds_active && session_->ds().core().lid_closed();
        if (ImGui::MenuItem("Close the DS lid", nullptr, lid_closed, ds_active)) {
            session_->ds().SetLidClosed(!lid_closed);
        }
        ImGui::SetItemTooltip("Most games sleep until the lid opens again");
        if (ImGui::MenuItem("Screenshot", HotkeyLabel(Hotkey::Screenshot), false, running && have_frame_)) {
            SaveScreenshot();
        }
        if (HasSolarSensor()) {
            ImGui::Separator();
            DrawSunlight();
        }
        ImGui::EndMenu();
    }

    if (ImGui::BeginMenu("View")) {
        if (ImGui::BeginMenu(ShowingDs() ? "Window size (DS)" : ShowingGb() ? "Window size (GB / GBC)" : "Window size (GBA)")) {
            for (int s = 1; s <= Settings::kMaxScale; ++s) {
                if (ImGui::MenuItem((std::to_string(s) + "x").c_str(), nullptr, Scale() == s)) {
                    Scale() = s;
                    ResizeWindow();
                    SaveSettings();
                }
            }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("DS screens")) {
            for (const DsLayout layout : {DsLayout::Vertical, DsLayout::Horizontal, DsLayout::Hybrid, DsLayout::Single}) {
                if (ImGui::MenuItem(LayoutLabel(layout), nullptr, Layout() == layout)) {
                    Layout() = layout;
                    ResizeWindow();
                    SaveSettings();
                }
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Swap the screens", HotkeyLabel(Hotkey::SwapScreens), settings_.ds_swap)) {
                SwapScreens();
            }
            if (ImGui::MenuItem("Gap as on a real DS", nullptr, settings_.ds_gap != 0)) {
                settings_.ds_gap = settings_.ds_gap != 0 ? 0 : kRealDsGap;
                ResizeWindow();
                SaveSettings();
            }
            ImGui::EndMenu();
        }
        if (ImGui::MenuItem("Whole-number scaling", nullptr, settings_.integer_scaling)) {
            settings_.integer_scaling = !settings_.integer_scaling;
            SaveSettings();
        }
        ImGui::SetItemTooltip("Every pixel the same size, with a border where the window does not fit");
        if (ImGui::MenuItem("Fullscreen", HotkeyLabel(Hotkey::Fullscreen), fullscreen_)) {
            ToggleFullscreen();
        }
        if (ImGui::MenuItem("Status bar", nullptr, settings_.show_status_bar)) {
            settings_.show_status_bar = !settings_.show_status_bar;
            ResizeWindow();
            SaveSettings();
        }
        if (ImGui::MenuItem("Speed over the picture", HotkeyLabel(Hotkey::ShowFps), settings_.show_fps)) {
            settings_.show_fps = !settings_.show_fps;
            SaveSettings();
        }
        ImGui::SetItemTooltip("In fullscreen, or without the status bar");
        if (ImGui::MenuItem("Frame times and sound gaps", nullptr, settings_.show_fps && settings_.show_frame_times)) {
            settings_.show_frame_times = !(settings_.show_fps && settings_.show_frame_times);
            settings_.show_fps |= settings_.show_frame_times;
            SaveSettings();
        }
        ImGui::SetItemTooltip("With the speed, over the picture");
        ImGui::EndMenu();
    }

    if (ImGui::BeginMenu("Tools")) {
        ImGui::MenuItem("CPU / IO panel", HotkeyLabel(Hotkey::Debug), &show_debug_);
        ImGui::MenuItem("Memory viewer", nullptr, &show_memory_, running);
        if (ImGui::BeginMenu("Layers")) {
            const auto layer_items = [&](const char* title, uint8_t& hidden) {
                ImGui::SeparatorText(title);
                for (size_t i = 0; i < kLayerNames.size(); ++i) {
                    const uint8_t bit = static_cast<uint8_t>(1u << i);
                    ImGui::PushID(&hidden);
                    if (ImGui::MenuItem(kLayerNames[i], nullptr, (hidden & bit) == 0u)) {
                        hidden = static_cast<uint8_t>(hidden ^ bit);
                    }
                    ImGui::PopID();
                }
            };
            layer_items("GBA", hidden_layers_[0]);
            layer_items("DS engine A", hidden_layers_[1]);
            layer_items("DS engine B", hidden_layers_[2]);
            ImGui::Separator();
            if (ImGui::MenuItem("Show all")) {
                hidden_layers_ = {};
            }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Dump memory", running)) {
            for (const MemoryRegion& region : MemoryRegions(gba_active, ShowingGb())) {
                if (ImGui::MenuItem(region.name)) {
                    DumpMemory(region);
                }
            }
            ImGui::EndMenu();
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Diagnostic report...")) {
            OpenReport();
        }
        ImGui::SetItemTooltip("Versions, settings and speed for a bug report, without file names or folders");
        if (ImGui::MenuItem("About emuGBDS")) {
            about_popup_ = true;
        }
        ImGui::EndMenu();
    }
    ImGui::EndMainMenuBar();
}


// The bar along the bottom: the latest message or what is running, then speed and the battery save.
// Without the bar (turned off, or fullscreen) a message shows over the picture for its few seconds.
void App::DrawStatusBar() {
    std::string text = !status_.empty() && SecondsSince(status_time_) < kStatusSeconds ? status_ : std::string();
    if (pad_paused_ && text.empty()) { // as long as it lasts: in fullscreen nothing else would say why the game stands still
        text = "Paused: gamepad disconnected. Connect it";
        text += *HotkeyLabel(Hotkey::Pause) != '\0' ? std::string(" or press ") + HotkeyLabel(Hotkey::Pause) + " to go on" : " to go on";
    }
    const bool message = !text.empty();
    ImGuiViewport* viewport = ImGui::GetMainViewport();
    const ImVec2 bottom_left(viewport->Pos.x, viewport->Pos.y + viewport->Size.y);
    if (StatusBarHeight() == 0) {
        if (message) {
            const ImVec2 pad = ImGui::GetStyle().WindowPadding;
            const ImVec2 size = ImGui::CalcTextSize(text.c_str());
            const ImVec2 min(bottom_left.x + pad.x, bottom_left.y - size.y - pad.y * 3.0f);
            ImDrawList* draw = ImGui::GetForegroundDrawList(viewport);
            draw->AddRectFilled(min, ImVec2(min.x + size.x + pad.x * 2.0f, min.y + size.y + pad.y * 2.0f),
                ImGui::GetColorU32(ImGuiCol_PopupBg), ImGui::GetStyle().FrameRounding);
            draw->AddText(ImVec2(min.x + pad.x, min.y + pad.y), ImGui::GetColorU32(ImGuiCol_Text), text.c_str());
        }
        return;
    }
    ImGui::SetNextWindowPos(ImVec2(bottom_left.x, bottom_left.y - static_cast<float>(StatusBarHeight())));
    ImGui::SetNextWindowSize(ImVec2(viewport->Size.x, static_cast<float>(StatusBarHeight())));
    ImGui::SetNextWindowViewport(viewport->ID);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Px(10.0f), ImGui::GetStyle().FramePadding.y));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, ImVec2(1.0f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImGui::GetStyleColorVec4(ImGuiCol_MenuBarBg));
    ImGui::Begin("##status", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoInputs |
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoBringToFrontOnFocus);
    std::string right;
    if (session_) {
        char speed[64];
        std::snprintf(speed, sizeof(speed), "%.0f%%   %.1f fps", paused_ ? 0.0 : fps_ / kFrameRate * 100.0, paused_ ? 0.0 : fps_);
        right = save_status_.empty() ? speed : save_status_ + "   " + speed;
    }
    const float right_x = ImGui::GetWindowWidth() - ImGui::CalcTextSize(right.c_str()).x - Px(10.0f);
    // The left part gives way when the window is narrow.
    ImGui::PushClipRect(viewport->Pos, ImVec2(viewport->Pos.x + right_x - Px(10.0f), bottom_left.y), true);
    if (message) {
        ImGui::TextUnformatted(text.c_str());
    } else if (session_) {
        const bool gba = session_->kernel().active_mode() == core::EmuMode::GBA;
        std::string left = ShowingGb() ? "GB" : gba ? "GBA" : "DS";
        left += paused_ ? "   Paused" : session_->kernel().active_mode() == core::EmuMode::DS && session_->ds().core().sleeping() ? "   Asleep (lid closed)"
            : FastForward() ? "   Fast-forward" : "";
        left += Muted() ? "   Muted" : "";
        ImGui::TextUnformatted(left.c_str());
    } else {
        ImGui::TextDisabled("No game running");
    }
    ImGui::PopClipRect();
    if (!right.empty()) {
        ImGui::SameLine(right_x);
        ImGui::TextUnformatted(right.c_str());
    }
    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(3);
}


// Called after the picture is in the background list, or it would be behind it.
void App::DrawFps() {
    if (!settings_.show_fps || !session_ || (!settings_.show_frame_times && StatusBarHeight() != 0)) {
        return;
    }
    char speed[128];
    int length = std::snprintf(speed, sizeof(speed), paused_ ? "Paused" : "%.0f fps", fps_);
    const auto add = [&](const char* format, auto... values) {
        length += std::snprintf(speed + length, sizeof(speed) - static_cast<size_t>(length), format, values...);
    };
    if (settings_.show_frame_times && !paused_) { // numbers of the last whole second, so the text stands still in between
        if (shown_average_ms_ > 0.0) {
            add("\n%.1f ms, longest %.1f", shown_average_ms_, shown_longest_ms_);
        }
        if (audio_failed_) {
            add("%s", "\nNo sound device");
        } else {
            add("\nSound gaps: %llu", static_cast<unsigned long long>(underruns_));
        }
    }
    ImGuiViewport* viewport = ImGui::GetMainViewport();
    const ImVec2 pad = ImGui::GetStyle().FramePadding;
    const ImVec2 size = ImGui::CalcTextSize(speed);
    const ImVec2 min(viewport->Pos.x + viewport->Size.x - size.x - pad.x * 3.0f,
        viewport->Pos.y + pad.y + static_cast<float>(menu_visible_ ? menu_height_ : 0));
    ImDrawList* draw = ImGui::GetBackgroundDrawList(viewport); // under the dialogs
    draw->AddRectFilled(min, ImVec2(min.x + size.x + pad.x * 2.0f, min.y + size.y + pad.y * 2.0f), IM_COL32(0, 0, 0, 150), ImGui::GetStyle().FrameRounding);
    draw->AddText(ImVec2(min.x + pad.x, min.y + pad.y), IM_COL32(255, 255, 255, 255), speed);
}


void App::DrawNotices() {
    if (notices_.empty()) {
        return;
    }
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float margin = Px(10.0f);
    const float width = std::min(Px(340.0f), viewport->Size.x - 2.0f * margin);
    ImGui::SetNextWindowPos(ImVec2(viewport->Pos.x + viewport->Size.x - margin,
        viewport->Pos.y + static_cast<float>(menu_height_) + margin), ImGuiCond_Always, ImVec2(1.0f, 0.0f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(width, 0.0f), ImVec2(width, viewport->Size.y - 2.0f * margin));
    ImGui::SetNextWindowViewport(viewport->ID);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImGui::GetStyleColorVec4(ImGuiCol_PopupBg));
    ImGui::Begin("##notices", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing);
    size_t dismissed = notices_.size();
    for (size_t i = 0; i < notices_.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        if (i != 0u) {
            ImGui::Separator();
        }
        ImGui::TextWrapped("%s", notices_[i].c_str());
        if (ImGui::SmallButton("Dismiss")) {
            dismissed = i;
        }
        ImGui::PopID();
    }
    ImGui::End();
    ImGui::PopStyleColor();
    if (dismissed < notices_.size()) {
        notices_.erase(notices_.begin() + static_cast<std::ptrdiff_t>(dismissed));
    }
}


void App::DrawDebugWindow() {
    if (!show_debug_) {
        return;
    }
    PrepareDialogWindow(ImVec2(430.0f, 520.0f));
    const bool visible = ImGui::Begin("CPU / IO", &show_debug_, ImGuiWindowFlags_NoCollapse);
    debug_focus_ = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
    if (debug_focus_ && !Capturing() && !popup_open_ && !ImGui::IsAnyItemActive() && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        show_debug_ = false;
    }
    if (!visible) {
        ImGui::End();
        return;
    }
    if (ImGui::CollapsingHeader("Performance monitor")) {
        DrawMonitor();
    } else if (session_) {
        ImGui::Text("Frames: %.2f fps, slowest 1%% %.1f fps, longest %.1f ms", frame_stats_.average_fps(), frame_stats_.low_fps(0.01), frame_stats_.worst_ms());
        ImGui::Text("Sound: %llu gaps, %.0f ms queued", static_cast<unsigned long long>(underruns_), audio_level_ * 1000.0);
        ImGui::Separator();
    }
    ImGui::PushFont(mono_font_); // the columns line up
    const auto registers = [](const char* id, const std::vector<std::pair<const char*, const arm::CpuState*>>& cpus) {
        if (!ImGui::BeginTable(id, static_cast<int>(cpus.size()) + 1, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders)) {
            return;
        }
        ImGui::TableSetupColumn("");
        for (const auto& cpu : cpus) {
            ImGui::TableSetupColumn(cpu.first);
        }
        ImGui::TableHeadersRow();
        static constexpr std::array<const char*, 16> kNames = {"R0", "R1", "R2", "R3", "R4", "R5", "R6", "R7", "R8",
            "R9", "R10", "R11", "R12", "SP", "LR", "PC"};
        for (size_t r = 0; r <= kNames.size(); ++r) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(r < kNames.size() ? kNames[r] : "CPSR");
            for (const auto& cpu : cpus) {
                ImGui::TableNextColumn();
                const uint32_t value = r < kNames.size() ? cpu.second->r[r] : cpu.second->cpsr;
                ImGui::Text("%08X", value);
            }
        }
        ImGui::EndTable();
    };
    const auto unsupported = [](const char* name, const arm::ArmCpu::UnsupportedArmStats& stats) {
        ImGui::TextWrapped("%s unsupported: generic %llu  thumb %llu  multiply %llu  block %llu  swi %llu", name,
            static_cast<unsigned long long>(stats.generic), static_cast<unsigned long long>(stats.thumb),
            static_cast<unsigned long long>(stats.multiply), static_cast<unsigned long long>(stats.block_transfer),
            static_cast<unsigned long long>(stats.software_interrupt));
    };

    if (!session_) {
        ImGui::TextDisabled("No game running.");
    } else if (ShowingGb()) {
        const auto& cpu = session_->gb().core().cpu();
        ImGui::Text("SM83  PC %04X  SP %04X", cpu.pc, cpu.sp);
        ImGui::Text("A %02X  F %02X  B %02X  C %02X", cpu.a, cpu.f, cpu.b, cpu.c);
        ImGui::Text("D %02X  E %02X  H %02X  L %02X", cpu.d, cpu.e, cpu.h, cpu.l);
    } else if (session_->kernel().active_mode() == core::EmuMode::GBA) {
        const cores::InHouseGbaCoreAdapter& gba = session_->gba();
        ImGui::Text("GBA  frame %llu", static_cast<unsigned long long>(gba.core().frame_counter()));
        ImGui::Text("DISPCNT %04X  DISPSTAT %04X  VCOUNT %u", gba.dispcnt(), gba.dispstat(), gba.vcount());
        ImGui::Text("BGCNT %04X %04X %04X %04X", gba.bgcnt(0), gba.bgcnt(1), gba.bgcnt(2), gba.bgcnt(3));
        ImGui::Text("IME %u  IE %04X  IF %04X", gba.ime(), gba.ie(), gba.iflags());
        unsupported("CPU", gba.unsupported_arm_stats());
        registers("gba_regs", {{"CPU", &gba.core().cpu()}});
    } else {
        const inds::Core& ds = session_->ds().core();
        const inds::Io& io = ds.memory().io();
        ImGui::Text("DS  frame %llu", static_cast<unsigned long long>(ds.frame_counter()));
        ImGui::Text("ARM9  IME %u  IE %08X  IF %08X  %s", io.ime(0), io.ie(0), io.iflags(0),
            ds.arm9_halted() ? "halted" : "running");
        ImGui::Text("ARM7  IME %u  IE %08X  IF %08X  %s", io.ime(1), io.ie(1), io.iflags(1),
            ds.arm7_halted() ? "halted" : "running");
        unsupported("ARM9", ds.arm9_cpu().unsupported_arm_stats());
        unsupported("ARM7", ds.arm7_cpu().unsupported_arm_stats());
        registers("ds_regs", {{"ARM9", &ds.arm9()}, {"ARM7", &ds.arm7()}});
    }
    ImGui::PopFont();
    ImGui::End();
}


void App::DrawPopups() {
    DrawSlotPopup();
    DrawVaultPopup();
    DrawAbout();

    if (std::exchange(ask_quit_, false)) {
        ImGui::OpenPopup("Leave emuGBDS?");
        resume_after_ask_ = !paused_ || std::exchange(pad_paused_, false);
        paused_ = true;
    }
    PrepareDialogWindow(ImVec2(400.0f, 0.0f));
    if (ImGui::BeginPopupModal("Leave emuGBDS?", nullptr, ImGuiWindowFlags_NoSavedSettings)) {
        ImGui::TextWrapped("The game's own save is written. Anything since the last time you saved in the game is lost, unless you make a save state first.");
        ImGui::Spacing();
        const bool leave = PrimaryButton("Leave");
        ImGui::SameLine();
        const bool stay = CancelButton("Keep playing");
        if (leave || stay) {
            ImGui::CloseCurrentPopup();
            quit_ = leave;
            paused_ = !resume_after_ask_;
        }
        ImGui::EndPopup();
    }

    if (std::exchange(error_popup_, false)) {
        ImGui::OpenPopup("Error");
    }
    PrepareDialogWindow(ImVec2(440.0f, 0.0f));
    if (ImGui::BeginPopupModal("Error", nullptr, ImGuiWindowFlags_NoSavedSettings)) {
        ImGui::TextWrapped("%s", error_.c_str());
        ImGui::Spacing();
        if (error_action_ != ErrorAction::None) {
            if (PrimaryButton(error_action_ == ErrorAction::BiosSettings ? "BIOS files..." : "Save backups...")) {
                ImGui::CloseCurrentPopup();
                if (error_action_ == ErrorAction::BiosSettings) {
                    OpenSettings(Page::Bios);
                } else {
                    OpenVault(error_rom_);
                }
            }
            ImGui::SameLine();
        }
        if (CancelButton("OK")) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    if (confirm_save_chip_) {
        ImGui::OpenPopup("Replace save?");
        confirm_save_chip_ = false;
    }
    PrepareDialogWindow(ImVec2(440.0f, 0.0f));
    if (ImGui::BeginPopupModal("Replace save?", nullptr, ImGuiWindowFlags_NoSavedSettings)) {
        const SaveChip& chip = kSaveChips[static_cast<size_t>(save_chip_choice_)];
        ImGui::TextWrapped("The game restarts with a blank %s. The current save goes to the save backups first.", chip.name);
        if (ImGui::Button("Replace and restart")) {
            ImGui::CloseCurrentPopup();
            RecreateSave(confirm_save_path_, chip.size);
        }
        ImGui::SameLine();
        if (CancelButton()) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}


void App::ShowStatus(std::string text) {
    status_ = std::move(text);
    status_time_ = Clock::now();
    awake_until_ = status_time_ + kAwakeTime;
}


void App::ShowNotice(std::string text) {
    std::cerr << "[emugbds] " << text << "\n";
    if (std::find(notices_.begin(), notices_.end(), text) != notices_.end()) {
        return;
    }
    constexpr size_t kMost = 4u;
    if (notices_.size() == kMost) {
        notices_.erase(notices_.begin());
    }
    notices_.push_back(std::move(text));
    awake_until_ = Clock::now() + kAwakeTime;
}


// The built-in BIOS lacks the GBA's music player (SWI 20h-24h), so a game that uses it plays on in silence and nobody knows why.
void App::WarnAboutBiosCalls() {
    if (bios_calls_warned_ || !session_ || session_->kernel().active_mode() != core::EmuMode::GBA || session_->config().gba_bios_path ||
        session_->gba().unsupported_arm_stats().software_interrupt == 0u) {
        return;
    }
    bios_calls_warned_ = true;
    ShowNotice("This game uses a part of the GBA BIOS that the built-in replacement lacks. If its music is missing or it stops, choose a BIOS file in Settings > BIOS files.");
}


void App::ShowError(std::string text, ErrorAction action) {
    std::cerr << "[emugbds] " << text << "\n";
    error_ = std::move(text);
    error_action_ = action;
    error_popup_ = true;
    awake_until_ = Clock::now() + kAwakeTime; // the game may have stopped with nobody touching anything
}


void App::DrawAbout() {
    if (std::exchange(about_popup_, false)) {
        ImGui::OpenPopup("About emuGBDS");
    }
    PrepareDialogWindow(ImVec2(460.0f, 0.0f));
    if (!ImGui::BeginPopupModal("About emuGBDS", nullptr, ImGuiWindowFlags_NoSavedSettings)) {
        return;
    }
    if (logo_ != 0u) {
        ImGui::Image(static_cast<ImTextureID>(static_cast<intptr_t>(logo_)), ImVec2(Px(48.0f), Px(48.0f)));
        ImGui::SameLine();
    }
    ImGui::BeginGroup();
    ImGui::TextUnformatted(kTitle);
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextDisabled("Game Boy, Game Boy Color, Game Boy Advance, Nintendo DS and (experimental) Nintendo DSi");
    ImGui::PopTextWrapPos();
    ImGui::EndGroup();
    ImGui::Spacing();
    ImGui::TextWrapped("Written from hardware documentation alone. No accounts, no ads, no telemetry. It never goes online and does not update itself: new versions are on its release page.");
    ImGui::SeparatorText("Thanks to");
    const int sdl_ver = SDL_GetVersion();
    ImGui::BulletText("Martin Korth, for GBATEK");
    ImGui::BulletText("Sam Lantinga and contributors, for SDL %d.%d.%d",
        SDL_VERSIONNUM_MAJOR(sdl_ver), SDL_VERSIONNUM_MINOR(sdl_ver), SDL_VERSIONNUM_MICRO(sdl_ver));
    ImGui::BulletText("Omar Cornut and contributors, for Dear ImGui %s", IMGUI_VERSION);
    ImGui::BulletText("The authors of the public test ROMs");
    ImGui::Spacing();
    if (ImGui::Button("Release page") && !OpenWebPage("https://github.com/Shrxmy/emuGBDS/releases")) {
        ShowError("The browser could not be opened.");
    }
    ImGui::SameLine();
    if (ImGui::Button("Diagnostic report...")) {
        ImGui::CloseCurrentPopup();
        OpenReport();
    }
    ImGui::SameLine();
    if (ImGui::Button("Show the log")) {
        std::cerr.flush();
        ShowInFolder(BasePath() / "emugbds.log");
    }
    ImGui::SameLine();
    if (CancelButton("Close")) {
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

} // namespace emugbds::frontend
