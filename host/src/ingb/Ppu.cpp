#include "emugbds/ingb/Ppu.h"
#include "emugbds/core/StateStream.h"
#include <algorithm>

namespace emugbds::ingb {
namespace {
constexpr uint32_t kShades[] = {0xFFFFFFFFu, 0xFFAAAAAAu, 0xFF555555u, 0xFF000000u};
uint32_t Shade(uint8_t palette, unsigned color) noexcept { return kShades[(palette >> (color * 2)) & 3]; }
}

void Ppu::Reset() noexcept {
    bg_palette_.fill(0xFF); obj_palette_.fill(0xFF); bg_index_ = 0; obj_index_ = 0; opri_ = 0;
    registers_.fill(0); frame_.fill(kShades[0]);
    dot_ = 0; mode_ = 0; window_line_ = 0; stat_line_ = false;
}

uint8_t Ppu::Read8(uint16_t address) const noexcept {
    if (address >= 0xFF68) {
        if (!cgb_) { return 0xFF; }
        switch (address) {
        case 0xFF68: return bg_index_ | 0x40;
        case 0xFF69: return bg_palette_[bg_index_ & 63];
        case 0xFF6A: return obj_index_ | 0x40;
        case 0xFF6B: return obj_palette_[obj_index_ & 63];
        default: return opri_ | 0xFE;
        }
    }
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
    if (address >= 0xFF68) {
        if (!cgb_) { return 0; }
        if (address == 0xFF68) { bg_index_ = value & 0xBF; }
        else if (address == 0xFF6A) { obj_index_ = value & 0xBF; }
        else if (address == 0xFF6C) { opri_ = value & 1; }
        else {
            auto& index = address == 0xFF69 ? bg_index_ : obj_index_;
            auto& palette = address == 0xFF69 ? bg_palette_ : obj_palette_;
            palette[index & 63] = value;
            if ((index & 0x80) != 0) { index = 0x80 | ((index + 1) & 63); }
        }
        return 0;
    }
    if (address == 0xFF44) { return 0; }
    const bool was_enabled = enabled();
    registers_[address - 0xFF40] = address == 0xFF41 ? value & 0x78 : value;
    if (address == 0xFF40 && was_enabled != enabled()) {
        dot_ = 0; registers_[4] = 0; window_line_ = 0; mode_ = enabled() ? 2 : 0;
        if (!enabled()) { frame_.fill(kShades[0]); }
    }
    return StatEdge();
}

uint8_t Ppu::TickM(const std::array<uint8_t, 0x4000>& vram, const std::array<uint8_t, 160>& oam, unsigned dots) noexcept {
    if (!enabled()) { return 0; }
    uint8_t irq = 0;
    for (unsigned tick = 0; tick < dots; ++tick) {
        ++dot_;
        if (dot_ == 456) {
            dot_ = 0;
            if (++registers_[4] == 154) { registers_[4] = 0; }
            if (registers_[4] == 144) { irq |= 1; window_line_ = 0; }
            mode_ = registers_[4] >= 144 ? 1 : 2;
        } else if (registers_[4] < 144) {
            if (dot_ == 80) { mode_ = 3; }
            else if (dot_ == 252) { DrawLine(vram, oam); mode_ = 0; }
        }
        irq |= StatEdge();
    }
    return irq;
}

void Ppu::DrawLine(const std::array<uint8_t, 0x4000>& vram, const std::array<uint8_t, 160>& oam) noexcept {
    const auto lcdc = registers_[0];
    const unsigned ly = registers_[4];
    const bool color_mode = cgb_ && !compatibility_;
    std::array<uint8_t, kWidth> background{}, priority{};
    const int window_x = static_cast<int>(registers_[11]) - 7;
    const bool window = (lcdc & 0x20) != 0 && (color_mode || (lcdc & 1) != 0) && ly >= registers_[10] && window_x < 160;
    for (unsigned x = 0; x < kWidth; ++x) {
        unsigned color = 0, palette = 0;
        if (color_mode || (lcdc & 1) != 0) {
            const bool in_window = window && static_cast<int>(x) >= window_x;
            const unsigned px = in_window ? static_cast<unsigned>(static_cast<int>(x) - window_x) : (x + registers_[3]) & 255;
            const unsigned py = in_window ? window_line_ : (ly + registers_[2]) & 255;
            const unsigned map = ((lcdc & (in_window ? 0x40 : 8)) != 0) ? 0x1C00 : 0x1800;
            const auto map_offset = map + (py / 8) * 32 + px / 8;
            const auto tile = vram[map_offset];
            const auto attr = color_mode ? vram[0x2000 + map_offset] : 0;
            palette = attr & 7; priority[x] = attr & 0x80;
            const int base = (lcdc & 0x10) != 0 ? tile * 16 : 0x1000 + static_cast<int8_t>(tile) * 16;
            const auto row = static_cast<unsigned>(base) + ((attr & 0x40) != 0 ? 7 - (py & 7) : py & 7) * 2 + ((attr & 8) != 0 ? 0x2000 : 0);
            const auto bit = (attr & 0x20) != 0 ? px & 7 : 7 - (px & 7);
            color = ((vram[row] >> bit) & 1) | (((vram[row + 1] >> bit) & 1) << 1);
        }
        background[x] = static_cast<uint8_t>(color);
        frame_[ly * kWidth + x] = cgb_ ? Color(false, palette, color_mode ? color : (registers_[7] >> (color * 2)) & 3) : Shade(registers_[7], color);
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
    if (!color_mode || opri_ != 0) {
        std::sort(sprites.begin(), sprites.begin() + count, [&](unsigned a, unsigned b) {
            return oam[a * 4 + 1] != oam[b * 4 + 1] ? oam[a * 4 + 1] < oam[b * 4 + 1] : a < b;
        });
    }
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
            const unsigned offset = tile * 16 + row * 2 + (color_mode && (flags & 8) != 0 ? 0x2000 : 0);
            const unsigned color = ((vram[offset] >> column) & 1) | (((vram[offset + 1] >> column) & 1) << 1);
            if (color == 0) { continue; }
            // A hidden winning sprite still owns the pixel; a lower-priority sprite cannot replace it.
            if (background[x] == 0 || (color_mode && (lcdc & 1) == 0) || ((flags & 0x80) == 0 && priority[x] == 0)) {
                const unsigned dmg_palette = (flags & 0x10) != 0 ? 1 : 0;
                frame_[ly * kWidth + x] = cgb_ ? Color(true, color_mode ? flags & 7 : dmg_palette,
                    color_mode ? color : (registers_[8 + dmg_palette] >> (color * 2)) & 3) : Shade(registers_[8 + dmg_palette], color);
            }
            break;
        }
    }
}

uint32_t Ppu::Color(bool object, unsigned palette, unsigned color) const noexcept {
    const auto& ram = object ? obj_palette_ : bg_palette_;
    const auto index = palette * 8 + color * 2;
    const unsigned rgb = ram[index] | (ram[index + 1] << 8);
    const auto expand = [](unsigned c) { return (c << 3) | (c >> 2); };
    return 0xFF000000u | expand(rgb & 31) | (expand((rgb >> 5) & 31) << 8) | (expand((rgb >> 10) & 31) << 16);
}

void Ppu::SyncState(core::StateStream& s) {
    s.Tag("GBPP");
    s.Value(bg_palette_); s.Value(obj_palette_); s.Value(bg_index_); s.Value(obj_index_); s.Value(opri_);
    s.Value(cgb_); s.Value(compatibility_); s.Require(opri_ <= 1);
    s.Value(registers_); s.Value(frame_); s.Value(dot_);
    s.Value(mode_); s.Value(window_line_); s.Value(stat_line_);
    s.Require(dot_ < 456 && dot_ % 2 == 0 && mode_ <= 3 && registers_[4] < 154 && window_line_ <= 144);
    s.Require((registers_[1] & ~0x78) == 0);
}

} // namespace emugbds::ingb
