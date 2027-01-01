#pragma once

// Cheat engine for DS/DSi (Action Replay), GBA (raw RAM, CodeBreaker, AR/GS v3),
// and GB/GBC (Game Genie ROM patches, GameShark, raw RAM).
// Note: every cheat format from the 90s/2000s invented its own creative way to
// scramble addresses, so half of CheatEngine.cpp is just untangling bit-twiddling haha.

#include "emugbds/core/Types.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace emugbds::core {

struct CheatEntry {
    std::string name;
    std::string code; // multi-line text as entered by the user
    bool enabled = true;
};

struct CheatMemory {
    std::function<uint8_t(uint32_t)> read8;
    std::function<uint16_t(uint32_t)> read16;
    std::function<uint32_t(uint32_t)> read32;
    std::function<void(uint32_t, uint8_t)> write8;
    std::function<void(uint32_t, uint16_t)> write16;
    std::function<void(uint32_t, uint32_t)> write32;
};

class CheatEngine {
public:
    // Applies all enabled cheats in `entries` for the given console mode.
    static void Apply(EmuMode mode, const std::vector<CheatEntry>& entries, const CheatMemory& mem);
    static std::vector<GbRomPatch> GbRomPatches(const std::vector<CheatEntry>& entries);
    static std::string DsiTitleFileName(uint64_t title_id);

    // Parses and validates a cheat's code text for the given mode; returns number of valid code lines.
    static size_t ParseLineCount(EmuMode mode, const std::string& code);

    // Loads/saves human-readable `.cht` files (`[Name]`, `enabled=1`, code lines).
    static bool LoadFile(const std::filesystem::path& path, std::vector<CheatEntry>& out, std::string& error);
    static bool SaveFile(const std::filesystem::path& path, const std::vector<CheatEntry>& entries, std::string& error);
};

} // namespace emugbds::core
