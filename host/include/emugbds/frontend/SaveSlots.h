#pragma once

// Save-state slot files. A slot is one file: the core's state bytes as 0.4.0 wrote them, then the
// screenshot, name, time and playing time for the gallery, then a fixed footer. One file means a state can never
// end up with another state's picture, and a 0.4.0 file is simply one without the last part.

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace emugbds::frontend {

constexpr int kSaveSlots = 12;
constexpr size_t kMaxSlotName = 60u; // UTF-8 bytes

struct SlotInfo {
    bool used = false;
    std::string name;     // empty until the player gives one
    int64_t time = 0;     // when it was saved, seconds since 1970
    uint32_t played = 0;  // seconds the game had been played by then; 0: not known (before 0.6.0, or the DS menu)
    uint32_t width = 0;   // screenshot, RGBA; 0 x 0 for a 0.4.0 state
    uint32_t height = 0;
    std::vector<uint32_t> pixels;
};

// Slot 1 is `first` itself (the file F5 / F7 have always used), slot N is `<first>-slotN`.
std::filesystem::path SlotPath(const std::filesystem::path& first, int slot);
// A half-size copy of a frame, for SlotInfo::pixels.
void SetSlotPicture(SlotInfo& info, const uint32_t* pixels, uint32_t width, uint32_t height);
// Everything but the state itself. A missing file gives `used == false`.
SlotInfo ReadSlotInfo(const std::filesystem::path& path);
bool ReadSlotState(const std::filesystem::path& path, std::vector<uint8_t>& state, std::string& error);
// Both write a temporary file and rename it over the old one.
bool WriteSlot(const std::filesystem::path& path, std::vector<uint8_t> state, const SlotInfo& info, std::string& error);
bool RenameSlot(const std::filesystem::path& path, const std::string& name, std::string& error);

} // namespace emugbds::frontend
