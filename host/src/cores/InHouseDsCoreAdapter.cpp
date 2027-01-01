#include "emugbds/cores/InHouseDsCoreAdapter.h"

#include "emugbds/input/GbaKeys.h"

#include <filesystem>
#include <iostream>

namespace emugbds::cores {

core::EmuMode InHouseDsCoreAdapter::mode() const noexcept {
    return core::EmuMode::DS;
}

bool InHouseDsCoreAdapter::Configure(const core::BootRequest& request, std::string& error) {
    const auto validate_if_present = [&](const std::optional<std::filesystem::path>& path, const char* label) -> bool {
        if (!path.has_value()) {
            return true;
        }
        if (std::filesystem::exists(*path)) {
            return true;
        }
        error = std::string(label) + " does not exist: " + path->u8string();
        return false;
    };

    if (!validate_if_present(request.nds_bios7_path, "NDS ARM7 BIOS file")) {
        return false;
    }
    if (!validate_if_present(request.nds_bios9_path, "NDS ARM9 BIOS file")) {
        return false;
    }
    if (!validate_if_present(request.nds_firmware_path, "NDS firmware file")) {
        return false;
    }
    if (request.dsi_mode) {
        if (!validate_if_present(request.dsi_bios7_path, "DSi ARM7 BIOS file") ||
            !validate_if_present(request.dsi_bios9_path, "DSi ARM9 BIOS file") ||
            !validate_if_present(request.dsi_firmware_path, "DSi firmware file") ||
            !validate_if_present(request.dsi_nand_path, "DSi NAND file")) {
            return false;
        }
    }

    nds_bios7_path_ = request.nds_bios7_path;
    nds_bios9_path_ = request.nds_bios9_path;
    nds_firmware_path_ = request.nds_firmware_path;
    dsi_bios7_path_ = request.dsi_bios7_path;
    dsi_bios9_path_ = request.dsi_bios9_path;
    dsi_firmware_path_ = request.dsi_firmware_path;
    dsi_nand_path_ = request.dsi_nand_path;
    ds_boot_mode_ = request.ds_boot_mode;
    ds_menu_ = request.ds_menu;
    dsi_mode_ = request.dsi_mode;
    dsi_sd_card_ = request.dsi_sd_card;
    dldi_enabled_ = request.dldi_enabled;
    dsi_sd_image_ = request.dsi_sd_image;
    dsi_sd_write_back_ = request.dsi_sd_write_back;
    dsi_menu_ = request.dsi_menu;
    local_wireless_ = request.local_wireless;
    ds_wfc_enabled_ = request.ds_wfc_enabled;
    ds_wfc_dns_ = request.ds_wfc_dns;
    lan_peer_ip_ = request.lan_peer_ip;
    lan_player_slot_ = request.lan_player_slot;
    save_in_memory_ = request.save_in_memory;
    firmware_save_in_memory_ = request.firmware_save_in_memory;
    slot2_save_in_memory_ = request.slot2_save_in_memory;
    trace_transition_ = request.trace_transition;
    ds_3d_scale_ = request.ds_3d_scale;
    ds_3d_texture_filter_ = request.ds_3d_texture_filter;
    slot2_accessory_ = request.slot2_accessory;
    configured_ = true;
    return true;
}

bool InHouseDsCoreAdapter::Initialize(std::string& error) {
    if (!configured_) {
        error = "In-house DS core is not configured";
        return false;
    }
    if (initialized_) {
        return true;
    }

    // Each session starts from a fresh core; allocating here keeps failures reportable.
    core_ = std::make_unique<inds::Core>(dsi_mode_ ? inds::ConsoleModel::Dsi : inds::ConsoleModel::Ds);
    core_->SetVideoOptions(ds_3d_scale_, ds_3d_texture_filter_, ds_widescreen_);
    core_->SetSlot2Accessory(dsi_mode_ ? core::Slot2Accessory::None : slot2_accessory_);
    core_->set_menu_boot(ds_menu_);
    core_->EnableWfc(ds_wfc_enabled_, ds_wfc_dns_);
    core_->EnableLocalWireless(local_wireless_, lan_peer_ip_, lan_player_slot_);
    core_->set_save_in_memory(save_in_memory_);
    // Protect user DSi firmware/NAND dumps on disk: DSi writes always stay in memory.
    core_->set_firmware_save_in_memory(dsi_mode_ || firmware_save_in_memory_);
    core_->set_slot2_save_in_memory(slot2_save_in_memory_);
    const auto& bios7 = dsi_mode_ ? dsi_bios7_path_ : nds_bios7_path_;
    const auto& bios9 = dsi_mode_ ? dsi_bios9_path_ : nds_bios9_path_;
    const auto& firmware = dsi_mode_ ? dsi_firmware_path_ : nds_firmware_path_;
    const core::DsBootMode boot_mode = dsi_mode_ ? core::DsBootMode::Direct : ds_boot_mode_;
    if (!core_->Configure(
            bios7,
            bios9,
            firmware,
            boot_mode,
            trace_transition_,
            error)) {
        return false;
    }
    if (dsi_mode_ && dsi_nand_path_.has_value() && !core_->LoadDsiNand(*dsi_nand_path_, error)) {
        return false;
    }
    if (dsi_mode_ && !core_->ConfigureDsiSd(dsi_sd_card_, std::filesystem::u8path(dsi_sd_image_), error, dsi_sd_write_back_)) return false;
    if (!dsi_mode_) core_->ConfigureDldi(dldi_enabled_, std::filesystem::u8path(dsi_sd_image_), dsi_sd_write_back_);
    if (!dsi_mode_ && !core_->Initialize(error)) {
        return false;
    }
    if (!dsi_mode_ && slot2_rom_path_.has_value() && !core_->LoadSlot2Rom(*slot2_rom_path_, error)) {
        return false;
    }

    initialized_ = true;
    return true;
}

bool InHouseDsCoreAdapter::LoadPrimaryRom(const std::filesystem::path& rom_path, std::string& error) {
    if (!initialized_ && !Initialize(error)) {
        return false;
    }
    if (dsi_mode_ && dsi_menu_ && rom_path.empty()) {
        if (!core_->LoadNandTitle({}, error)) {
            return false;
        }
        primary_loaded_ = true;
        return true;
    }
    if (!rom_path.empty() && !std::filesystem::exists(rom_path)) {
        error = "NDS ROM does not exist: " + rom_path.u8string();
        return false;
    }
    if (!dsi_mode_ && slot2_rom_path_.has_value() && !core_->LoadSlot2Rom(*slot2_rom_path_, error)) {
        return false;
    }
    if (!core_->LoadPrimaryRom(rom_path, error)) {
        return false;
    }

    primary_loaded_ = !rom_path.empty() || slot2_rom_path_.has_value() || ds_menu_; // the menu runs with both slots empty
    return true;
}

bool InHouseDsCoreAdapter::RunFrame(std::string& error) {
    if (!initialized_ || !primary_loaded_) {
        error = "In-house DS core is not ready to run";
        return false;
    }
    return core_->RunFrame(error);
}

bool InHouseDsCoreAdapter::Reset(std::string& error) {
    if (!initialized_) {
        error = "In-house DS core is not initialized";
        return false;
    }
    return core_->Reset(error);
}

std::vector<core::UnsavedFile> InHouseDsCoreAdapter::UnsavedSaves() const {
    std::vector<core::UnsavedFile> unsaved;
    const auto add = [&unsaved](const auto& backup) {
        if (backup.file().dirty() && !backup.file().path().empty()) {
            unsaved.push_back({backup.file().path(), backup.data()});
        }
    };
    if (core_) {
        add(core_->memory().io().card().backup());
        add(core_->memory().slot2_backup());
        if (core_->FirmwareUnsaved()) {
            unsaved.push_back({core_->memory().firmware_save_path(), core_->memory().firmware_image()});
        }
    }
    return unsaved;
}

bool InHouseDsCoreAdapter::IsRunning() const noexcept {
    return initialized_ && primary_loaded_ && core_->IsRunning();
}

void InHouseDsCoreAdapter::Shutdown() noexcept {
    std::string error;
    if (initialized_ && !core_->FlushSave(error)) {
        std::cerr << "[inds] " << error << "\n";
    }
    if (initialized_ && !core_->FlushDsiSd(error)) {
        std::cerr << "[inds] " << error << "\n";
    }
    core_.reset(); // frees the ROM image and the console's memory
    configured_ = false;
    initialized_ = false;
    primary_loaded_ = false;
    nds_bios7_path_.reset();
    nds_bios9_path_.reset();
    nds_firmware_path_.reset();
    dsi_bios7_path_.reset();
    dsi_bios9_path_.reset();
    dsi_firmware_path_.reset();
    dsi_nand_path_.reset();
    slot2_rom_path_.reset();
    ds_boot_mode_ = core::DsBootMode::Auto;
    ds_menu_ = false;
    dsi_mode_ = false;
    dsi_menu_ = false;
    save_in_memory_ = false;
    firmware_save_in_memory_ = false;
    slot2_save_in_memory_ = false;
    trace_transition_ = false;
}

bool InHouseDsCoreAdapter::SetSecondaryRom(const std::filesystem::path& rom_path, std::string& error) {
    if (!std::filesystem::exists(rom_path)) {
        error = "Slot-2 ROM does not exist: " + rom_path.u8string();
        return false;
    }

    slot2_rom_path_ = rom_path;
    if (initialized_) {
        return core_->LoadSlot2Rom(*slot2_rom_path_, error);
    }
    return true;
}

void InHouseDsCoreAdapter::ApplyInput(const runtime::InputSnapshot& input) noexcept {
    held_keys_ = (held_keys_ | input.gba_press_mask) & ~input.gba_release_mask;
    if (!core_) {
        return;
    }
    core_->SetKeys(held_keys_);
    core_->SetSunlight(input.sunlight);
    core_->SetTouch(input.touch_down, input.touch_x, input.touch_y);
    if (input.paddle_position) core_->SetSlot2Paddle(*input.paddle_position);
    if (input.slide_dx || input.slide_dy) core_->AddSlot2SlideMotion(input.slide_dx, input.slide_dy);
    core_->SetMicrophoneBlow((held_keys_ & input::GbaKeyMask(input::GbaKey::Microphone)) != 0u);
    if (!input.microphone.empty()) {
        core_->PushMicrophoneSamples(input.microphone.data(), input.microphone.size());
    }
}


bool InHouseDsCoreAdapter::GetVideoFrame(runtime::VideoFrame& out_frame) const noexcept {
    if (!IsRunning()) {
        return false;
    }
    out_frame.format = runtime::PixelFormat::ABGR8888;
    out_frame.width = inds::Core::kScreenWidth * core_->video_scale();
    out_frame.height = inds::Core::kScreenHeight * 2u * core_->video_scale();
    out_frame.pixels = core_->frame_pixels();
    return true;
}


bool InHouseDsCoreAdapter::GetAudioChunk(runtime::AudioChunk& out_chunk) const noexcept {
    if (!IsRunning() || core_->audio_samples().empty()) {
        return false;
    }
    out_chunk.sample_rate = inds::Sound::kSampleRate;
    out_chunk.channels = 2u;
    out_chunk.samples = core_->audio_samples().data();
    out_chunk.sample_count = core_->audio_samples().size();
    return true;
}


std::optional<core::TransitionEvent> InHouseDsCoreAdapter::PollTransition() {
    return core_ ? core_->PollTransition() : std::nullopt;
}


bool InHouseDsCoreAdapter::SaveState(std::vector<uint8_t>& out, std::string& error) {
    if (!(initialized_)) {
        error = "No game is running";
        return false;
    }
    return core_->SaveState(out, error);
}

bool InHouseDsCoreAdapter::LoadState(const std::vector<uint8_t>& data, std::string& error) {
    if (!(initialized_)) {
        error = "No game is running";
        return false;
    }
    return core_->LoadState(data, error);
}

} // namespace emugbds::cores
