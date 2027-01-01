#include "emugbds/frontend/Session.h"

#include "emugbds/boot/BootPolicy.h"

#include <array>
#include <exception>
#include <fstream>

namespace emugbds::frontend {
namespace {

// Whether games may write into the chosen SD image. A console dump picked by mistake must never change: not the ones
// in use, nor a copy, whose first sector is encrypted and so lacks the 55 AA that ends an MBR or a FAT boot sector.
bool SdImageMayChange(const runtime::BootConfig& config) {
    const std::filesystem::path image = std::filesystem::u8path(config.dsi_sd_image);
    for (const auto* dump : {&config.dsi_nand_path, &config.dsi_firmware_path, &config.dsi_bios7_path, &config.dsi_bios9_path,
             &config.nds_bios7_path, &config.nds_bios9_path, &config.nds_firmware_path, &config.nds_rom_path, &config.slot2_rom_path}) {
        std::error_code error;
        if (*dump && std::filesystem::equivalent(**dump, image, error)) {
            return false;
        }
    }
    std::fstream file(image, std::ios::binary | std::ios::in | std::ios::out); // read-only files fail here, before any play is lost
    std::array<char, 512> sector{};
    return file.read(sector.data(), sector.size()) && sector[510] == '\x55' && sector[511] == '\xAA';
}

} // namespace


Session::Session(std::unique_ptr<cores::InHouseDsCoreAdapter> ds, std::unique_ptr<cores::InHouseGbaCoreAdapter> gba,
                 std::unique_ptr<cores::InHouseGbCoreAdapter> gb, const runtime::BootConfig& config)
    : ds_(ds.get()), gba_(gba.get()), gb_(gb.get()), kernel_(std::move(ds), std::move(gba), std::move(gb)), config_(config) {}


const core::BatteryFile& Session::battery() const noexcept {
    if (kernel_.active_mode() == core::EmuMode::GB) return gb_->core().bus().cartridge().file();
    return kernel_.active_mode() == core::EmuMode::GBA ? gba_->core().bus().backup().file()
                                                       : ds_->core().memory().io().card().backup().file();
}


std::unique_ptr<Session> Session::Start(runtime::BootConfig config, std::string& error, const core::SaveLocks& keep) {
    const bool ds = runtime::RuntimeKernel::ResolveMode(config) == core::EmuMode::DS;
    for (const auto* rom : {&config.nds_rom_path, &config.gba_rom_path, &config.slot2_rom_path, &config.gb_rom_path}) {
        if (rom->has_value()) {
            error = boot::CheckRom(**rom, rom == &config.nds_rom_path).error;
            if (!error.empty()) {
                return nullptr;
            }
        }
    }
    if (ds && config.nds_rom_path && config.slot2_rom_path && core::SameSave(*config.nds_rom_path, *config.slot2_rom_path)) {
        error = "Both cartridges would overwrite the same save file. Rename one ROM and its own save first.";
        return nullptr;
    }
    // One stem lock covers both battery RAM and its companion RTC file.
    core::SaveLocks locks;
    const auto protected_save = [&](const std::optional<std::filesystem::path>& rom) {
        return rom && (!boot::SharedSaveWarning(*rom).empty() || !locks.Claim(*rom, keep));
    };
    config.save_in_memory = protected_save(config.gb_rom_path ? config.gb_rom_path : ds ? config.nds_rom_path : config.gba_rom_path);
    config.slot2_save_in_memory = (ds || !config.gba_rom_path.has_value()) && protected_save(config.slot2_rom_path);
    config.firmware_save_in_memory = config.dsi_mode || (ds && config.nds_firmware_path && !locks.Claim(*config.nds_firmware_path, keep));
    if (config.dsi_sd_write_back) {
        // The lock is named after the whole file name: card.img must not take the save of a card.nds beside it.
        const bool uses_sd = ds && (config.dsi_mode ? config.dsi_sd_card : config.nds_rom_path.has_value());
        config.dsi_sd_write_back = uses_sd && !config.dsi_sd_image.empty() && SdImageMayChange(config) &&
            locks.Claim(std::filesystem::u8path(config.dsi_sd_image + ".sd"), keep);
    }
    std::unique_ptr<Session> session(new Session(
        std::make_unique<cores::InHouseDsCoreAdapter>(), std::make_unique<cores::InHouseGbaCoreAdapter>(), std::make_unique<cores::InHouseGbCoreAdapter>(), config));
    session->locks_ = std::move(locks);
    try {
        if (!session->kernel_.Boot(config, error)) {
            return nullptr;
        }
    } catch (const std::exception& problem) { // out of memory, or a folder that went away
        error = problem.what();
        return nullptr;
    }
    return session;
}

} // namespace emugbds::frontend
