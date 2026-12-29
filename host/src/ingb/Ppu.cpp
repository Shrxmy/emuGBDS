#include "emugbds/ingb/Ppu.h"
#include "emugbds/core/StateStream.h"
#include <algorithm>

namespace emugbds::ingb {
namespace {
constexpr uint32_t kShades[] = {0xFFFFFFFFu, 0xFFAAAAAAu, 0xFF555555u, 0xFF000000u};
uint32_t Shade(uint8_t palette, unsigned color) noexcept { return kShades[(palette >> (color * 2)) & 3]; }
}

void Ppu::Reset() noexcept {
    registers_.fill(0); frame_.fill(kShades[0]);
    dot_ = 0; mode_ = 0; window_line_ = 0; stat_line_ = false;
}

uint8_t Ppu::Read8(uint16_t address) const noexcept {
    if (address == 0xFF41) {
        return static_cast<uint8_t>(0x80 | registers_[1] | mode_ | (registers_[4] == registers_[5] ? 4 : 0));
    }
    return registers_[address - 0xFF40];
}

uint8_t Ppu::StatEdge() noexcept {
    const auto stat = registers_[1];
    const bool line = enabled() && (((stat & 0x40) != 0 && registers_[4] == registers_[5]) ||
        (mode_ == 0 && (stat & 8) != 0) || (mode_ == 1 && (stat & 0x10) != 0) ||
        (mode_ == 2 && (stat & 0x20) != 0));
    const bool rising = line && !stat_line_; stat_line_ = line;
    return rising ? 2 : 0;
}

uint8_t Ppu::Write8(uint16_t address, uint8_t value) noexcept {
    if (address == 0xFF44) { return 0; }
    const bool was_enabled = enabled();
    registers_[address - 0xFF40] = address == 0xFF41 ? value & 0x78 : value;
    if (address == 0xFF40 && was_enabled != enabled()) {
        dot_ = 0; registers_[4] = 0; window_line_ = 0; mode_ = enabled() ? 2 : 0;
        if (!enabled()) { frame_.fill(kShades[0]); }
    }
    return StatEdge();
}

uint8_t Ppu::TickM(const std::array<uint8_t, 0x2000>& vram, const std::array<uint8_t, 160>& oam) noexcept {
    if (!enabled()) { return 0; }
    uint8_t irq = 0;
    dot_ += 4;
    if (dot_ == 456) {
        dot_ = 0;
        if (++registers_[4] == 154) { registers_[4] = 0; }
        if (registers_[4] == 144) { irq |= 1; window_line_ = 0; }
        mode_ = registers_[4] >= 144 ? 1 : 2;
    } else if (registers_[4] < 144) {
        if (dot_ == 80) { mode_ = 3; }
        else if (dot_ == 252) { DrawLine(vram, oam); mode_ = 0; }
    }
    return irq | StatEdge();
}

void Ppu::DrawLine(const std::array<uint8_t, 0x2000>& vram, const std::array<uint8_t, 160>& oam) noexcept {
    const auto lcdc = registers_[0];
    const unsigned ly = registers_[4];
    std::array<uint8_t, kWidth> background{};
    const int window_x = static_cast<int>(registers_[11]) - 7;
    const bool window = (lcdc & 0x21) == 0x21 && ly >= registers_[10] && window_x < 160;
    for (unsigned x = 0; x < kWidth; ++x) {
        unsigned color = 0;
        if ((lcdc & 1) != 0) {
            const bool in_window = window && static_cast<int>(x) >= window_x;
            const unsigned px = in_window ? static_cast<unsigned>(static_cast<int>(x) - window_x) : (x + registers_[3]) & 255;
            const unsigned py = in_window ? window_line_ : (ly + registers_[2]) & 255;
            const unsigned map = ((lcdc & (in_window ? 0x40 : 8)) != 0) ? 0x1C00 : 0x1800;
            const auto tile = vram[map + (py / 8) * 32 + px / 8];
            const int base = (lcdc & 0x10) != 0 ? tile * 16 : 0x1000 + static_cast<int8_t>(tile) * 16;
            const auto row = static_cast<unsigned>(base) + (py & 7) * 2;
            const auto bit = 7 - (px & 7);
            color = ((vram[row] >> bit) & 1) | (((vram[row + 1] >> bit) & 1) << 1);
        }
        background[x] = static_cast<uint8_t>(color);
        frame_[ly * kWidth + x] = Shade(registers_[7], color);
    }
    if (window) { ++window_line_; }
    if ((lcdc & 2) == 0) { return; }
    const int height = (lcdc & 4) != 0 ? 16 : 8;
    std::array<unsigned, 10> sprites{};
    unsigned count = 0;
    for (unsigned i = 0; i < 40 && count < 10; ++i) {
        const int y = static_cast<int>(oam[i * 4]) - 16;
        if (static_cast<int>(ly) >= y && static_cast<int>(ly) < y + height) { sprites[count++] = i; }
    }
    std::sort(sprites.begin(), sprites.begin() + count, [&](unsigned a, unsigned b) {
        return oam[a * 4 + 1] != oam[b * 4 + 1] ? oam[a * 4 + 1] < oam[b * 4 + 1] : a < b;
    });
    for (unsigned x = 0; x < kWidth; ++x) {
        for (unsigned n = 0; n < count; ++n) {
            const auto i = sprites[n] * 4;
            const int sx = static_cast<int>(oam[i + 1]) - 8;
            if (static_cast<int>(x) < sx || static_cast<int>(x) >= sx + 8) { continue; }
            const auto flags = oam[i + 3];
            unsigned row = ly + 16 - oam[i];
            if ((flags & 0x40) != 0) { row = height - 1 - row; }
            unsigned column = static_cast<unsigned>(static_cast<int>(x) - sx);
            if ((flags & 0x20) == 0) { column = 7 - column; }
            const unsigned tile = height == 16 ? oam[i + 2] & 0xFE : oam[i + 2];
            const unsigned offset = tile * 16 + row * 2;
            const unsigned color = ((vram[offset] >> column) & 1) | (((vram[offset + 1] >> column) & 1) << 1);
            if (color == 0) { continue; }
            // A hidden winning sprite still owns the pixel; a lower-priority sprite cannot replace it.
            if ((flags & 0x80) == 0 || background[x] == 0) {
                frame_[ly * kWidth + x] = Shade(registers_[(flags & 0x10) != 0 ? 9 : 8], color);
            }
            break;
        }
    }
}

void Ppu::SyncState(core::StateStream& s) {
    s.Tag("GBPP"); s.Value(registers_); s.Value(frame_); s.Value(dot_);
    s.Value(mode_); s.Value(window_line_); s.Value(stat_line_);
    s.Require(dot_ < 456 && dot_ % 4 == 0 && mode_ <= 3 && registers_[4] < 154 && window_line_ <= 144);
    s.Require((registers_[1] & ~0x78) == 0);
}

} // namespace emugbds::ingb
