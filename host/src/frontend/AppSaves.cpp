#include "AppWindow.h"
#include "emugbds/core/StateStream.h"

#include <ctime>

namespace emugbds::frontend {

// states/<game>-<hash of the ROM's full path>.state: ROMs with the same name in different folders
// get different files.
std::filesystem::path App::StatePath() const {
    std::string key = GameName();
    if (session_) {
        runtime::BootConfig config = session_->config();
        if (DsSession() && session_->kernel().active_mode() == core::EmuMode::GBA) { // the states it has when started by itself
            config.nds_rom_path.reset();
        }
        for (const auto* rom : {&config.nds_rom_path, &config.gba_rom_path, &config.slot2_rom_path, &config.gb_rom_path}) {
            if (rom->has_value()) {
                key += "|" + AbsoluteKey(rom->value());
            }
        }
    }
    uint32_t hash = 2166136261u; // FNV-1a
    for (unsigned char c : key) {
        hash = (hash ^ c) * 16777619u;
    }
    char suffix[16];
    std::snprintf(suffix, sizeof(suffix), "-%08X", hash);
    return OutputFile("states", GameName() + suffix + ".state");
}


void App::SaveGameState(int slot) {
    core::IEmuCore* core = session_ ? session_->kernel().active_core() : nullptr;
    if (core == nullptr) {
        return;
    }
    std::vector<uint8_t> state;
    std::string error;
    if (!core->SaveState(state, error)) {
        ShowError("Could not save the state: " + error);
        return;
    }
    const std::filesystem::path path = SlotPath(StatePath(), slot);
    SlotInfo info;
    info.name = ReadSlotInfo(path).name; // a named slot keeps its name
    info.time = static_cast<int64_t>(std::time(nullptr));
    info.played = game_key_.empty() ? 0u : static_cast<uint32_t>(std::clamp<int64_t>(Playtime(game_key_), 1, UINT32_MAX));
    runtime::OutputBundle output{};
    session_->kernel().PollOutputs(output);
    if (output.video.has_value() && output.video->pixels != nullptr) {
        SetSlotPicture(info, output.video->pixels, output.video->width, output.video->height);
    }
    if (!WriteSlot(path, std::move(state), info, error)) {
        ShowError("Could not save the state: " + error);
        return;
    }
    slots_stale_ = true;
    ShowStatus(slot == 1 ? "State saved" + (*HotkeyLabel(Hotkey::LoadState) != '\0' ? " (" + std::string(HotkeyLabel(Hotkey::LoadState)) + " loads it)" : "") : "State saved to slot " + std::to_string(slot));
}


void App::LoadGameState(int slot, bool allow_legacy) {
    core::IEmuCore* core = session_ ? session_->kernel().active_core() : nullptr;
    if (core == nullptr) {
        return;
    }
    const std::filesystem::path path = SlotPath(StatePath(), slot);
    std::error_code exists_error;
    if (!std::filesystem::exists(path, exists_error)) {
        ShowError(slot == 1 ? "No saved state for this game yet (Game > Save state makes one)" : "Slot " + std::to_string(slot) + " is empty");
        return;
    }
    std::vector<uint8_t> state;
    std::string error;
    const bool read = ReadSlotState(path, state, error);
    // Older states cannot restore the cartridge data the game expects. Ask before changing the running session.
    if (read && !allow_legacy && !core::StateStream::HasSaves(state)) {
        AskAboutSlot(SlotAction::LoadLegacy, slot);
        return;
    }
    if (!read || !core->LoadState(state, error)) {
        ShowError("Could not load the state: " + error + ".\n\nThe game goes on as it was.");
        return;
    }
    const bool slot2_rewound = session_->kernel().active_mode() == core::EmuMode::DS &&
        session_->ds().core().memory().slot2_backup().file().rewound();
    if ((session_->battery().rewound() || slot2_rewound) && !std::exchange(rewind_noted_, true)) {
        ShowNotice(core::StateStream::HasSaves(state)
            ? "This state brought back the in-game save it was made with. Your save file still has the later one. When the game saves again, "
              "that one moves to Game > Save backups."
            : "The in-game save that goes with this state is not known, as it comes from an earlier version. If the game hangs while saving or loses its save, "
              "Game > Save backups has your save from before.");
    }
    ShowStatus(slot == 1 ? "State loaded" : "State loaded from slot " + std::to_string(slot));
}


void App::RefreshSlots() {
    slots_stale_ = false;
    const std::filesystem::path first = StatePath();
    for (int i = 0; i < kSaveSlots; ++i) {
        SlotView& slot = slots_[static_cast<size_t>(i)];
        slot.info = ReadSlotInfo(SlotPath(first, i + 1));
        if (slot.info.pixels.empty()) {
            glDeleteTextures(1, &slot.texture); // ignores the ones never made
            slot.texture = 0u;
            continue;
        }
        if (slot.texture == 0u) {
            slot.texture = NewTexture();
        }
        glBindTexture(GL_TEXTURE_2D, slot.texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, static_cast<GLsizei>(slot.info.width), static_cast<GLsizei>(slot.info.height),
            0, GL_RGBA, GL_UNSIGNED_BYTE, slot.info.pixels.data());
        slot.info.pixels = {}; // the texture has them now
        glBindTexture(GL_TEXTURE_2D, 0);
    }
}


void App::DrawSlotsWindow() {
    if (!show_slots_ || !session_) {
        show_slots_ = false;
        for (SlotView& slot : slots_) { // twelve pictures nobody is looking at
            slots_stale_ = slots_stale_ || slot.texture != 0u;
            glDeleteTextures(1, &slot.texture);
            slot.texture = 0u;
        }
        return;
    }
    if (slots_stale_) {
        RefreshSlots();
    }
    if (!BeginDialog("Save states", &show_slots_, ImVec2(640.0f, 560.0f))) {
        ImGui::End();
        return;
    }
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextDisabled("A state is the whole console at one moment, for this version of emuGBDS. Click a picture to go back to it. "
        "It includes the game's own save as it was then. Your save file only changes when the game saves again, and the one before goes to the backups.");
    ImGui::PopTextWrapPos();
    if (ImGui::SmallButton("Backups of the game's own save...")) {
        if (const auto rom = GameRom()) {
            OpenVault(*rom);
        }
    }
    const float kPictureHeight = Px(120.0f);
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const int columns = std::max(1, static_cast<int>((ImGui::GetContentRegionAvail().x + spacing) / (Px(190.0f) + spacing)));
    if (ImGui::BeginTable("slots", columns, ImGuiTableFlags_SizingStretchSame)) {
        for (int number = 1; number <= kSaveSlots; ++number) {
            const SlotView& slot = slots_[static_cast<size_t>(number - 1)];
            ImGui::TableNextColumn();
            ImGui::PushID(number);
            const float width = ImGui::GetContentRegionAvail().x;
            const ImVec2 corner = ImGui::GetCursorScreenPos();
            const std::string number_text = "Slot " + std::to_string(number);
            ImGui::BeginDisabled(!slot.info.used);
            if (ImGui::Button(("###picture" + std::to_string(number)).c_str(), ImVec2(width, kPictureHeight))) {
                LoadGameState(number);
            }
            ImGui::EndDisabled();
            ImDrawList* draw = ImGui::GetWindowDrawList();
            if (slot.texture != 0u) {
                const float w = static_cast<float>(slot.info.width);
                const float h = static_cast<float>(slot.info.height);
                const float scale = std::min((width - 8.0f) / w, (kPictureHeight - 8.0f) / h);
                const ImVec2 min(corner.x + (width - w * scale) * 0.5f, corner.y + (kPictureHeight - h * scale) * 0.5f);
                draw->AddImage(static_cast<ImTextureID>(static_cast<intptr_t>(slot.texture)), min,
                    ImVec2(min.x + w * scale, min.y + h * scale));
            } else {
                const char* text = slot.info.used ? "No picture" : "Empty";
                const ImVec2 size = ImGui::CalcTextSize(text);
                draw->AddText(ImVec2(corner.x + (width - size.x) * 0.5f, corner.y + (kPictureHeight - size.y) * 0.5f),
                    ImGui::GetColorU32(ImGuiCol_TextDisabled), text);
            }
            ImGui::TextUnformatted(slot.info.name.empty() ? number_text.c_str() : slot.info.name.c_str());
            if (!slot.info.name.empty()) {
                ImGui::SetItemTooltip("%s: %s", number_text.c_str(), slot.info.name.c_str());
            }
            ImGui::TextDisabled("%s", slot.info.used ? LocalTime(slot.info.time, kTimeFormat).c_str() : "-");
            ImGui::TextDisabled("%s", !slot.info.used ? "" : slot.info.played == 0u ? "Playing time not known"
                : ("Played " + PlaytimeText(slot.info.played)).c_str());
            if (ImGui::SmallButton(("Save###save" + std::to_string(number)).c_str())) {
                if (slot.info.used) {
                    AskAboutSlot(SlotAction::Overwrite, number);
                } else {
                    SaveGameState(number);
                }
            }
            if (slot.info.used) {
                ImGui::SameLine();
                if (ImGui::SmallButton(("Rename###rename" + std::to_string(number)).c_str())) {
                    AskAboutSlot(SlotAction::Rename, number);
                }
                ImGui::SameLine();
                if (ImGui::SmallButton(("Delete###delete" + std::to_string(number)).c_str())) {
                    AskAboutSlot(SlotAction::Delete, number);
                }
            }
            ImGui::Spacing();
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    ImGui::End();
}


void App::AskAboutSlot(SlotAction action, int number) {
    slot_action_ = action;
    slot_number_ = number;
    slot_path_ = SlotPath(StatePath(), number);
    CopyToBuffer(slots_[static_cast<size_t>(number - 1)].info.name, slot_name_.data(), slot_name_.size());
    slot_popup_ = true;
}


void App::DrawSlotPopup() {
    if (slot_popup_) {
        ImGui::OpenPopup("Save state");
        slot_popup_ = false;
    }
    PrepareDialogWindow(ImVec2(400.0f, 0.0f));
    if (!ImGui::BeginPopupModal("Save state", nullptr, ImGuiWindowFlags_NoSavedSettings)) {
        return;
    }
    // The dialog is about one file; a ROM dropped while it was open may have started another game.
    if (!session_ || SlotPath(StatePath(), slot_number_) != slot_path_) {
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return;
    }
    const std::string& name = slots_[static_cast<size_t>(slot_number_ - 1)].info.name;
    const std::string what = "slot " + std::to_string(slot_number_) + (name.empty() ? "" : " (" + name + ")");
    bool confirmed = false;
    if (slot_action_ == SlotAction::LoadLegacy) {
        ImGui::TextWrapped("The state in slot %d comes from an older version, without the in-game save that goes with it. If you saved in the game since making it, "
                           "saving again can hang or corrupt your progress. Cancel and use the game's Continue option to keep playing safely.", slot_number_);
        confirmed = ImGui::Button("Load anyway");
    } else if (slot_action_ == SlotAction::Rename) {
        ImGui::TextWrapped("Name for slot %d:", slot_number_);
        if (ImGui::IsWindowAppearing()) {
            ImGui::SetKeyboardFocusHere();
        }
        ImGui::SetNextItemWidth(-1.0f);
        confirmed = ImGui::InputText("##slot_name", slot_name_.data(), slot_name_.size(), ImGuiInputTextFlags_EnterReturnsTrue);
        confirmed |= PrimaryButton("Rename");
    } else if (slot_action_ == SlotAction::Overwrite) {
        ImGui::TextWrapped("Replace the state in %s with the game as it is now?", what.c_str());
        confirmed = PrimaryButton("Replace");
    } else {
        ImGui::TextWrapped("Delete the state in %s? This cannot be undone.", what.c_str());
        confirmed = PrimaryButton("Delete");
    }
    ImGui::SameLine();
    const bool cancelled = CancelButton();
    if (confirmed || cancelled) {
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
    if (!confirmed) {
        return;
    }
    slots_stale_ = true;
    std::string error;
    if (slot_action_ == SlotAction::LoadLegacy) {
        LoadGameState(slot_number_, true);
    } else if (slot_action_ == SlotAction::Overwrite) {
        SaveGameState(slot_number_);
    } else if (slot_action_ == SlotAction::Rename) {
        if (!RenameSlot(slot_path_, slot_name_.data(), error)) {
            ShowError("Could not rename the state: " + error);
        }
    } else {
        std::error_code remove_error;
        if (!std::filesystem::remove(slot_path_, remove_error)) {
            ShowError("Could not delete the state: " + remove_error.message());
        }
    }
}

} // namespace emugbds::frontend
