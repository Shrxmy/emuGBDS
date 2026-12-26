#pragma once

#include "emugbds/runtime/Types.h"

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace emugbds::boot {

// The default BIOS/firmware files live under bios/ in the working directory, or in
// one of `extra_roots` (checked in order after it), e.g. the executable's folder.
std::optional<std::filesystem::path> DetectDefaultGbaBios(const std::vector<std::filesystem::path>& extra_roots = {});
std::optional<std::filesystem::path> DetectDefaultNdsBios7(const std::vector<std::filesystem::path>& extra_roots = {});
std::optional<std::filesystem::path> DetectDefaultNdsBios9(const std::vector<std::filesystem::path>& extra_roots = {});
std::optional<std::filesystem::path> DetectDefaultNdsFirmware(const std::vector<std::filesystem::path>& extra_roots = {});
// Fills the paths `config` leaves open and picks the DS boot mode. With `problems`, files that cannot be what
// they should be are left out (the built-in replacements take over), each with a sentence for the player.
void ResolveDefaultBootPaths(runtime::BootConfig& config, const std::vector<std::filesystem::path>& extra_roots = {},
                             std::vector<std::string>* problems = nullptr);

// Looks at a ROM before anything is started or closed for it.
struct RomCheck {
    std::string error;   // it cannot run
    std::string warning; // it may run, but something is off
};
RomCheck CheckRom(const std::filesystem::path& rom, bool nds);

} // namespace emugbds::boot
