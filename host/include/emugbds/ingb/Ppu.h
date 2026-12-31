#pragma once

#include <array>
#include <cstdint>

namespace emugbds::core { class StateStream; }
namespace emugbds::ingb {

// A 15-bit color as the CGB and SNES keep it, to ABGR8888.
constexpr uint32_t Rgb555(unsigned rgb) noexcept {
    const auto expand = [](unsigned c) { return (c << 3) | (c >> 2); };
    return 0xFF000000u | expand(rgb & 31) | (expand((rgb >> 5) & 31) << 8) | (expand((rgb >> 10) & 31) << 16);
}

class Ppu {
public:
    static constexpr unsigned kWidth = 160, kHeight = 144;
    using Frame = std::array<uint32_t, kWidth * kHeight>;
    void Reset() noexcept;
    void SetCgb(bool cgb, bool compatibility) noexcept { cgb_ = cgb; compatibility_ = compatibility; }
    uint8_t Read8(uint16_t address) const noexcept;
    // Returns interrupt bits, so register writes and dot clocks share the same STAT edge detector.
    uint8_t Write8(uint16_t address, uint8_t value) noexcept;
    uint8_t TickM(const std::array<uint8_t, 0x4000>& vram, const std::array<uint8_t, 160>& oam, unsigned dots = 4) noexcept;
    const Frame& frame() const noexcept { return frame_; }
    unsigned mode() const noexcept { return mode_; }
    bool enabled() const noexcept { return (registers_[0] & 0x80) != 0; }
    void SyncState(core::StateStream& s);

private:
    uint32_t Color(bool object, unsigned palette, unsigned color) const noexcept;
    uint8_t StatEdge() noexcept;
    void DrawLine(const std::array<uint8_t, 0x4000>& vram, const std::array<uint8_t, 160>& oam) noexcept;
    Frame frame_{};
    std::array<uint8_t, 12> registers_{};
    std::array<uint8_t, 64> bg_palette_{}, obj_palette_{};
    uint8_t bg_index_ = 0, obj_index_ = 0, opri_ = 0;
    bool cgb_ = false, compatibility_ = false;
    uint16_t dot_ = 0;
    uint8_t mode_ = 0, window_line_ = 0;
    bool stat_line_ = false;
};

} // namespace emugbds::ingb
