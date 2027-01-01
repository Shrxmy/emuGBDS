#pragma once

#include "emugbds/core/IEmuCore.h"
#include "emugbds/ingb/Core.h"
#include "emugbds/runtime/Types.h"
#include <memory>

namespace emugbds::cores {

class InHouseGbCoreAdapter final : public core::IEmuCore {
public:
    core::EmuMode mode() const noexcept override { return core::EmuMode::GB; }
    bool Initialize(std::string& error) override;
    bool Configure(const core::BootRequest& request, std::string& error) override;
    bool LoadPrimaryRom(const std::filesystem::path& path, std::string& error) override;
    bool RunFrame(std::string& error) override;
    bool Reset(std::string& error) override;
    bool SaveState(std::vector<uint8_t>& out, std::string& error) override;
    bool LoadState(const std::vector<uint8_t>& data, std::string& error) override;
    bool FlushSave(std::string& error) override { return !core_ || core_->FlushSave(error); }
    std::vector<core::UnsavedFile> UnsavedSaves() const override;
    bool IsRunning() const noexcept override { return loaded_; }
    void Shutdown() noexcept override;
    bool SetBootRomPath(const std::filesystem::path& path, std::string& error);
    void set_save_in_memory(bool enabled) noexcept { save_in_memory_ = enabled; if (enabled && core_) core_->DetachSaveFile(); }
    void ApplyInputMasks(uint32_t press_mask, uint32_t release_mask) noexcept;
    bool GetVideoFrame(runtime::VideoFrame& out) const noexcept;
    bool GetAudioChunk(runtime::AudioChunk& out) const noexcept;
    bool rumble_active() const noexcept { return loaded_ && core_->rumble_active(); }
    ingb::Core& core() noexcept { return *core_; }
    const ingb::Core& core() const noexcept { return *core_; }
    const ingb::GbCartridgeHeaderInfo& header() const noexcept { return core_->bus().cartridge().header(); }

private:
    // Allocate only for a GB session; the other consoles need none of this memory.
    std::unique_ptr<ingb::SerialLink> cable_; // outlives core_, which points to it
    std::unique_ptr<ingb::Core> core_;
    std::optional<std::filesystem::path> boot_rom_path_, gb_boot_rom_path_, gbc_boot_rom_path_;
    bool loaded_ = false, save_in_memory_ = false, link_cable_ = false, super_game_boy_ = true;
    std::string lan_peer_ip_;
    int lan_player_slot_ = 0;
    uint8_t buttons_ = 0;
};

} // namespace emugbds::cores
