#pragma once

#include "emugbds/ingb/Ppu.h"
#include <array>
#include <cstdint>
#include <vector>

namespace emugbds::core { class StateStream; }
namespace emugbds::ingb {

// The SNES side of a Super Game Boy, from Pan Docs: command packets sent through JOYP, the four palettes and which tile
// uses which, the border, and the joypad numbers that games recognize the adapter by.
class Sgb {
public:
    static constexpr unsigned kWidth = 256, kHeight = 224;
    Sgb();
    // Only bits 4-5 count: what JOYP selected before and after a write.
    void WriteJoypad(uint8_t before, uint8_t after);
    // 0-3: whose buttons JOYP shows.
    uint8_t player() const noexcept { return player_; }
    // The Game Boy finished drawing a picture.
    void EndFrame(const Ppu::Frame& frame);
    // Draws what the TV shows; `border` false leaves the border out.
    void Compose(bool border);
    bool bordered() const noexcept { return picture_.size() == kWidth * kHeight; }
    const std::vector<uint32_t>& picture() const noexcept { return picture_; }
    void SyncState(core::StateStream& s);

private:
    static constexpr unsigned kColumns = 20, kRows = 18, kAtfBytes = 90, kAtfCount = 45;
    void Run();
    void SetPalettes(unsigned first, unsigned second);
    void ApplyAttributeFile(unsigned number);
    void AttributeBlocks();
    void AttributeLines();
    void AttributeDivide();
    void AttributeCharacters();
    uint16_t Word(unsigned at) const noexcept { return static_cast<uint16_t>(command_[at] | (command_[at + 1] << 8)); }

    std::array<uint8_t, 7 * 16> command_{};
    std::array<std::array<uint16_t, 4>, 4> palettes_{}; // color 0 of the first one is everyone's
    std::array<uint16_t, 512 * 4> system_palettes_{};
    std::array<uint8_t, kColumns * kRows> attributes_{};
    std::array<uint8_t, kAtfBytes * kAtfCount> attribute_files_{};
    std::array<uint8_t, 256 * 32> tiles_{};
    std::array<uint16_t, 32 * 28> map_{};
    std::array<uint16_t, 4 * 16> border_palettes_{};
    std::array<uint8_t, Ppu::kWidth * Ppu::kHeight> screen_{}; // shades 0-3 of the picture on the TV
    uint8_t bits_ = 0, packets_ = 0, transfer_ = 0, transfer_target_ = 0, transfer_wait_ = 0;
    uint8_t mask_ = 0, players_ = 0, player_ = 0;
    bool receiving_ = false, has_tiles_ = false, has_map_ = false;
    std::vector<uint32_t> picture_;
};

} // namespace emugbds::ingb
