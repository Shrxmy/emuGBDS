#pragma once

#include "emugbds/core/IEmuCore.h"
#include "emugbds/inds/Core.h"
#include "emugbds/runtime/Types.h"

#include <memory>
#include <optional>

namespace emugbds::cores {

class InHouseDsCoreAdapter final : public core::IEmuCore {
public:
    core::EmuMode mode() const noexcept override;
    bool Configure(const core::BootRequest& request, std::string& error) override;
    bool Initialize(std::string& error) override;
    bool LoadPrimaryRom(const std::filesystem::path& rom_path, std::string& error) override;
    bool RunFrame(std::string& error) override;
    bool Reset(std::string& error) override;
    bool SaveState(std::vector<uint8_t>& out, std::string& error) override;
    bool LoadState(const std::vector<uint8_t>& data, std::string& error) override;
    bool FlushSave(std::string& error) override { return !core_ || core_->FlushSave(error); }
    // Apart from FlushSave: an SD image is too big to rescue elsewhere, and is only written when the game ends.
    bool FlushDsiSd(std::string& error) { return !core_ || core_->FlushDsiSd(error); }
    std::vector<core::UnsavedFile> UnsavedSaves() const override;
    bool IsRunning() const noexcept override;
    void Shutdown() noexcept override;
    bool SetSecondaryRom(const std::filesystem::path& rom_path, std::string& error) override;
    std::optional<core::TransitionEvent> PollTransition() override;

    void ApplyInput(const runtime::InputSnapshot& input) noexcept;
    // Both screens stacked (top, then bottom).
    bool GetVideoFrame(runtime::VideoFrame& out_frame) const noexcept;
    bool GetAudioChunk(runtime::AudioChunk& out_chunk) const noexcept;

    // Read-only view for bring-up diagnostics.
    const inds::Core& core() const noexcept { return *core_; }
    void SetLidClosed(bool closed) noexcept {
        if (core_) {
            core_->SetLidClosed(closed);
        }
    }
    void SetHiddenLayers(int engine, uint8_t mask) noexcept {
        if (core_) {
            core_->SetHiddenLayers(engine, mask);
        }
    }
    void SetUnseen(bool unseen) noexcept {
        if (core_) {
            core_->SetUnseen(unseen);
        }
    }
    void SetVideoOptions(int scale, bool texture_filter, bool widescreen = false) {
        ds_3d_scale_ = scale;
        ds_3d_texture_filter_ = texture_filter;
        ds_widescreen_ = widescreen;
        if (core_) {
            core_->SetVideoOptions(scale, texture_filter, widescreen);
        }
    }
    // For the running core only: a new one starts without.
    void SetTextureHooks(inds::TextureLoader loader, inds::TextureDumper dumper) {
        if (core_) {
            core_->SetTextureHooks(std::move(loader), std::move(dumper));
        }
    }
    void SetSlot2GuitarFrets(uint8_t frets) noexcept { if (core_) core_->SetSlot2GuitarFrets(frets); }
    void SetSlot2Motion(int x, int y) noexcept { if (core_) core_->SetSlot2Motion(x, y); }
    void SetSlot2PianoKeys(uint16_t keys) noexcept { if (core_) core_->SetSlot2PianoKeys(keys); }
    void SetDsiCameraFrame(const uint32_t* abgr_256x192) { if (core_) core_->SetDsiCameraFrame(abgr_256x192); }

private:
    // Heap-owned: the core is large and its CPUs are bound to its own buses, so Initialize replaces it.
    // Allocated by Initialize and freed by Shutdown, so an unused DS core costs nothing.
    std::unique_ptr<inds::Core> core_;
    int ds_3d_scale_ = 1;
    bool ds_3d_texture_filter_ = false;
    bool ds_widescreen_ = false;
    core::Slot2Accessory slot2_accessory_ = core::Slot2Accessory::Auto;
    bool configured_ = false;
    bool initialized_ = false;
    bool primary_loaded_ = false;
    std::optional<std::filesystem::path> nds_bios7_path_;
    std::optional<std::filesystem::path> nds_bios9_path_;
    std::optional<std::filesystem::path> nds_firmware_path_;
    std::optional<std::filesystem::path> dsi_bios7_path_;
    std::optional<std::filesystem::path> dsi_bios9_path_;
    std::optional<std::filesystem::path> dsi_firmware_path_;
    std::optional<std::filesystem::path> dsi_nand_path_;
    std::optional<std::filesystem::path> slot2_rom_path_;
    core::DsBootMode ds_boot_mode_ = core::DsBootMode::Auto;
    bool ds_menu_ = false;
    bool dsi_mode_ = false;
    bool dsi_sd_card_ = true;
    bool dldi_enabled_ = false;
    std::string dsi_sd_image_;
    bool dsi_sd_write_back_ = false;
    bool dsi_menu_ = false;
    bool local_wireless_ = false;
    bool ds_wfc_enabled_ = false;
    std::string ds_wfc_dns_;
    std::string lan_peer_ip_;
    int lan_player_slot_ = 0;
    bool save_in_memory_ = false;
    bool firmware_save_in_memory_ = false;
    bool slot2_save_in_memory_ = false;
    bool trace_transition_ = false;
    uint32_t held_keys_ = 0;
};

} // namespace emugbds::cores
