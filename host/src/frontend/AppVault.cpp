#include "AppWindow.h"

#include "emugbds/inds/Backup.h"
#include "emugbds/ingba/Backup.h"

namespace emugbds::frontend {
namespace {

bool Blank(const std::vector<uint8_t>& bytes) {
    return !bytes.empty() && (bytes[0] == 0xFFu || bytes[0] == 0u) &&
        std::all_of(bytes.begin(), bytes.end(), [&bytes](uint8_t byte) { return byte == bytes[0]; });
}

// Empty when the file cannot be read, or is far larger than any save.
std::vector<uint8_t> ReadSave(const std::filesystem::path& path) {
    std::vector<uint8_t> bytes;
    std::string error;
    std::error_code size_error;
    if (std::filesystem::file_size(path, size_error) <= core::kMaxSaveSize && !size_error) {
        core::ReadWholeFile(path, bytes, error);
    }
    return bytes;
}

} // namespace

const char* ChipName(ingba::BackupType type) {
    switch (type) {
    case ingba::BackupType::Sram: return "32 KB SRAM";
    case ingba::BackupType::Eeprom: return "EEPROM";
    case ingba::BackupType::Flash64K: return "64 KB FLASH";
    case ingba::BackupType::Flash128K: return "128 KB FLASH";
    default: return "no";
    }
}

void App::OpenVault(const std::filesystem::path& rom) {
    vault_rom_ = rom;
    vault_save_ = rom;
    vault_save_.replace_extension(".sav");
    vault_chip_.reset();
    vault_gb_ram_.reset();
    vault_gb_rtc_ = false;
    const auto extension = Lower(rom.extension().u8string());
    if (extension == ".gb" || extension == ".gbc") {
        std::vector<uint8_t> bytes;
        std::string error;
        ingb::Cartridge cart;
        if (core::ReadWholeFile(rom, bytes, error, 1, 0x800000) && cart.Load(bytes, error)) {
            vault_gb_ram_ = cart.ram().size();
            vault_gb_rtc_ = cart.header().rtc;
        }
    }
    if (Lower(rom.extension().u8string()) == ".gba") {
        core::RomImage image;
        std::string error;
        if (image.Load(rom, error)) {
            vault_chip_ = ingba::Backup::Detect(image);
        }
    }
    show_vault_ = true;
    vault_stale_ = true;
}


// Why the game could not use these bytes as its save; empty when it can.
std::string App::VaultProblem(const std::vector<uint8_t>& bytes) const {
    if (bytes.empty()) {
        return "This file cannot be read";
    }
    const std::string size = std::to_string(bytes.size()) + " bytes";
    if (vault_gb_ram_) {
        return ingb::Cartridge::ValidSaveSize(vault_gb_rtc_, *vault_gb_ram_, bytes.size())
            ? std::string() : size + " do not fit this GB cartridge";
    }
    if (vault_chip_) {
        return ingba::Backup::ValidSize(*vault_chip_, bytes.size()) ? std::string()
            : size + " do not fit this game's " + ChipName(*vault_chip_) + " save chip";
    }
    return inds::Backup::ValidSize(bytes.size()) ? std::string() : size + " is not the size of a save chip, so the file is damaged";
}


void App::RefreshVault() {
    vault_stale_ = false;
    vault_save_time_ = core::FileTime(vault_save_);
    const std::vector<uint8_t> now = ReadSave(vault_save_);
    vault_now_size_ = now.size();
    std::error_code error;
    if (!std::filesystem::exists(vault_save_, error)) {
        vault_now_ = "No save yet";
    } else {
        const std::string problem = VaultProblem(now);
        vault_now_ = LocalTime(vault_save_time_, kTimeFormat) + ", " + SizeText(now.size()) +
            (!problem.empty() ? " - damaged: " + problem : Blank(now) ? " - blank" : "");
    }
    vault_rows_.clear();
    for (core::VaultEntry& entry : core::ListVault(vault_save_)) {
        const std::vector<uint8_t> bytes = ReadSave(entry.path);
        VaultRow row;
        row.problem = VaultProblem(bytes);
        row.state = !row.problem.empty() ? "Damaged" : bytes == now ? "Same as now" : Blank(bytes) ? "Blank" : "OK";
        row.entry = std::move(entry);
        vault_rows_.push_back(std::move(row));
    }
}


void App::DrawVaultWindow() {
    if (!show_vault_) {
        vault_rows_.clear();
        return;
    }
    if (vault_stale_) {
        RefreshVault();
    }
    if (!BeginDialog("Save backups", &show_vault_, ImVec2(640.0f, 420.0f))) {
        ImGui::End();
        return;
    }
    ImGui::PushTextWrapPos(0.0f);
    ImGui::Text("%s", vault_rom_.stem().u8string().c_str());
    ImGui::TextDisabled("Copies of the save the game itself writes, made when you play on. Save states (%s) are not touched here.",
        *HotkeyLabel(Hotkey::States) != '\0' ? HotkeyLabel(Hotkey::States) : "Game menu");
    ImGui::Spacing();
    ImGui::Text("Current save: %s", vault_now_.c_str());
    ImGui::PopTextWrapPos();
    ImGui::Spacing();
    const float footer = ImGui::GetFrameHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y;
    if (vault_rows_.empty()) {
        ImGui::BeginChild("##none", ImVec2(0.0f, -footer));
        ImGui::TextWrapped("No backups yet. The first one is made when the game saves over an existing save.");
        ImGui::EndChild();
    } else if (ImGui::BeginTable("backups", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_ScrollY |
                   ImGuiTableFlags_SizingFixedFit, ImVec2(0.0f, -footer))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Saved", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Size", ImGuiTableColumnFlags_WidthFixed, Px(80.0f));
        ImGui::TableSetupColumn("State", ImGuiTableColumnFlags_WidthFixed, Px(110.0f));
        ImGui::TableSetupColumn("##actions", ImGuiTableColumnFlags_WidthFixed);
        ImGui::TableHeadersRow();
        const VaultRow* restore = nullptr;
        const VaultRow* save_copy = nullptr;
        for (const VaultRow& row : vault_rows_) {
            const std::string id = std::to_string(row.entry.number);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::Text("%s", LocalTime(row.entry.time, kTimeFormat).c_str());
            ImGui::SetItemTooltip("%s", row.entry.path.filename().u8string().c_str());
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(SizeText(row.entry.size).c_str());
            ImGui::TableNextColumn();
            if (row.problem.empty()) {
                ImGui::TextUnformatted(row.state.c_str());
            } else {
                ImGui::TextColored(ErrorColor(), "%s", row.state.c_str());
                ImGui::SetItemTooltip("%s", row.problem.c_str());
            }
            ImGui::TableNextColumn();
            ImGui::BeginDisabled(!row.problem.empty() || row.state == "Same as now");
            if (ImGui::Button(("Restore...###restore" + id).c_str())) {
                restore = &row;
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (ImGui::Button(("Export###export" + id).c_str())) {
                save_copy = &row;
            }
        }
        ImGui::EndTable();
        if (restore != nullptr) {
            AskToRestore(*restore);
        }
        if (save_copy != nullptr) {
            ExportBackup(*save_copy);
        }
    }
    const std::filesystem::path folder = core::VaultFolder(vault_save_);
    ImGui::BeginDisabled(vault_rows_.empty());
    if (ImGui::Button("Open folder") && !ShowInFolder(folder)) {
        ShowError("Could not open " + folder.u8string());
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::TextDisabled("Keeps %d per game (Settings > Saves)", settings_.vault_size);
    ImGui::End();
}


// Reads the backup now, so what is restored is what the question was about, even if the game saves meanwhile.
bool App::AskToRestore(const VaultRow& row) {
    vault_bytes_ = ReadSave(row.entry.path);
    if (const std::string problem = VaultProblem(vault_bytes_); !problem.empty()) {
        vault_stale_ = true;
        ShowError(problem + ". The save was not changed.");
        return false;
    }
    vault_question_ = "Go back to the save from " + LocalTime(row.entry.time, kTimeFormat) + "?\n\nThe current save becomes the newest backup, so you can undo this.";
    const std::optional<std::filesystem::path> running = GameRom();
    if (running && AbsoluteKey(*running) == AbsoluteKey(vault_rom_)) {
        vault_question_ += " The game restarts.";
    }
    if (vault_now_size_ != 0u && vault_now_size_ != vault_bytes_.size()) {
        vault_question_ += "\n\nIts size differs from the current save's (" + SizeText(vault_bytes_.size()) + " instead of " +
            SizeText(vault_now_size_) + "), so the game may not accept it.";
    }
    if (Blank(vault_bytes_)) {
        vault_question_ += "\n\nThis backup is blank: the game will start from the beginning.";
    }
    vault_popup_ = true;
    return true;
}


void App::RestoreBackup() {
    if (ReplaceSave(vault_save_, std::exchange(vault_bytes_, {}))) {
        ShowStatus("Save restored; the one before it is the newest backup");
    }
}


void App::ExportBackup(const VaultRow& row) {
    // As the file is, even a damaged one: another tool may still read something from it.
    const std::filesystem::path copy = NewOutputFile("exports",
        vault_rom_.stem().u8string() + LocalTime(row.entry.time, "-%Y%m%d-%H%M%S"), ".sav");
    std::error_code error;
    if (std::filesystem::copy_file(row.entry.path, copy, error)) {
        ShowStatus("Exported to " + ShortPath(copy));
    } else {
        ShowError("Could not write " + copy.u8string() + ": " + error.message());
    }
}


void App::DrawVaultPopup() {
    if (std::exchange(vault_popup_, false)) {
        ImGui::OpenPopup("Restore save?");
    }
    PrepareDialogWindow(ImVec2(440.0f, 0.0f));
    if (!ImGui::BeginPopupModal("Restore save?", nullptr, ImGuiWindowFlags_NoSavedSettings)) {
        return;
    }
    ImGui::TextWrapped("%s", vault_question_.c_str());
    ImGui::Spacing();
    const bool confirmed = PrimaryButton("Restore");
    ImGui::SameLine();
    const bool cancelled = CancelButton();
    if (confirmed || cancelled) {
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
    if (confirmed) {
        RestoreBackup();
    }
}

} // namespace emugbds::frontend
