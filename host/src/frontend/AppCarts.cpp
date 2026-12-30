#include "AppWindow.h"

#include "emugbds/boot/BootPolicy.h"
#include "emugbds/gba/GbaCartridgeHeader.h"
#include "emugbds/ingba/Backup.h"
#include "emugbds/nds/NdsCartridgeHeader.h"

namespace emugbds::frontend {

std::optional<std::filesystem::path> App::RememberedSlot2(const std::filesystem::path& nds) const {
    const auto slot2 = settings_.slot2_carts.find(AbsoluteKey(nds));
    return slot2 == settings_.slot2_carts.end() ? std::nullopt : std::optional(std::filesystem::u8path(slot2->second));
}


void App::RememberSlot2() {
    if (!carts_[0] || (carts_[1] && !boot::CheckSlot2(carts_[0], *carts_[1]).empty())) {
        return; // only a pair the DS can start with
    }
    if (carts_[1]) {
        settings_.slot2_carts[AbsoluteKey(*carts_[0])] = AbsoluteKey(*carts_[1]);
    } else {
        settings_.slot2_carts.erase(AbsoluteKey(*carts_[0]));
    }
    SaveSettings();
}


void App::SetSlot(int slot, const std::optional<std::filesystem::path>& rom) {
    if (rom) {
        const bool nds = slot == 1;
        if (Lower(rom->extension().u8string()) != (nds ? ".nds" : ".gba")) {
            ShowError(rom->filename().u8string() + (nds ? " does not fit into Slot-1, which takes DS games (.nds)."
                                                        : " does not fit into Slot-2, which takes GBA games (.gba)."));
            return;
        }
        if (const boot::RomCheck check = boot::CheckRom(*rom, nds); !check.error.empty()) {
            ShowError(check.error);
            return;
        }
    }
    carts_stale_ = true;
    const std::optional<std::filesystem::path> before = std::exchange(carts_[slot == 1 ? 0 : 1], rom);
    if (slot == 2) {
        RememberSlot2();
    } else if (rom && before != rom) {
        const std::optional<std::filesystem::path> own = RememberedSlot2(*rom);
        if (own || before) {
            carts_[1] = own; // the one that was in there belongs to the other DS game
        }
    }
}


void App::StartDs(bool menu) {
    runtime::BootConfig config;
    config.mode_hint = core::ModeHint::DS;
    config.nds_rom_path = carts_[0];
    config.slot2_rom_path = carts_[1];
    if (menu) {
        config.ds_boot_mode = core::DsBootMode::DsFirmware;
        config.ds_menu = true;
    }
    const std::vector<std::string> problems = ResolvePaths(config);
    Boot(config, menu ? std::vector<std::string>{} : problems); // for the menu, Boot says which files are missing
    if (carts_[1] && DsSession() && session_->config().nds_rom_path == carts_[0] && session_->config().slot2_rom_path == carts_[1]) {
        RememberSlot2();
    }
}


void App::OpenCarts() {
    show_carts_ = true;
    carts_stale_ = true;
}


void App::RefreshCarts() {
    carts_stale_ = false;
    cart_views_ = {};
    for (size_t i = 0; i < carts_.size(); ++i) {
        if (!carts_[i]) {
            continue;
        }
        const std::filesystem::path& rom = *carts_[i];
        CartView& view = cart_views_[i];
        std::error_code error;
        if (!std::filesystem::is_regular_file(rom, error)) {
            view.error = "Cannot find " + rom.u8string() + ". It may have been moved, or its drive is not connected.";
            continue;
        }
        const boot::RomCheck check = boot::CheckRom(rom, i == 0u);
        view.error = !check.error.empty() || i == 0u ? check.error : boot::CheckSlot2(carts_[0], rom);
        view.warning = check.warning;
        const bool same_save = carts_[0] && carts_[1] && core::SameSave(*carts_[0], *carts_[1]); // Slot-2's error says it
        if (const std::string shared = boot::SharedSaveWarning(rom); !same_save && view.error.empty() && !shared.empty()) {
            view.warning += (view.warning.empty() ? "" : "\n") + shared;
        }
        if (!check.error.empty()) {
            continue;
        }
        std::string ignored;
        const std::filesystem::path save = std::filesystem::path(rom).replace_extension(".sav");
        view.save = std::filesystem::exists(save, error) ? "Save: " + save.filename().u8string() : "No save yet";
        if (i == 0u) {
            nds::NdsCartridgeHeaderInfo header;
            nds::InspectNdsCartridgeHeader(rom, header, ignored);
            view.title = header.title + "  " + header.game_code;
            continue;
        }
        gba::GbaCartridgeHeaderInfo header;
        gba::InspectGbaCartridgeHeader(rom, header, ignored);
        view.title = header.title + "  " + header.game_code;
        core::RomImage image;
        if (image.Load(rom, ignored) && ingba::Backup::Detect(image) == ingba::BackupType::Eeprom) {
            view.save += " (EEPROM: DS games cannot read it)"; // that chip is not wired up in the DS slot
        }
    }
}


void App::DrawCart(int slot) {
    const size_t index = slot == 1 ? 0u : 1u;
    const std::optional<std::filesystem::path>& rom = carts_[index];
    const CartView& view = cart_views_[index];
    const StartColors colors = GetStartColors(light_);
    const ImVec4 grey = ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);
    const PixelArt& art = slot == 1 ? kDsCard : kGbaCartridge;
    const float em = ImGui::GetFontSize();
    const float pixel = std::max(2.0f, std::floor(em / 3.0f));

    ImGui::PushID(slot);
    ImGui::AlignTextToFramePadding(); // or the table moves the second column down to the first one's buttons
    ImGui::TextDisabled(slot == 1 ? "Slot-1: DS card" : "Slot-2: GBA cartridge");
    const ImVec2 at = ImGui::GetCursorScreenPos();
    DrawPixels(ImGui::GetWindowDrawList(), art, ImVec2(at.x, at.y + 0.2f * em), pixel,
        !rom || !view.error.empty() ? grey : slot == 1 ? colors.cyan : colors.lavender, !rom || !view.error.empty() ? grey : colors.rose);
    ImGui::Dummy(ImVec2(pixel * PixelWidth(kGbaCartridge), pixel * PixelHeight(kGbaCartridge) + 0.4f * em)); // the wider one, so both texts line up
    ImGui::SameLine();
    ImGui::BeginGroup();
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextUnformatted(rom ? rom->stem().u8string().c_str() : "Empty");
    if (rom) {
        ImGui::TextDisabled("%s", view.title.c_str());
        ImGui::TextDisabled("%s", view.save.c_str());
    }
    ImGui::PopTextWrapPos();
    ImGui::EndGroup();
    if (rom) {
        ImGui::SetItemTooltip("%s", rom->u8string().c_str());
    }
    if (ImGui::Button((std::string(rom ? "Change..." : "Insert...") + "###insert" + std::to_string(slot)).c_str())) {
        const bool ds_slot = slot == 1;
        OpenFilePicker(
            ds_slot ? Browse::Slot1 : Browse::Slot2,
            ds_slot ? "Insert DS card" : "Insert GBA cartridge",
            rom ? rom->parent_path() : std::filesystem::u8path(settings_.last_directory),
            {
                {ds_slot ? "Nintendo DS ROMs" : "Game Boy Advance ROMs", ds_slot ? "*.nds" : "*.gba"},
                {"All files", "*.*"},
            },
            {ds_slot ? ".nds" : ".gba"});
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(!rom);
    const bool eject = ImGui::Button(("Eject###eject" + std::to_string(slot)).c_str());
    ImGui::EndDisabled();
    ImGui::PushTextWrapPos(0.0f);
    if (!view.error.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ErrorColor());
        ImGui::TextUnformatted(view.error.c_str());
        ImGui::PopStyleColor();
    }
    if (!view.warning.empty()) {
        ImGui::TextUnformatted(view.warning.c_str());
    }
    if (slot == 2 && rom && carts_[0] && RememberedSlot2(*carts_[0]) == std::filesystem::u8path(AbsoluteKey(*rom))) {
        ImGui::TextDisabled("Goes in by itself whenever you open %s.", carts_[0]->stem().u8string().c_str());
    }
    ImGui::PopTextWrapPos();
    ImGui::PopID();
    if (eject) {
        SetSlot(slot, std::nullopt); // `rom` is empty from here on
    }
}


void App::DrawCartsWindow() {
    if (!show_carts_) {
        return;
    }
    if (carts_stale_) {
        RefreshCarts();
    }
    if (!BeginDialog("Cartridge slots", &show_carts_, ImVec2(640.0f, 330.0f))) {
        ImGui::End();
        return;
    }
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextDisabled("Some DS games look for a GBA cartridge, and the DS menu starts either one. Each game keeps its own save.");
    ImGui::PopTextWrapPos();
    ImGui::Spacing();
    if (ImGui::BeginTable("carts", 2, ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_BordersInnerV)) {
        for (int slot = 1; slot <= 2; ++slot) {
            ImGui::TableNextColumn();
            DrawCart(slot);
        }
        ImGui::EndTable();
    }
    if (carts_stale_) { // one was ejected just now
        RefreshCarts();
    }
    ImGui::Separator();
    if (session_) {
        const runtime::BootConfig& running = session_->config();
        const bool other = DsSession() && (running.nds_rom_path != carts_[0] || running.slot2_rom_path != carts_[1]);
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextUnformatted(other ? "The running DS still has its old cartridges. Starting below ends it and uses these."
                                     : "Starting below ends the running game. Save in it first.");
        ImGui::PopTextWrapPos();
    }
    const bool slot1 = carts_[0] && cart_views_[0].error.empty();
    const bool slot2 = cart_views_[1].error.empty(); // empty is fine too
    ImGui::BeginDisabled(!slot1 || !slot2);
    const bool play_ds = PrimaryButton("Play DS game");
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(!carts_[1] || !slot2);
    const bool play_gba = ImGui::Button("Play GBA game");
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled((carts_[0] && !slot1) || !slot2);
    const bool menu = ImGui::Button("Start DS menu");
    ImGui::EndDisabled();
    ImGui::SetItemTooltip("Needs the BIOS and firmware files of a DS");
    ImGui::End();
    if (play_ds || menu) {
        StartDs(menu);
    } else if (play_gba) {
        OpenRom(std::filesystem::path(*carts_[1])); // a copy: starting may change the slots
    } else {
        return;
    }
    show_carts_ = error_popup_; // out of the way once it runs
}

} // namespace emugbds::frontend
