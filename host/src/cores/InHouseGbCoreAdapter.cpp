#include "emugbds/cores/InHouseGbCoreAdapter.h"
#include "emugbds/boot/BootPolicy.h"
#include "emugbds/input/GbaKeys.h"
#include <algorithm>
#include <cctype>
#include <iostream>

namespace emugbds::cores {

bool InHouseGbCoreAdapter::Configure(const core::BootRequest& request, std::string&) {
    gb_boot_rom_path_ = request.gb_boot_rom_path;
    gbc_boot_rom_path_ = request.gbc_boot_rom_path;
    set_save_in_memory(request.save_in_memory);
    return true;
}

bool InHouseGbCoreAdapter::Initialize(std::string&) {
    if (!core_) core_ = std::make_unique<ingb::Core>();
    return true;
}

bool InHouseGbCoreAdapter::SetBootRomPath(const std::filesystem::path& path, std::string& error) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec)) {
        error = "Cannot open GB boot ROM: " + path.u8string();
        return false;
    }
    boot_rom_path_ = path;
    return true;
}

bool InHouseGbCoreAdapter::LoadPrimaryRom(const std::filesystem::path& path, std::string& error) {
    if (!Initialize(error) || !core_->LoadRom(path, error)) return false;
    // Extension and header both participate in Auto model selection.
    std::string extension = path.extension().u8string();
    std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    const bool cgb = extension == ".gbc" || (header().cgb_flag & 0x80) != 0;
    core_->SetModel(cgb ? ingb::GbModel::Cgb : ingb::GbModel::Dmg);
    if (save_in_memory_) core_->DetachSaveFile();
    const auto& boot = boot_rom_path_ ? boot_rom_path_ : cgb ? gbc_boot_rom_path_ : gb_boot_rom_path_;
    if (boot) {
        const auto check = boot::CheckSystemFile(*boot, cgb ? boot::SystemFile::GbcBoot : boot::SystemFile::GbBoot);
        if (!check.error.empty()) { error = check.error; return false; }
        if (!core_->LoadBootRom(*boot, error)) return false;
    }
    core_->Reset();
    buttons_ = 0;
    loaded_ = true;
    return true;
}

bool InHouseGbCoreAdapter::RunFrame(std::string& error) {
    if (!loaded_) { error = "No GB game is running"; return false; }
    return core_->RunFrame(error);
}

bool InHouseGbCoreAdapter::Reset(std::string& error) {
    if (!loaded_) { error = "No GB game is running"; return false; }
    core_->Reset(); buttons_ = 0; return true;
}

bool InHouseGbCoreAdapter::SaveState(std::vector<uint8_t>& out, std::string& error) {
    if (!loaded_) { error = "No GB game is running"; return false; }
    return core_->SaveState(out, error);
}

bool InHouseGbCoreAdapter::LoadState(const std::vector<uint8_t>& data, std::string& error) {
    if (!loaded_) { error = "No GB game is running"; return false; }
    if (!core_->LoadState(data, error)) return false;
    buttons_ = core_->bus().buttons();
    return true;
}

std::vector<core::UnsavedFile> InHouseGbCoreAdapter::UnsavedSaves() const {
    if (core_) {
        const auto& cart = core_->bus().cartridge();
        if (cart.file().dirty() && !cart.file().path().empty()) return {{cart.file().path(), cart.SaveBytes()}};
    }
    return {};
}

void InHouseGbCoreAdapter::Shutdown() noexcept {
    std::string error;
    if (core_ && !core_->FlushSave(error)) std::cerr << "[ingb] " << error << "\n";
    core_.reset(); loaded_ = false; buttons_ = 0;
}

void InHouseGbCoreAdapter::ApplyInputMasks(uint32_t press_mask, uint32_t release_mask) noexcept {
    constexpr input::GbaKey keys[] = {input::GbaKey::Right, input::GbaKey::Left, input::GbaKey::Up, input::GbaKey::Down,
        input::GbaKey::A, input::GbaKey::B, input::GbaKey::Select, input::GbaKey::Start};
    for (unsigned i = 0; i < 8; ++i) {
        const uint32_t mask = 1u << static_cast<unsigned>(keys[i]);
        if (press_mask & mask) buttons_ |= static_cast<uint8_t>(1u << i);
        if (release_mask & mask) buttons_ &= static_cast<uint8_t>(~(1u << i));
    }
    if (core_) core_->SetButtons(buttons_);
}

bool InHouseGbCoreAdapter::GetVideoFrame(runtime::VideoFrame& out) const noexcept {
    if (!loaded_) return false;
    out = {runtime::PixelFormat::ABGR8888, 160, 144, core_->frame().data()};
    return true;
}

bool InHouseGbCoreAdapter::GetAudioChunk(runtime::AudioChunk& out) const noexcept {
    if (!loaded_ || core_->samples().empty()) return false;
    out = {32768, 2, core_->samples().data(), core_->samples().size()};
    return true;
}

} // namespace emugbds::cores
