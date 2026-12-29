#pragma once

// One emulation run: the in-house DS and GBA cores and the runtime kernel that
// switches between them. Destroying a session shuts the cores down, which
// writes any pending battery save.

#include "emugbds/core/SaveFile.h"
#include "emugbds/cores/InHouseDsCoreAdapter.h"
#include "emugbds/cores/InHouseGbaCoreAdapter.h"
#include "emugbds/cores/InHouseGbCoreAdapter.h"
#include "emugbds/runtime/RuntimeKernel.h"

#include <memory>
#include <string>

namespace emugbds::frontend {

class Session {
public:
    // Boots `config` (paths already resolved); returns nullptr with `error` on failure.
    // Its saves are claimed first, from `keep` if that has them already. What another window holds
    // stays in memory, whatever `config` says: see the *_in_memory fields of config().
    static std::unique_ptr<Session> Start(runtime::BootConfig config, std::string& error, const core::SaveLocks& keep = {});
    ~Session() { kernel_.Shutdown(); }
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;

    runtime::RuntimeKernel& kernel() noexcept { return kernel_; }
    cores::InHouseDsCoreAdapter& ds() noexcept { return *ds_; }
    cores::InHouseGbaCoreAdapter& gba() noexcept { return *gba_; }
    cores::InHouseGbCoreAdapter& gb() noexcept { return *gb_; }
    const runtime::BootConfig& config() const noexcept { return config_; }
    const core::SaveLocks& locks() const noexcept { return locks_; }
    // The running game's battery save.
    const core::BatteryFile& battery() const noexcept;

private:
    Session(std::unique_ptr<cores::InHouseDsCoreAdapter> ds, std::unique_ptr<cores::InHouseGbaCoreAdapter> gba,
            std::unique_ptr<cores::InHouseGbCoreAdapter> gb, const runtime::BootConfig& config);

    cores::InHouseDsCoreAdapter* ds_; // owned by kernel_
    cores::InHouseGbaCoreAdapter* gba_;
    cores::InHouseGbCoreAdapter* gb_;
    core::SaveLocks locks_; // outlives the kernel, whose end writes the saves
    runtime::RuntimeKernel kernel_;
    runtime::BootConfig config_;
};

} // namespace emugbds::frontend
