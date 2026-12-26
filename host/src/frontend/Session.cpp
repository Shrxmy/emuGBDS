#include "emugbds/frontend/Session.h"

#include "emugbds/boot/BootPolicy.h"

#include <exception>

namespace emugbds::frontend {

Session::Session(std::unique_ptr<cores::InHouseDsCoreAdapter> ds, std::unique_ptr<cores::InHouseGbaCoreAdapter> gba,
                 const runtime::BootConfig& config)
    : ds_(ds.get()), gba_(gba.get()), kernel_(std::move(ds), std::move(gba)), config_(config) {}


const core::BatteryFile& Session::battery() const noexcept {
    return kernel_.active_mode() == core::EmuMode::GBA ? gba_->core().bus().backup().file()
                                                       : ds_->core().memory().io().card().backup().file();
}


std::unique_ptr<Session> Session::Start(runtime::BootConfig config, std::string& error, const core::SaveLocks& keep) {
    const bool ds = runtime::RuntimeKernel::ResolveMode(config) == core::EmuMode::DS;
    for (const auto* rom : {&config.nds_rom_path, &config.gba_rom_path, &config.slot2_rom_path}) {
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
    core::SaveLocks locks;
    const auto protected_save = [&](const std::optional<std::filesystem::path>& rom) {
        return rom && (!boot::SharedSaveWarning(*rom).empty() || !locks.Claim(*rom, keep));
    };
    config.save_in_memory = protected_save(ds ? config.nds_rom_path : config.gba_rom_path);
    config.slot2_save_in_memory = (ds || !config.gba_rom_path.has_value()) && protected_save(config.slot2_rom_path);
    config.firmware_save_in_memory = ds && config.nds_firmware_path && !locks.Claim(*config.nds_firmware_path, keep);
    std::unique_ptr<Session> session(new Session(
        std::make_unique<cores::InHouseDsCoreAdapter>(), std::make_unique<cores::InHouseGbaCoreAdapter>(), config));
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
