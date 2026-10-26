#pragma once

#include "emugbds/core/Types.h"

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace emugbds::core {

class IEmuCore {
public:
    virtual ~IEmuCore() = default;

    virtual EmuMode mode() const noexcept = 0;
    virtual bool Configure(const BootRequest& request, std::string& error) {
        (void)request;
        (void)error;
        return true;
    }
    virtual bool Initialize(std::string& error) = 0;
    virtual bool LoadPrimaryRom(const std::filesystem::path& rom_path, std::string& error) = 0;
    virtual bool RunFrame(std::string& error) = 0;
    virtual bool Reset(std::string& error) = 0;
    virtual bool IsRunning() const noexcept = 0;
    virtual void Shutdown() noexcept = 0;

    virtual bool SetSecondaryRom(const std::filesystem::path& rom_path, std::string& error) {
        (void)rom_path;
        error = "Secondary ROM is not supported by this core";
        return false;
    }

    // Save states of the running game (see core/StateStream.h); a failed load changes nothing.
    virtual bool SaveState(std::vector<uint8_t>& out, std::string& error) {
        (void)out;
        error = "Save states are not supported by this core";
        return false;
    }
    virtual bool LoadState(const std::vector<uint8_t>& data, std::string& error) {
        (void)data;
        error = "Save states are not supported by this core";
        return false;
    }

    virtual std::optional<TransitionEvent> PollTransition() {
        return std::nullopt;
    }
};

} // namespace emugbds::core
