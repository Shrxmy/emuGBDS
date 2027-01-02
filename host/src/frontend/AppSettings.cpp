#include "AppWindow.h"

#include "emugbds/inds/UdpWifiLink.h"
#include "emugbds/inds/WfcAccessPoint.h"

namespace emugbds::frontend {
namespace {

constexpr std::array<int, 5> kFastForwardSpeeds = {2, 3, 4, 8, 0};
constexpr std::array<const char*, 5> kPlayerSlots = {"Auto", "Player 1 (Host)", "Player 2", "Player 3", "Player 4"};

void HintTooltip(const char* text) {
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::BeginTooltip();
        ImGui::PushTextWrapPos(Px(320.0f));
        ImGui::TextUnformatted(text);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

} // namespace

void App::OpenSettings(Page page) {
    settings_page_ = page;
    show_settings_ = true;
    bios_stale_ = true;
    for (int i = 0; i < static_cast<int>(kBiosNames.size()); ++i) {
        CopyToBuffer(*PathSetting(i), path_edit_[static_cast<size_t>(i)].data(), path_edit_[0].size());
    }
}


void App::DrawSettingsWindow() {
    if (!show_settings_) {
        StopCapturing(); // nothing left on screen asks for a key
        return;
    }
    if (BeginDialog("Settings", &show_settings_, ImVec2(720.0f, 580.0f))) {
        static constexpr std::array<std::pair<Page, const char*>, 8> kPages = {{
            {Page::General, "General"}, {Page::Video, "Video"}, {Page::Sound, "Sound"}, {Page::Controls, "Controls"},
            {Page::Saves, "Saves"}, {Page::Ds, "Nintendo DS"}, {Page::Bios, "BIOS files"}, {Page::Game, "This game"}}};
        if (game_key_.empty() && settings_page_ == Page::Game) {
            settings_page_ = Page::General;
        }
        ImGui::BeginChild("##pages", ImVec2(Px(144.0f), 0.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.0f, 0.5f));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(Px(10.0f), Px(5.0f)));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(Px(8.0f), Px(4.0f)));
        for (const auto& [page, name] : kPages) {
            if (page == Page::Game) {
                ImGui::Spacing();
                ImGui::Separator();
                ImGui::Spacing();
                ImGui::BeginDisabled(game_key_.empty());
            }
            const bool active = settings_page_ == page;
            const ImGuiStyle& st = ImGui::GetStyle();
            ImGui::PushStyleColor(ImGuiCol_Button, active ? st.Colors[ImGuiCol_Header] : ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, active ? st.Colors[ImGuiCol_Header] : st.Colors[ImGuiCol_HeaderHovered]);
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, st.Colors[ImGuiCol_HeaderActive]);
            if (ImGui::Button(name, ImVec2(-1.0f, Px(28.0f)))) {
                settings_page_ = page;
                bios_stale_ = true;
                StopCapturing();
            }
            ImGui::PopStyleColor(3);
            if (page == Page::Game) {
                ImGui::EndDisabled();
            }
        }
        ImGui::PopStyleVar(3);
        ImGui::EndChild();
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_ChildBg, Rgb(light_ ? 0xFFFFFFu : 0x1E2024u));
        ImGui::PushID(static_cast<int>(settings_page_));
        ImGui::BeginChild("##page", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar);
        switch (settings_page_) {
        case Page::General: DrawGeneralPage(); break;
        case Page::Video: DrawVideoPage(); break;
        case Page::Sound: DrawSoundPage(); break;
        case Page::Controls: DrawControlsPage(); break;
        case Page::Saves: DrawSavesPage(); break;
        case Page::Ds: DrawDsPage(); break;
        case Page::Bios: DrawBiosPage(); break;
        case Page::Game: DrawGamePage(); break;
        }
        ImGui::EndChild();
        ImGui::PopID();
        ImGui::PopStyleColor();
    }
    ImGui::End();
}


void App::NoteOverride(bool own) {
    if (own) {
        ImGui::TextDisabled("The running game has its own setting here (see This game).");
    }
}


void App::DrawGeneralPage() {
    ImGui::SeparatorText("Appearance");
    for (const auto& [theme, name] : {std::make_pair(Theme::System, "As in Windows"), std::make_pair(Theme::Dark, "Dark"), std::make_pair(Theme::Light, "Light")}) {
        if (ImGui::RadioButton(name, settings_.theme == theme)) {
            settings_.theme = theme;
            ApplyLook();
            SaveSettings();
        }
        if (theme != Theme::Light) {
            ImGui::SameLine();
        }
    }
    if (ImGui::Checkbox("Show the status bar", &settings_.show_status_bar)) {
        ResizeWindow();
        SaveSettings();
    }
    ImGui::SeparatorText("Running");
    if (ImGui::Checkbox("Pause when the window loses focus", &settings_.pause_on_focus_loss)) {
        SaveSettings();
    }
    const auto speed_label = [](int speed) { return speed == 0 ? std::string("Unlimited") : std::to_string(speed) + "x"; };
    ImGui::SetNextItemWidth(Px(140.0f));
    if (ImGui::BeginCombo("Fast-forward speed", speed_label(settings_.fast_forward_speed).c_str())) {
        for (const int speed : kFastForwardSpeeds) {
            if (ImGui::Selectable(speed_label(speed).c_str(), settings_.fast_forward_speed == speed)) {
                settings_.fast_forward_speed = speed;
                SaveSettings();
            }
        }
        ImGui::EndCombo();
    }
    if (ImGui::Checkbox("The fast-forward key switches it on and off", &settings_.fast_forward_toggles)) {
        fast_forward_hold_ = false;
        fast_forward_toggle_ = false;
        SaveSettings();
    }
    HintTooltip("Otherwise it runs fast while the key is held. The right trigger is always held.");
    if (ImGui::Checkbox("Enable rewind", &settings_.rewind_enabled)) {
        ConfigureRewind();
        SaveSettings();
    }
    HintTooltip("Hold the Rewind shortcut (default Backspace) to step backwards in time.");
    ImGui::BeginDisabled(!settings_.rewind_enabled);
    ImGui::SetNextItemWidth(Px(220.0f));
    ImGui::SliderInt("Rewind buffer", &settings_.rewind_seconds, 5, 60, "%d seconds", ImGuiSliderFlags_AlwaysClamp);
    if (ImGui::IsItemDeactivatedAfterEdit()) {
        ConfigureRewind();
        SaveSettings();
    }
    ImGui::EndDisabled();
    if (ImGui::Checkbox("Multiplayer: link cable (GB/GBC, GBA) and DS local wireless", &settings_.local_wireless)) {
        SaveSettings();
        ShowStatus("Takes effect when the game is restarted");
    }
    HintTooltip("Two GB/GBC windows or two to four GBA windows act as if joined by a link cable, and DS windows as if near each other. Off by default. Nothing leaves this PC unless you enter a peer IP below.");
    ImGui::BeginDisabled(!settings_.local_wireless);
    int gba_link_mode = settings_.gba_wireless_adapter ? 1 : 0;
    if (ImGui::Combo("GBA link mode", &gba_link_mode, "Link Cable\0GBA Wireless Adapter (experimental)\0")) {
        settings_.gba_wireless_adapter = gba_link_mode == 1;
        SaveSettings();
        ShowStatus("Takes effect when the game is restarted");
    }
    if (!lan_peer_editing_) CopyToBuffer(settings_.lan_peer_ip, lan_peer_edit_.data(), lan_peer_edit_.size());
    ImGui::SetNextItemWidth(Px(260.0f));
    ImGui::InputTextWithHint("Peer IP (optional, for LAN)", "Local PC only (e.g. 192.168.1.42)", lan_peer_edit_.data(), lan_peer_edit_.size());
    lan_peer_editing_ = ImGui::IsItemActive();
    if (ImGui::IsItemDeactivatedAfterEdit()) {
        settings_.lan_peer_ip = lan_peer_edit_.data();
        SaveSettings();
        ShowStatus("Takes effect when the game is restarted");
    }
    HintTooltip("The IPv4 address of the other PC, which needs this PC's address in the same place. Separate several with commas. "
        "While a game runs, what the link carries goes to these addresses, unencrypted. Windows may ask to allow emuGBDS on private networks.");
    const auto peers = inds::UdpWifiLink::ParsePeerAddresses(lan_peer_edit_.data());
    if (!peers) {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(ErrorColor(), "Not valid. Enter up to 7 numeric IPv4 addresses, no names. Until then, only this PC is used.");
        ImGui::PopTextWrapPos();
    } else if (!peers->empty() && settings_.lan_player_slot == 0) {
        ImGui::TextDisabled("Pick a different player slot on each PC.");
    }
    ImGui::SetNextItemWidth(Px(260.0f));
    if (ImGui::BeginCombo("Player slot", kPlayerSlots[static_cast<size_t>(settings_.lan_player_slot)])) {
        for (int slot = 0; slot < static_cast<int>(kPlayerSlots.size()); ++slot) {
            if (ImGui::Selectable(kPlayerSlots[static_cast<size_t>(slot)], settings_.lan_player_slot == slot)) {
                settings_.lan_player_slot = slot;
                SaveSettings();
                ShowStatus("Takes effect when the game is restarted");
            }
        }
        ImGui::EndCombo();
    }
    HintTooltip("Auto suits windows on one PC: the first one opened is player 1. Across two PCs, set Player 1 on one and Player 2 on the other, "
        "or both take the first place. Only one window per PC can use a given number.");
    ImGui::EndDisabled();
    if (ImGui::Checkbox("DS Online Wi-Fi (WFC indirect AP)", &settings_.ds_wfc_enabled)) {
        SaveSettings();
        ShowStatus("Takes effect when the game is restarted");
    }
    HintTooltip("Creates a virtual open emuGBDS access point for DS WFC Connection Setup and custom WFC servers. "
        "Off by default. When enabled, DS software can contact network addresses, including the internet. "
        "Works with Multiplayer off; takes precedence over DS local wireless when both are on.");
    if (!wfc_dns_editing_) CopyToBuffer(settings_.ds_wfc_dns, wfc_dns_edit_.data(), wfc_dns_edit_.size());
    ImGui::SetNextItemWidth(Px(280.0f));
    ImGui::InputTextWithHint("WFC DNS server (IPv4)", "e.g. 178.62.43.212 (optional)", wfc_dns_edit_.data(), wfc_dns_edit_.size());
    wfc_dns_editing_ = ImGui::IsItemActive();
    const bool valid_dns = inds::WfcAccessPoint::ParseDns(wfc_dns_edit_.data()).has_value();
    if (ImGui::IsItemDeactivatedAfterEdit() && valid_dns) {
        settings_.ds_wfc_dns = wfc_dns_edit_.data();
        SaveSettings();
        ShowStatus("Takes effect when the game is restarted");
    }
    HintTooltip("Advertised to the DS by DHCP. Empty uses 10.64.0.1, without an upstream DNS server. "
        "Enter a numeric IPv4 address for your custom WFC service. Host names are never looked up by the emulator.");
    if (!valid_dns) {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(ErrorColor(), "Enter one numeric IPv4 address, or leave empty. This value has not been saved.");
        ImGui::PopTextWrapPos();
    } else if (settings_.ds_wfc_enabled && settings_.ds_wfc_dns.empty()) {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextDisabled("No WFC DNS server set yet. Enter your custom WFC server's IPv4 address or DS connection tests will fail (error 52100).");
        ImGui::PopTextWrapPos();
    }
    ImGui::SeparatorText("Debugging");
    if (ImGui::Checkbox("Show debug console", &settings_.show_console)) {
        if (!options_.hidden) {
            SetConsoleVisible(settings_.show_console);
        }
        SaveSettings();
    }
    HintTooltip("Opens a Windows console for live log output. Off by default unless debugging.");
}


void App::DrawSavesPage() {
    ImGui::SeparatorText("The game's own save");
    ImGui::TextWrapped("What you save inside the game goes to a .sav file next to the ROM. The first time a game saves after it "
                       "starts, the file as it was is put aside as a backup.");
    ImGui::SetNextItemWidth(Px(220.0f));
    ImGui::SliderInt("Backups to keep per game", &settings_.vault_size, core::kMinVaultSize, core::kMaxVaultSize, "%d", ImGuiSliderFlags_AlwaysClamp);
    if (ImGui::IsItemDeactivatedAfterEdit()) {
        core::SetVaultSize(settings_.vault_size);
        SaveSettings();
    }
    ImGui::TextDisabled("With fewer, the oldest ones go the next time that game saves.");
    const std::optional<std::filesystem::path> rom = GameRom();
    ImGui::BeginDisabled(!rom.has_value());
    if (ImGui::Button("Backups of this game...")) {
        OpenVault(*rom);
    }
    ImGui::EndDisabled();
    if (!rom.has_value()) {
        ImGui::TextDisabled("For a game that is not running, right-click it on the start page.");
    }
    ImGui::SeparatorText("Save states");
    ImGui::TextWrapped("A state is a snapshot of the whole console, kept in the states folder next to emuGBDS. It only loads with the same "
                       "ROM, and a later version of emuGBDS may refuse it, so save inside the game as well.");
}


bool App::ScaleCombo(const char* label, int& scale) {
    bool changed = false;
    ImGui::SetNextItemWidth(Px(140.0f));
    if (ImGui::BeginCombo(label, (std::to_string(scale) + "x").c_str())) {
        for (int s = 1; s <= Settings::kMaxScale; ++s) {
            if (ImGui::Selectable((std::to_string(s) + "x").c_str(), scale == s)) {
                scale = s;
                changed = true;
            }
        }
        ImGui::EndCombo();
    }
    return changed;
}


bool App::LayoutCombo(const char* label, DsLayout& current) {
    bool changed = false;
    ImGui::SetNextItemWidth(Px(180.0f));
    if (ImGui::BeginCombo(label, LayoutLabel(current))) {
        for (const DsLayout layout : {DsLayout::Vertical, DsLayout::Horizontal, DsLayout::Hybrid, DsLayout::Single}) {
            if (ImGui::Selectable(LayoutLabel(layout), current == layout)) {
                current = layout;
                changed = true;
            }
        }
        ImGui::EndCombo();
    }
    return changed;
}


void App::DrawVideoPage() {
    ImGui::SeparatorText("Renderer");
    int backend = static_cast<int>(settings_.graphics_backend);
    ImGui::SetNextItemWidth(Px(220.0f));
    if (ImGui::Combo("Graphics backend", &backend, "OpenGL\0Vulkan\0Software\0")) {
        settings_.graphics_backend = static_cast<GraphicsBackend>(backend);
        SaveSettings();
    }
    HintTooltip("Graphics backend changes take effect on next restart.");
#if !EMUGBDS_HAS_VULKAN
    ImGui::TextDisabled("Vulkan support is unavailable in this build.");
#endif
    constexpr const char* automatic = "Auto (prefer dedicated GPU)";
    ImGui::SetNextItemWidth(Px(280.0f));
    if (ImGui::BeginCombo("Graphics device (GPU)", settings_.gpu_device.empty() ? automatic : settings_.gpu_device.c_str())) {
        if (ImGui::Selectable(automatic, settings_.gpu_device.empty())) { settings_.gpu_device.clear(); SaveSettings(); }
        for (const auto& device : gpu_devices_) {
            if (ImGui::Selectable((device.name + " (" + device.type + ")").c_str(), settings_.gpu_device == device.name)) {
                settings_.gpu_device = device.name; SaveSettings();
            }
        }
        ImGui::EndCombo();
    }
    HintTooltip("Device selection applies to Vulkan on next restart.");
    ImGui::PushTextWrapPos(0.0f);
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextDisabled("Active: %s (backend/GPU changes apply on restart)", gpu_name_.c_str());
    ImGui::PopTextWrapPos();
    ImGui::PopTextWrapPos();
    int vsync = static_cast<int>(settings_.vsync);
    ImGui::SetNextItemWidth(Px(220.0f));
    bool video_changed = ImGui::Combo("VSync", &vsync, "Off\0On\0Adaptive\0");
    settings_.vsync = static_cast<VsyncMode>(vsync);

    ImGui::SeparatorText("Filters & 3D Enhancements");
    int filter = static_cast<int>(settings_.video_filter);
    ImGui::SetNextItemWidth(Px(220.0f));
    video_changed |= ImGui::Combo("Video filter", &filter,
        "Nearest\0Bilinear\0Sharp Bilinear\0LCD Grid\0Subpixel LCD\0CRT Scanlines\0Edge Smooth (xBR)\0");
    settings_.video_filter = static_cast<VideoFilter>(filter);
    const VideoFilter shown_filter = InEffect(&GameOverrides::video_filter, settings_.video_filter); // the running game may have its own
    ImGui::BeginDisabled(shown_filter < VideoFilter::LcdGrid || shown_filter > VideoFilter::CrtScanlines);
    ImGui::SetNextItemWidth(Px(220.0f));
    ImGui::SliderInt("Filter intensity", &settings_.filter_strength, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp);
    if (ImGui::IsItemDeactivatedAfterEdit()) {
        video_changed = true;
    }
    ImGui::EndDisabled();
    video_changed |= ImGui::Checkbox("Handheld color correction", &settings_.color_correction);
    video_changed |= ImGui::Checkbox("LCD ghosting (frame blend)", &settings_.lcd_ghosting);
    if (ImGui::Checkbox("Super Game Boy borders & palettes", &settings_.super_game_boy)) {
        SaveSettings();
        ShowStatus("Takes effect when the game is restarted");
    }
    HintTooltip("For Game Boy (.gb) games made for it. Game Boy Color games keep their own colors.");
    int hd = settings_.ds_3d_scale - 1;
    ImGui::SetNextItemWidth(Px(220.0f));
    if (ImGui::Combo("HD 3D resolution", &hd, "1x (native)\0" "2x\0" "3x\0" "4x\0")) {
        settings_.ds_3d_scale = hd + 1;
        video_changed = true;
    }
    video_changed |= ImGui::Checkbox("3D texture smoothing", &settings_.ds_3d_texture_filter);
    if (ImGui::Checkbox("16:9 widescreen 3D (experimental)", &settings_.ds_widescreen)) {
        ResizeWindow();
        video_changed = true;
    }
    HintTooltip("Widens perspective 3D FOV to 16:9. Best for 3D games with Sharp Bilinear; 2D layers stretch horizontally.");
    video_changed |= ImGui::Checkbox("Custom 3D texture packs", &settings_.ds_custom_textures);
    HintTooltip("Shows your own PNG or BMP pictures in place of a DS game's 3D textures, from textures\\<game code> next to emugbds.exe. "
        "docs/TEXTURE_PACKS.md in the source code explains how to make them.");
    video_changed |= ImGui::Checkbox("Dump 3D textures", &settings_.ds_dump_textures);
    HintTooltip("Writes each 3D texture a DS game shows, once, as a PNG to textures\\<game code>\\dump. For making texture packs: "
        "switch it off again afterwards, as it takes disk space.");
    if (video_changed) { ApplyDsVideo(); SaveSettings(); }

    ImGui::SeparatorText("Window & DS Layout");
    bool changed = ScaleCombo("GB / GBC window size", settings_.gb_scale);
    changed |= ScaleCombo("GBA window size", settings_.gba_scale);
    changed |= ScaleCombo("DS window size", settings_.ds_scale);
    changed |= LayoutCombo("DS screens", settings_.ds_layout);
    int rotation = settings_.ds_rotation / 90;
    ImGui::SetNextItemWidth(Px(220.0f));
    if (ImGui::Combo("DS rotation", &rotation, "0 degrees\0" "90 degrees clockwise\0" "180 degrees\0" "270 degrees clockwise\0")) {
        settings_.ds_rotation = rotation * 90;
        changed = true;
        ApplyDsVideo();
    }
    if (changed) {
        ResizeWindow();
        SaveSettings();
    }
    const GameOverrides game = Overrides();
    NoteOverride(game.scale || game.ds_layout);
    if (ImGui::Checkbox("Swap the DS screens", &settings_.ds_swap)) {
        SaveSettings();
    }
    ImGui::SetNextItemWidth(Px(220.0f));
    ImGui::SliderInt("Gap between the DS screens", &settings_.ds_gap, 0, Settings::kMaxDsGap, "%d pixels", ImGuiSliderFlags_AlwaysClamp);
    HintTooltip("Some games draw across the hinge; about 90 pixels lines them up.");
    if (ImGui::IsItemDeactivatedAfterEdit()) {
        ResizeWindow();
        SaveSettings();
    }
    if (ImGui::Checkbox("Whole-number scaling", &settings_.integer_scaling)) {
        SaveSettings();
    }
    HintTooltip("Every pixel the same size, with a border where the window does not fit.");

    ImGui::SeparatorText("Display & Overlay");
    bool fullscreen = fullscreen_;
    if (ImGui::Checkbox("Fullscreen", &fullscreen)) {
        ToggleFullscreen();
    }
    HintTooltip("In fullscreen the menu appears when the pointer reaches the top edge.");
    if (ImGui::Checkbox("Show the speed over the picture", &settings_.show_fps)) {
        SaveSettings();
    }
    HintTooltip("Shown in fullscreen or when the status bar is hidden.");
    ImGui::BeginDisabled(!settings_.show_fps);
    if (ImGui::Checkbox("With frame times and sound gaps", &settings_.show_frame_times)) {
        SaveSettings();
    }
    HintTooltip("Long frames look like stutter; sound gaps are heard as crackle.");
    ImGui::EndDisabled();
}


void App::DrawSoundPage() {
    ImGui::SetNextItemWidth(Px(220.0f));
    ImGui::SliderInt("Volume", &settings_.volume, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp);
    bool changed = ImGui::IsItemDeactivatedAfterEdit();
    changed |= ImGui::Checkbox("Mute", &settings_.muted);
    if (changed) {
        SaveSettings();
    }
    const GameOverrides game = Overrides();
    NoteOverride(game.volume || game.muted);
}


void App::DrawControlsPage() {
    ImGui::TextWrapped("Click a key or gamepad button, then press the new one (Esc cancels).");
    if (pad_ == nullptr) {
        ImGui::TextDisabled("No gamepad connected");
    } else {
        const char* name = SDL_GetGamepadName(pad_);
        ImGui::TextDisabled("Playing with: %s", name != nullptr ? name : "gamepad");
        if (pads_.size() > 1u) {
            ImGui::TextDisabled("%d are connected. Press a button on another one to play with it.", static_cast<int>(pads_.size()));
        }
    }
    const GameOverrides game = Overrides();
    NoteOverride(game.keys || game.pad);
    DrawProfiles();
    DrawBindings(settings_.keys, settings_.pad, false);
    if (ImGui::Button("Restore defaults")) {
        settings_.keys = Settings{}.keys;
        settings_.pad = Settings{}.pad;
        RebuildBindings();
        SaveSettings();
    }
    ImGui::SeparatorText("Sunlight");
    DrawSunlight();
    ImGui::TextWrapped("For the Boktai games, whose cartridge has a light sensor. Leave it at Dark until the game has set up its sensor. "
                       "It is in the Game menu too while one of them runs.");
    DrawHotkeys();
}


// The table below edits the controls in use; a profile only changes when it is saved again.
void App::DrawProfiles() {
    const auto active = settings_.profiles.find(settings_.profile);
    const bool named = active != settings_.profiles.end();
    const Settings defaults;
    const auto apply = [this](const std::string& name, const Bindings& keys, const Bindings& pad) {
        StopCapturing();
        settings_.profile = name;
        settings_.keys = keys;
        settings_.pad = pad;
        RebuildBindings();
        SaveSettings();
    };
    const bool changed = settings_.keys != (named ? active->second.keys : defaults.keys) ||
        settings_.pad != (named ? active->second.pad : defaults.pad);
    const std::string shown = (named ? active->first : std::string("Default")) + (changed ? " (changed)" : "");
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Profile");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(Px(200.0f));
    if (ImGui::BeginCombo("##profile", shown.c_str())) {
        if (ImGui::Selectable("Default", !named)) {
            apply({}, defaults.keys, defaults.pad);
        }
        for (const auto& [name, saved] : settings_.profiles) {
            if (ImGui::Selectable(name.c_str(), name == settings_.profile)) {
                apply(name, saved.keys, saved.pad);
            }
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    if (ImGui::Button("Save as...")) {
        StopCapturing();
        CopyToBuffer(settings_.profile, profile_name_.data(), profile_name_.size());
        ImGui::OpenPopup("##save_profile");
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(!named);
    if (ImGui::Button("Delete##profile")) { // the controls in use stay as they are
        settings_.profiles.erase(settings_.profile);
        settings_.profile.clear();
        SaveSettings();
    }
    ImGui::EndDisabled();
    if (ImGui::BeginPopup("##save_profile")) {
        if (ImGui::IsWindowAppearing()) {
            ImGui::SetKeyboardFocusHere();
        }
        ImGui::SetNextItemWidth(Px(200.0f));
        bool confirmed = ImGui::InputTextWithHint("##profile_name", "Profile name", profile_name_.data(), profile_name_.size(),
            ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
        const std::string name = CleanProfileName(profile_name_.data());
        ImGui::SameLine();
        ImGui::BeginDisabled(name.empty());
        confirmed |= ImGui::Button(settings_.profiles.count(name) != 0u ? "Replace###save_profile" : "Save###save_profile");
        ImGui::EndDisabled();
        if (confirmed && !name.empty()) {
            settings_.profiles[name] = {settings_.keys, settings_.pad};
            settings_.profile = name;
            SaveSettings();
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}


void App::DrawSunlight() {
    ImGui::SetNextItemWidth(Px(220.0f));
    ImGui::SliderInt("Sunlight", &settings_.sunlight, 0, 100, settings_.sunlight == 0 ? "Dark" : "%d%%", ImGuiSliderFlags_AlwaysClamp);
    if (ImGui::IsItemDeactivatedAfterEdit()) {
        SaveSettings();
    }
}


void App::DrawHotkeys() {
    ImGui::SeparatorText("Shortcuts");
    ImGui::TextWrapped("Click one, then press the new key, with Ctrl, Alt or Shift if you like. Esc cancels, Delete leaves it without a key.");
    if (ImGui::BeginTable("hotkeys", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV)) {
        for (size_t i = 0; i < kHotkeyCount; ++i) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(kHotkeys[i].label);
            ImGui::TableNextColumn();
            const bool capturing = capture_hotkey_ == static_cast<int>(i);
            const std::string name = capturing ? "Press a key..." : settings_.hotkeys[i].empty() ? "None" : settings_.hotkeys[i];
            if (ImGui::Button((name + "###hotkey" + kHotkeys[i].key).c_str(), ImVec2(-1.0f, 0.0f))) {
                StopCapturing();
                capture_hotkey_ = static_cast<int>(i);
            }
        }
        ImGui::EndTable();
    }
    if (ImGui::Button("Restore default shortcuts")) {
        settings_.hotkeys = DefaultHotkeys();
        RebuildBindings();
        SaveSettings();
    }
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextDisabled("Esc closes what is open, then leaves fullscreen, then the program.\nLeft stick = D-pad   Right trigger = fast-forward   Mouse = DS touch screen\n"
                        "WarioWare: Twisted! and the tilt games: right stick, or hold the mouse button and move away from the middle.");
    ImGui::PopTextWrapPos();
}


void App::DrawBindings(Bindings& keys, Bindings& pad, bool for_game) {
    std::vector<BindingAction> keyboard, gamepad;
    for (size_t i = 0; i < kButtonCount; ++i) {
        const auto key = SDL_GetScancodeFromName(keys[i].c_str());
        const auto button = SDL_GetGamepadButtonFromString(pad[i].c_str());
        if (key != SDL_SCANCODE_UNKNOWN) keyboard.push_back({key, std::nullopt, Settings::kButtonNames[i], keys[i]});
        if (button != SDL_GAMEPAD_BUTTON_INVALID) gamepad.push_back({button, std::nullopt, Settings::kButtonNames[i], pad[i]});
    }
    for (size_t i = 0; i < kHotkeyCount; ++i) {
        const auto chord = ParseChord(settings_.hotkeys[i]);
        if (chord.key != SDL_SCANCODE_UNKNOWN) {
            keyboard.push_back({chord.key, chord.modifiers, kHotkeys[i].label, settings_.hotkeys[i]});
        }
    }
    const auto warn = [](const char* device, const std::vector<BindingAction>& actions) {
        for (const auto& [first, second] : FindBindingConflicts(actions)) {
            const auto& a = actions[first];
            const auto& b = actions[second];
            ImGui::TextWrapped("%s binding conflict (%s): %s and %s", device, b.name.c_str(), a.label, b.label);
        }
    };
    warn("Keyboard", keyboard);
    warn("Gamepad", gamepad);

    if (!ImGui::BeginTable("keys", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV)) {
        return;
    }
    ImGui::TableSetupColumn("Button");
    ImGui::TableSetupColumn("Keyboard");
    ImGui::TableSetupColumn("Gamepad");
    ImGui::TableHeadersRow();
    for (size_t i = 0; i < Settings::kButtonCount; ++i) {
        const auto cell = [&](const char* id, const std::string& name, const char* prompt, int& capture) {
            ImGui::TableNextColumn();
            const bool capturing = capture == static_cast<int>(i);
            const std::string label = (capturing ? std::string(prompt) : name) + "###" + id + Settings::kButtonNames[i];
            if (ImGui::Button(label.c_str(), ImVec2(-1.0f, 0.0f))) {
                StopCapturing();
                capture = static_cast<int>(i);
                capture_for_game_ = for_game;
            }
        };
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(i == 12u ? "Mic (blow)" : Settings::kButtonNames[i]);
        cell("key", keys[i], "Press a key...", capture_button_);
        cell("pad", pad[i], "Press a button...", capture_pad_button_);
    }
    ImGui::EndTable();
}


void App::DrawDsPage() {
    ImGui::SeparatorText("Hardware & Peripherals");
    int accessory = static_cast<int>(settings_.slot2_accessory);
    ImGui::SetNextItemWidth(Px(260.0f));
    if (ImGui::Combo("Slot-2 accessory", &accessory,
            "Auto\0None\0Rumble Pak\0Memory Expansion Pak (8 MiB)\0Guitar Grip (keys 1-4)\0Taito Paddle Controller\0DS Motion Pak\0Easy Piano (keys A to K)\0Slide Controller\0")) {
        settings_.slot2_accessory = static_cast<Slot2Accessory>(accessory);
        SaveSettings();
        ShowStatus("Takes effect when the game is restarted");
    }
    HintTooltip("Auto keeps an inserted GBA cartridge, otherwise offers a Rumble Pak. Explicit accessories replace the GBA cartridge. DSi has no Slot-2.\n"
        "Turn the paddle with the mouse wheel, a horizontal left-button drag, or Q/E. Move the mouse to use the Slide Controller.\n"
        "The piano is A S D F G H J K with W E T Y U as black keys; they are not DS buttons while it is in.");
    if (ImGui::Checkbox("Use PC webcam for DSi Camera", &settings_.use_webcam)) {
        webcam_failed_ = false;
        SaveSettings();
    }
    HintTooltip("Off by default (uses a built-in color-bar test pattern). Only active in DSi mode.");
    if (ImGui::Checkbox("Use the PC microphone", &settings_.use_microphone)) {
        mic_failed_ = false; // try again
        SaveSettings();
    }
    if (ImGui::Checkbox("Start .gba files from the DS menu (Slot-2)", &settings_.gba_via_ds_firmware)) {
        SaveSettings();
    }
    HintTooltip("Needs the DS BIOS and firmware; pick \"Start GBA game\" there.");
    ImGui::SeparatorText("Nintendo DSi (experimental)");
    if (ImGui::Checkbox("Run DS games in Nintendo DSi mode", &settings_.prefer_dsi_mode)) {
        SaveSettings();
    }
    HintTooltip("Uses your DSi BIOS, firmware and NAND from Settings > BIOS files when available. Your original NAND image is opened read-only and never modified.");
    ImGui::SeparatorText("Virtual SD card");
    if (ImGui::Checkbox("DLDI homebrew SD card patching", &settings_.dldi_enabled)) {
        SaveSettings();
        ShowStatus("Takes effect when the game is restarted");
    }
    HintTooltip("Use a temporary FAT32 card with DLDI-compatible DS homebrew. Selecting an image below also enables DLDI patching in DS mode.");
    if (ImGui::Checkbox("Enable virtual DSi SD card", &settings_.dsi_sd_card)) {
        SaveSettings();
        ShowStatus("Takes effect when the game is restarted");
    }
    if (!sd_path_editing_) CopyToBuffer(settings_.dsi_sd_image, sd_path_edit_.data(), sd_path_edit_.size());
    ImGui::SetNextItemWidth(-Px(90.0f));
    ImGui::InputTextWithHint("##dsi_sd_image", "Optional SD image (.img / .bin)", sd_path_edit_.data(), sd_path_edit_.size());
    HintTooltip("Leave empty for a temporary 64 MiB FAT32 card. SD writes stay in memory and save states; the image file only changes with the option below. Changes apply on restart.");
    sd_path_editing_ = ImGui::IsItemActive();
    if (ImGui::IsItemDeactivatedAfterEdit()) {
        settings_.dsi_sd_image = sd_path_edit_.data(); SaveSettings();
    }
    ImGui::SameLine();
    if (ImGui::Button("Browse...##dsi_sd")) {
        OpenFilePicker(Browse::DsiSd, "Virtual SD card image", std::filesystem::u8path(settings_.dsi_sd_image).parent_path(),
            {{"SD card images", "*.img;*.bin"}, {"All files", "*.*"}}, {".img", ".bin"});
    }
    ImGui::BeginDisabled(settings_.dsi_sd_image.empty());
    if (ImGui::Checkbox("Save writes back to SD image", &settings_.dsi_sd_write_back)) {
        SaveSettings();
        ShowStatus("Takes effect when the game is restarted");
    }
    ImGui::EndDisabled();
    HintTooltip("Off by default. Changes the image file above when the game is closed or restarted. "
        "Keep a copy of a card you care about: save states made before its contents changed can no longer be loaded. The NAND is never written.");
    if (ImGui::Button("Create blank 64 MiB SD image...")) {
        CreateSdImage();
    }
    HintTooltip("Makes a new FAT32 card in the dsi-sd folder next to emugbds.exe and selects it.");
    ImGui::SeparatorText("Save chip");
    const std::optional<std::filesystem::path> save = DsSavePath();
    if (!save.has_value()) {
        ImGui::TextDisabled("Start a DS game to see or replace its save chip.");
        return;
    }
    ImGui::TextWrapped("Save file: %s", save->u8string().c_str());
    std::error_code error;
    const bool exists = std::filesystem::exists(*save, error);
    if (exists) {
        const uintmax_t size = std::filesystem::file_size(*save, error);
        const char* name = "unknown size";
        for (const SaveChip& chip : kSaveChips) {
            if (chip.size == size) {
                name = chip.name;
            }
        }
        ImGui::Text("Chip: %s (%llu bytes)", name, static_cast<unsigned long long>(size));
    } else {
        ImGui::TextWrapped("Chip: not known yet. It is detected from the game's first save, "
                           "which can guess wrong; picking it here avoids that.");
    }
    ImGui::SetNextItemWidth(Px(160.0f));
    if (ImGui::BeginCombo("##chip", kSaveChips[static_cast<size_t>(save_chip_choice_)].name)) {
        for (int i = 0; i < static_cast<int>(kSaveChips.size()); ++i) {
            if (ImGui::Selectable(kSaveChips[static_cast<size_t>(i)].name, save_chip_choice_ == i)) {
                save_chip_choice_ = i;
            }
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    if (ImGui::Button(exists ? "Replace with a blank chip..." : "Create blank save...")) {
        confirm_save_chip_ = true;
        confirm_save_path_ = *save;
    }
}


void App::CreateSdImage() {
    inds::DsiSdCard card; // blank and formatted
    std::vector<uint8_t> bytes(size_t{card.sector_count()} * 512u);
    const std::filesystem::path path = NewOutputFile("dsi-sd", "card", ".img");
    std::string error;
    if (!card.ReadSectors(0u, card.sector_count(), bytes.data()) || !core::WriteFileReplacing(path, bytes, error)) {
        ShowError("Could not create the SD image. " + error);
        return;
    }
    settings_.dsi_sd_image = path.u8string();
    SaveSettings();
    ShowStatus("Created " + ShortPath(path) + (settings_.dsi_sd_write_back ? "" : "; tick the option above it to keep what games write"));
}


void App::DrawBiosPage() {
    ImGui::TextWrapped("Leave a path empty to use the file under bios/ in the working folder or next to the app. "
                       "Changes apply the next time a game starts.");
    if (bios_stale_) {
        RefreshBios();
    }
    if (ds_menu_missing_.empty()) {
        ImGui::TextDisabled("The DS menu has the three files it needs.");
    } else {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextDisabled("DS games run without files. The DS menu still needs: %s.", ds_menu_missing_.c_str());
        ImGui::PopTextWrapPos();
    }
    if (dsi_missing_.empty()) {
        ImGui::TextDisabled("Nintendo DSi mode has all four system files ready (NAND is read-only).");
    } else {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextDisabled("Nintendo DSi mode is optional and needs: %s.", dsi_missing_.c_str());
        ImGui::PopTextWrapPos();
    }
    ImGui::Spacing();
    for (int i = 0; i < static_cast<int>(kBiosNames.size()); ++i) {
        if (i == 6) {
            ImGui::SeparatorText("Nintendo DSi (optional, read-only)");
        }
        ImGui::PushID(i);
        ImGui::TextUnformatted(kBiosNames[static_cast<size_t>(i)]);
        ImGui::SetNextItemWidth(-Px(90.0f));
        auto& buffer = path_edit_[static_cast<size_t>(i)];
        ImGui::InputText("##path", buffer.data(), buffer.size());
        if (ImGui::IsItemDeactivatedAfterEdit()) {
            *PathSetting(i) = buffer.data();
            bios_stale_ = true;
            SaveSettings();
        }
        ImGui::SameLine();
        if (ImGui::Button("Browse...")) {
            const std::filesystem::path current = std::filesystem::u8path(*PathSetting(i));
            OpenFilePicker(
                static_cast<Browse>(static_cast<int>(Browse::GbaBios) + i),
                kBiosNames[static_cast<size_t>(i)],
                current.empty() ? std::filesystem::path{} : current.parent_path(),
                {
                    {"BIOS, firmware and NAND images", "*.bin;*.rom;*.nand"},
                    {"All files", "*.*"},
                },
                {});
        }
        const BiosView& view = bios_[static_cast<size_t>(i)];
        ImGui::PushStyleColor(ImGuiCol_Text, view.bad ? ErrorColor() : ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        ImGui::TextWrapped("%s", view.text.c_str());
        ImGui::PopStyleColor();
        ImGui::Spacing();
        ImGui::PopID();
    }
}


// Each group is either the game's own (ticked) or follows the settings for all games.
void App::DrawGamePage() {
    const GameOverrides before = Overrides();
    GameOverrides game = before;
    const bool ds = ShowingDs();
    bool changed = false;
    ImGui::TextWrapped("%s", GameName().c_str());
    ImGui::TextDisabled("Tick what this game should do differently.");
    ImGui::Spacing();

    const auto own = [&](const char* label, bool on) {
        const bool clicked = ImGui::Checkbox(label, &on);
        changed |= clicked;
        return clicked;
    };
    if (own("Window size", game.scale.has_value())) {
        game.scale = game.scale ? std::nullopt : std::optional<int>(ds ? settings_.ds_scale : ShowingGb() ? settings_.gb_scale : settings_.gba_scale);
    }
    ImGui::Indent();
    if (game.scale) {
        changed |= ScaleCombo("##own_scale", *game.scale);
    } else {
        ImGui::TextDisabled("%dx, as for all games", ds ? settings_.ds_scale : ShowingGb() ? settings_.gb_scale : settings_.gba_scale);
    }
    ImGui::Unindent();
    if (ds) {
        if (own("DS screens", game.ds_layout.has_value())) {
            game.ds_layout = game.ds_layout ? std::nullopt : std::optional<DsLayout>(settings_.ds_layout);
        }
        ImGui::Indent();
        if (game.ds_layout) {
            changed |= LayoutCombo("##own_layout", *game.ds_layout);
        } else {
            ImGui::TextDisabled("%s, as for all games", LayoutLabel(settings_.ds_layout));
        }
        ImGui::Unindent();
    }
    const auto own_bool = [&](const char* label, const char* control, std::optional<bool>& value, bool fallback) {
        if (own(label, value.has_value())) value = value ? std::nullopt : std::optional<bool>(fallback);
        if (value) { ImGui::Indent(); changed |= ImGui::Checkbox(control, &*value); ImGui::Unindent(); }
    };
    if (own("Video filter override", game.video_filter.has_value()))
        game.video_filter = game.video_filter ? std::nullopt : std::optional<VideoFilter>(settings_.video_filter);
    if (game.video_filter) {
        int filter = static_cast<int>(*game.video_filter);
        changed |= ImGui::Combo("Video filter##game", &filter, "Nearest\0Bilinear\0Sharp Bilinear\0LCD Grid\0Subpixel LCD\0CRT Scanlines\0Edge Smooth (xBR)\0");
        game.video_filter = static_cast<VideoFilter>(filter);
    }
    own_bool("Color correction override", "Handheld color correction##game", game.color_correction, settings_.color_correction);
    own_bool("LCD ghosting override", "LCD ghosting##game", game.lcd_ghosting, settings_.lcd_ghosting);
    if (ds) {
        if (own("HD 3D resolution override", game.ds_3d_scale.has_value()))
            game.ds_3d_scale = game.ds_3d_scale ? std::nullopt : std::optional<int>(settings_.ds_3d_scale);
        if (game.ds_3d_scale) {
            int hd = *game.ds_3d_scale - 1;
            changed |= ImGui::Combo("HD 3D resolution##game", &hd, "1x (native)\0" "2x\0" "3x\0" "4x\0");
            game.ds_3d_scale = hd + 1;
        }
        own_bool("3D texture smoothing override", "3D texture smoothing##game", game.ds_3d_texture_filter, settings_.ds_3d_texture_filter);
        own_bool("16:9 widescreen 3D override", "16:9 widescreen 3D##game", game.ds_widescreen, settings_.ds_widescreen);
        own_bool("Custom 3D texture packs override", "Custom 3D texture packs##game", game.ds_custom_textures, settings_.ds_custom_textures);
        if (own("DS rotation override", game.ds_rotation.has_value()))
            game.ds_rotation = game.ds_rotation ? std::nullopt : std::optional<int>(settings_.ds_rotation);
        if (game.ds_rotation) {
            int rotation = *game.ds_rotation / 90;
            changed |= ImGui::Combo("DS rotation##game", &rotation, "0 degrees\0" "90 degrees clockwise\0" "180 degrees\0" "270 degrees clockwise\0");
            game.ds_rotation = rotation * 90;
        }
    }
    if (own("Sound", game.volume || game.muted)) {
        const bool on = !(game.volume || game.muted);
        game.volume = on ? std::optional<int>(settings_.volume) : std::nullopt;
        game.muted = on ? std::optional<bool>(settings_.muted) : std::nullopt;
    }
    bool dragging = false;
    ImGui::Indent();
    if (game.volume || game.muted) {
        int volume = game.volume.value_or(settings_.volume);
        bool muted = game.muted.value_or(settings_.muted);
        ImGui::SetNextItemWidth(Px(220.0f));
        if (ImGui::SliderInt("Volume", &volume, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) {
            game.volume = volume;
            dragging = true; // heard at once, written when the slider is let go
        }
        changed |= ImGui::IsItemDeactivatedAfterEdit();
        ImGui::SameLine();
        if (ImGui::Checkbox("Mute", &muted)) {
            game.muted = muted;
            changed = true;
        }
    } else {
        ImGui::TextDisabled("%d%%%s, as for all games", settings_.volume, settings_.muted ? " (muted)" : "");
    }
    ImGui::Unindent();
    if (own("Controls", game.keys || game.pad)) {
        const bool on = !(game.keys || game.pad);
        game.keys = on ? std::optional<Bindings>(settings_.keys) : std::nullopt;
        game.pad = on ? std::optional<Bindings>(settings_.pad) : std::nullopt;
        StopCapturing();
    }
    if (game.keys || game.pad) {
        Bindings keys = game.keys.value_or(settings_.keys); // the capture writes to the settings, not here
        Bindings pad = game.pad.value_or(settings_.pad);
        DrawBindings(keys, pad, true);
    } else {
        ImGui::Indent();
        ImGui::TextDisabled("As for all games");
        ImGui::Unindent();
    }
    ImGui::Spacing();
    ImGui::BeginDisabled(before.empty());
    if (ImGui::Button("Use the settings for all games")) {
        game = {};
        changed = true;
    }
    ImGui::EndDisabled();

    if (!changed && !dragging) {
        return;
    }
    if (game.empty()) {
        settings_.games.erase(game_key_);
    } else {
        settings_.games[game_key_] = game;
    }
    if (changed) {
        if (game.keys != before.keys || game.pad != before.pad) {
            RebuildBindings();
        }
        if (game.scale != before.scale || game.ds_layout != before.ds_layout || game.ds_rotation != before.ds_rotation ||
            game.ds_widescreen != before.ds_widescreen) {
            ResizeWindow();
        }
        ApplyDsVideo();
        SaveSettings();
    }
}

} // namespace emugbds::frontend
