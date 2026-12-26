#include "AppWindow.h"

namespace emugbds::frontend {
namespace {

constexpr std::array<MemoryRegion, 5> kGbaRegions = {{
    {"EWRAM", true, 0x02000000u, 0x40000u},
    {"IWRAM", true, 0x03000000u, 0x8000u},
    {"Palette", true, 0x05000000u, 0x400u},
    {"VRAM", true, 0x06000000u, 0x18000u},
    {"OAM", true, 0x07000000u, 0x400u},
}};

constexpr std::array<MemoryRegion, 9> kDsRegions = {{
    {"Main RAM", true, 0x02000000u, 0x400000u},
    {"ARM7 WRAM", false, 0x03800000u, 0x10000u},
    {"Palettes", true, 0x05000000u, 0x800u},
    {"Engine A BG VRAM", true, 0x06000000u, 0x80000u},
    {"Engine B BG VRAM", true, 0x06200000u, 0x20000u},
    {"Engine A OBJ VRAM", true, 0x06400000u, 0x40000u},
    {"Engine B OBJ VRAM", true, 0x06600000u, 0x20000u},
    {"LCDC VRAM", true, 0x06800000u, 0xA4000u},
    {"OAM", true, 0x07000000u, 0x800u},
}};

constexpr int kRealDsGap = 90; // about what the hinge hides, in the screens' own pixels

constexpr std::array<const char*, 5> kLayerNames = {"BG0", "BG1", "BG2", "BG3", "OBJ"};

} // namespace

bool App::BeginDialog(const char* name, bool* open, const ImVec2& size) {
    PrepareDialogWindow(size);
    const bool visible = ImGui::Begin(name, open);
    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)) {
        dialog_focus_ = true;
        if (!Capturing() && !ImGui::IsAnyItemActive() && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            *open = false;
        }
    }
    return visible;
}


void App::DrawUi() {
    dialog_focus_ = false; // the dialogs below say otherwise
    menu_visible_ = !fullscreen_ || (mouse_y_ >= 0 && mouse_y_ < menu_height_) ||
        ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
    if (menu_visible_) {
        DrawMenuBar();
    } else if (!ImGui::GetIO().WantCaptureMouse && SecondsSince(mouse_time_) > kPointerSeconds) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_None);
    }
    std::filesystem::path chosen;
    if (browser_.Draw(chosen)) {
        if (browse_ == Browse::Rom) {
            OpenRom(chosen);
        } else if (browse_ == Browse::Slot1 || browse_ == Browse::Slot2) {
            SetSlot(browse_ == Browse::Slot1 ? 1 : 2, chosen);
        } else {
            const int index = static_cast<int>(browse_) - static_cast<int>(Browse::GbaBios);
            *PathSetting(index) = chosen.u8string();
            CopyToBuffer(*PathSetting(index), path_edit_[static_cast<size_t>(index)].data(), path_edit_[0].size());
            SaveSettings();
        }
    }
    DrawStatusBar();
    if (!session_) {
        DrawStartPage();
    }
    DrawSettingsWindow();
    DrawSlotsWindow();
    DrawVaultWindow();
    DrawDebugWindow();
    DrawNotices();
    DrawPopups();
    popup_open_ = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
}


void App::BrowseForRom() {
    browse_ = Browse::Rom;
    browser_.Open("Open ROM", std::filesystem::u8path(settings_.last_directory), {".gba", ".nds"});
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
        for (int slot = 1; slot <= 2; ++slot) {
            if (ImGui::BeginMenu(slot == 1 ? "Slot-1 card" : "Slot-2 cartridge")) {
                const std::optional<std::filesystem::path> cartridge = SlotCartridge(slot);
                ImGui::TextDisabled("%s", cartridge.has_value() ? cartridge->filename().u8string().c_str() : "Empty");
                if (ImGui::MenuItem(slot == 1 ? "Insert NDS game..." : "Insert GBA cartridge...")) {
                    browse_ = slot == 1 ? Browse::Slot1 : Browse::Slot2;
                    browser_.Open(slot == 1 ? "Insert NDS game" : "Insert GBA cartridge",
                        std::filesystem::u8path(settings_.last_directory), {slot == 1 ? ".nds" : ".gba"});
                }
                if (ImGui::MenuItem("Eject", nullptr, false, cartridge.has_value())) {
                    SetSlot(slot, std::nullopt);
                }
                ImGui::EndMenu();
            }
        }
        if (ImGui::MenuItem("Start DS menu")) {
            StartDsMenu();
        }
        ImGui::SetItemTooltip("Boots the DS menu with the cartridges in both slots");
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
        ImGui::Separator();
        const bool ds_active = running && !gba_active;
        const bool lid_closed = ds_active && session_->ds().core().lid_closed();
        if (ImGui::MenuItem("Close the DS lid", nullptr, lid_closed, ds_active)) {
            session_->ds().SetLidClosed(!lid_closed);
        }
        ImGui::SetItemTooltip("Most games sleep until the lid opens again");
        if (ImGui::MenuItem("Screenshot", HotkeyLabel(Hotkey::Screenshot), false, running && have_frame_)) {
            SaveScreenshot();
        }
        ImGui::EndMenu();
    }

    if (ImGui::BeginMenu("View")) {
        if (ImGui::BeginMenu(ShowingDs() ? "Window size (DS)" : "Window size (GBA)")) {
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
            for (const DsLayout layout : {DsLayout::Vertical, DsLayout::Horizontal}) {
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
        ImGui::EndMenu();
    }

    if (ImGui::BeginMenu("Tools")) {
        ImGui::MenuItem("CPU / IO panel", HotkeyLabel(Hotkey::Debug), &show_debug_);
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
            const auto region_items = [&](const auto& regions) {
                for (const MemoryRegion& region : regions) {
                    if (ImGui::MenuItem(region.name)) {
                        DumpMemory(region);
                    }
                }
            };
            if (gba_active) {
                region_items(kGbaRegions);
            } else {
                region_items(kDsRegions);
            }
            ImGui::EndMenu();
        }
        ImGui::Separator();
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
    const bool message = !status_.empty() && SecondsSince(status_time_) < kStatusSeconds;
    ImGuiViewport* viewport = ImGui::GetMainViewport();
    const ImVec2 bottom_left(viewport->Pos.x, viewport->Pos.y + viewport->Size.y);
    if (StatusBarHeight() == 0) {
        DrawFps();
        if (message) {
            const ImVec2 pad = ImGui::GetStyle().WindowPadding;
            const ImVec2 text = ImGui::CalcTextSize(status_.c_str());
            const ImVec2 min(bottom_left.x + pad.x, bottom_left.y - text.y - pad.y * 3.0f);
            ImDrawList* draw = ImGui::GetForegroundDrawList(viewport);
            draw->AddRectFilled(min, ImVec2(min.x + text.x + pad.x * 2.0f, min.y + text.y + pad.y * 2.0f),
                ImGui::GetColorU32(ImGuiCol_PopupBg), ImGui::GetStyle().FrameRounding);
            draw->AddText(ImVec2(min.x + pad.x, min.y + pad.y), ImGui::GetColorU32(ImGuiCol_Text), status_.c_str());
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
        ImGui::TextUnformatted(status_.c_str());
    } else if (session_) {
        const bool gba = session_->kernel().active_mode() == core::EmuMode::GBA;
        std::string left = gba ? "GBA" : "DS";
        left += paused_ ? "   Paused" : !gba && session_->ds().core().sleeping() ? "   Asleep (lid closed)"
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


void App::DrawFps() {
    if (!settings_.show_fps || !session_) {
        return;
    }
    char speed[48];
    std::snprintf(speed, sizeof(speed), paused_ ? "Paused" : "%.0f fps", fps_);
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
    if (!ImGui::Begin("CPU / IO", &show_debug_)) {
        ImGui::End();
        return;
    }
    if (session_) {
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
        resume_after_ask_ = !paused_;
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
    ImGui::TextDisabled("Game Boy Advance and Nintendo DS");
    ImGui::EndGroup();
    ImGui::Spacing();
    ImGui::TextWrapped("Written from hardware documentation alone. Everything stays on this PC: no accounts, no telemetry.");
    ImGui::SeparatorText("Thanks to");
    SDL_version sdl{};
    SDL_GetVersion(&sdl);
    ImGui::BulletText("Martin Korth, for GBATEK");
    ImGui::BulletText("Sam Lantinga and contributors, for SDL %u.%u.%u", sdl.major, sdl.minor, sdl.patch);
    ImGui::BulletText("Omar Cornut and contributors, for Dear ImGui %s", IMGUI_VERSION);
    ImGui::BulletText("The authors of the public test ROMs");
    ImGui::Spacing();
    if (ImGui::Button("Copy diagnostics")) {
        ImGui::SetClipboardText(Diagnostics().c_str());
        ShowStatus("Copied; paste it into a bug report");
    }
    ImGui::SetItemTooltip("Versions, graphics card and speed. No file names or folders.");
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


// For a bug report. It is meant to be posted, so nothing in it names a file, a folder or a person.
std::string App::Diagnostics() const {
    std::string text = std::string(kTitle) + "\n";
    const auto line = [&text](const char* name, const std::string& value) { text += std::string(name) + ": " + value + "\n"; };
    const auto gl = [](GLenum name) {
        const GLubyte* value = glGetString(name);
        return std::string(value != nullptr ? reinterpret_cast<const char*>(value) : "unknown");
    };
    line("System", std::string(SDL_GetPlatform()) + ", " + std::to_string(SDL_GetCPUCount()) + " threads, " + std::to_string(SDL_GetSystemRAM()) + " MB");
    line("Graphics", gl(GL_RENDERER) + ", OpenGL " + gl(GL_VERSION));
    line("Screen scale", std::to_string(static_cast<int>(ui_scale_ * 100.0f)) + "%");
    line("Sound", audio_failed_ ? std::string("no device") : SDL_GetCurrentAudioDriver() != nullptr ? SDL_GetCurrentAudioDriver() : "not open");
    if (session_) {
        const runtime::BootConfig& config = session_->config();
        const bool gba = session_->kernel().active_mode() == core::EmuMode::GBA;
        line("Running", gba ? "GBA" : "DS");
        line("BIOS", gba ? (config.gba_bios_path ? "file" : "built in")
                         : (MissingDsFiles(config).empty() ? "files" : "built in, at least in part"));
        char numbers[128];
        std::snprintf(numbers, sizeof(numbers), "%.2f fps, slowest 1%% %.1f fps, longest %.1f ms, %llu sound gaps", frame_stats_.average_fps(),
            frame_stats_.low_fps(0.01), frame_stats_.worst_ms(), static_cast<unsigned long long>(underruns_));
        line("Frames", numbers);
        line("Save", SaveStatus());
    }
    return text;
}

} // namespace emugbds::frontend
