#include "AppWindow.h"

namespace emugbds::frontend {

std::optional<uint64_t> App::ActiveCheatTitle() const {
    if (session_ && session_->kernel().active_mode() == core::EmuMode::DS) {
        return session_->ds().core().active_nand_title_id();
    }
    return std::nullopt;
}

std::filesystem::path App::CheatFilePath() const {
    if (cheat_title_) return OutputFile("cheats", core::CheatEngine::DsiTitleFileName(*cheat_title_));
    return OutputFile("cheats", GameName() + ".cht");
}

void App::LoadCheats() {
    cheats_.clear();
    cheat_title_ = ActiveCheatTitle();
    if (!session_) return;
    std::string error;
    if (!core::CheatEngine::LoadFile(CheatFilePath(), cheats_, error)) {
        std::cerr << "[cheats] " << error << "\n";
    }
    UpdateGbRomPatches();
}

void App::SyncCheatTitle() {
    if (ActiveCheatTitle() != cheat_title_) LoadCheats();
}

void App::SaveCheats() {
    if (!session_) return;
    UpdateGbRomPatches();
    std::string error;
    if (!core::CheatEngine::SaveFile(CheatFilePath(), cheats_, error)) {
        ShowError(error);
    }
}

void App::UpdateGbRomPatches() {
    if (session_->kernel().active_mode() == core::EmuMode::GB) {
        session_->gb().core().SetRomPatches(core::CheatEngine::GbRomPatches(cheats_));
    }
}

void App::ApplyCheats() {
    if (!session_) return;
    SyncCheatTitle();
    if (cheats_.empty()) return;
    const core::EmuMode mode = session_->kernel().active_mode();
    core::CheatMemory mem{};
    if (mode == core::EmuMode::GB) {
        auto& bus = session_->gb().core().bus();
        mem.read8 = [&](uint32_t a) { return a <= 0xFFFFu ? bus.Read8(static_cast<uint16_t>(a)) : uint8_t{0u}; };
        mem.read16 = [&](uint32_t a) { return static_cast<uint16_t>(mem.read8(a) | (uint16_t(mem.read8(a + 1u)) << 8u)); };
        mem.read32 = [&](uint32_t a) { return uint32_t(mem.read16(a)) | (uint32_t(mem.read16(a + 2u)) << 16u); };
        mem.write8 = [&](uint32_t a, uint8_t v) {
            if (a >= 0xA000u && a <= 0xFFFFu) bus.Write8(static_cast<uint16_t>(a), v);
        };
        mem.write16 = [&](uint32_t a, uint16_t v) { mem.write8(a, static_cast<uint8_t>(v)); mem.write8(a + 1u, static_cast<uint8_t>(v >> 8u)); };
        mem.write32 = [&](uint32_t a, uint32_t v) { mem.write16(a, static_cast<uint16_t>(v)); mem.write16(a + 2u, static_cast<uint16_t>(v >> 16u)); };
    } else if (mode == core::EmuMode::GBA) {
        auto& bus = const_cast<ingba::MemoryBus&>(session_->gba().core().bus());
        const auto safe_ram = [](uint32_t a) {
            const uint32_t r = a >> 24u;
            return r == 0x02u || r == 0x03u;
        };
        mem.read8 = [&](uint32_t a) { return bus.Read8(a); };
        mem.read16 = [&](uint32_t a) { return bus.Read16(a); };
        mem.read32 = [&](uint32_t a) { return bus.Read32(a); };
        mem.write8 = [&](uint32_t a, uint8_t v) { if (safe_ram(a)) bus.Write8(a, v); };
        mem.write16 = [&](uint32_t a, uint16_t v) { if (safe_ram(a)) bus.Write16(a, v); };
        mem.write32 = [&](uint32_t a, uint32_t v) { if (safe_ram(a)) bus.Write32(a, v); };
    } else if (mode == core::EmuMode::DS) {
        auto& memory = const_cast<inds::MemoryBus&>(session_->ds().core().memory());
        auto& arm9 = memory.arm9();
        const bool dsi = memory.model() == inds::ConsoleModel::Dsi;
        const auto safe_ram = [dsi](uint32_t a) {
            const uint32_t r = a >> 24u;
            return r == 0x02u || r == 0x03u || (dsi && r == 0x0Cu);
        };
        mem.read8 = [&](uint32_t a) { return arm9.Read8(a); };
        mem.read16 = [&](uint32_t a) { return arm9.Read16(a); };
        mem.read32 = [&](uint32_t a) { return arm9.Read32(a); };
        mem.write8 = [&](uint32_t a, uint8_t v) { if (safe_ram(a)) arm9.Write8(a, v); };
        mem.write16 = [&](uint32_t a, uint16_t v) { if (safe_ram(a)) arm9.Write16(a, v); };
        mem.write32 = [&](uint32_t a, uint32_t v) { if (safe_ram(a)) arm9.Write32(a, v); };
    } else {
        return;
    }
    core::CheatEngine::Apply(mode, cheats_, mem);
}

void App::DrawCheatsWindow() {
    if (!show_cheats_) return;
    if (!session_) {
        show_cheats_ = false;
        return;
    }
    SyncCheatTitle();
    if (BeginDialog("Cheats", &show_cheats_, ImVec2(560.0f, 490.0f))) {
        const core::EmuMode mode = session_->kernel().active_mode();
        const char* hint = mode == core::EmuMode::DS
            ? "Action Replay DS format (XXXXXXXX YYYYYYYY per line)."
            : mode == core::EmuMode::GBA
            ? "CodeBreaker (XXXXXXXX YYYY), Action Replay / GameShark v3 (XXXXXXXX YYYYYYYY), "
              "or raw RAM (02xxxxxx / 03xxxxxx). Put AR3 on the first line to force encrypted v3, "
              "or AR3RAW for decrypted v3."
            : "Game Genie (XXX-XXX / XXX-XXX-XXX), GameShark (01XXYYYY / 91XXYYYY), or raw RAM (AAAA:VV).";
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextDisabled("%s", hint);
        ImGui::PopTextWrapPos();
        ImGui::Separator();

        // Existing cheat list
        ImGui::BeginChild("##cheat_list", ImVec2(0.0f, Px(190.0f)), ImGuiChildFlags_Borders);
        if (cheats_.empty()) {
            ImGui::TextDisabled("No cheats for this game yet.");
        }
        int delete_idx = -1;
        for (int i = 0; i < static_cast<int>(cheats_.size()); ++i) {
            ImGui::PushID(i);
            bool enabled = cheats_[static_cast<size_t>(i)].enabled;
            if (ImGui::Checkbox("##on", &enabled)) {
                cheats_[static_cast<size_t>(i)].enabled = enabled;
                SaveCheats();
            }
            ImGui::SameLine();
            const size_t lines = core::CheatEngine::ParseLineCount(mode, cheats_[static_cast<size_t>(i)].code);
            ImGui::Text("%s (%zu line%s)", cheats_[static_cast<size_t>(i)].name.c_str(), lines, lines == 1u ? "" : "s");
            ImGui::SameLine(ImGui::GetContentRegionAvail().x - Px(60.0f));
            if (ImGui::SmallButton("Delete")) {
                delete_idx = i;
            }
            ImGui::PopID();
        }
        if (delete_idx >= 0) {
            cheats_.erase(cheats_.begin() + delete_idx);
            SaveCheats();
        }
        ImGui::EndChild();

        ImGui::SeparatorText("Add cheat");
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::InputTextWithHint("##cheat_name", "Cheat name (e.g. Infinite Health or Widescreen)", cheat_name_.data(), cheat_name_.size());
        ImGui::InputTextMultiline("##cheat_code", cheat_code_.data(), cheat_code_.size(), ImVec2(-1.0f, Px(100.0f)));
        const size_t valid_lines = core::CheatEngine::ParseLineCount(mode, cheat_code_.data());
        ImGui::BeginDisabled(cheat_name_[0] == '\0' || valid_lines == 0u);
        if (ImGui::Button("Add cheat")) {
            cheats_.push_back(core::CheatEntry{cheat_name_.data(), cheat_code_.data(), true});
            cheat_name_[0] = '\0';
            cheat_code_[0] = '\0';
            SaveCheats();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::TextDisabled("%zu valid code line%s", valid_lines, valid_lines == 1u ? "" : "s");
    }
    ImGui::End();
}

} // namespace emugbds::frontend
