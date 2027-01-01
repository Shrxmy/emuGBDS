#include "emugbds/ingb/Sgb.h"
#include "emugbds/core/StateStream.h"
#include <algorithm>

namespace emugbds::ingb {
namespace {
enum Command : uint8_t {
    PAL01 = 0x00, PAL23 = 0x01, PAL03 = 0x02, PAL12 = 0x03, ATTR_BLK = 0x04, ATTR_LIN = 0x05, ATTR_DIV = 0x06,
    ATTR_CHR = 0x07, PAL_SET = 0x0A, PAL_TRN = 0x0B, MLT_REQ = 0x11, CHR_TRN = 0x13, PCT_TRN = 0x14,
    ATTR_TRN = 0x15, ATTR_SET = 0x16, MASK_EN = 0x17,
};
enum Mask : uint8_t { kShow, kFreeze, kBlack, kColorZero };
}

Sgb::Sgb() {
    // Neutral grays; the adapter's own preset palettes and borders belong to its ROM.
    palettes_.fill({0x7FFF, 0x56B5, 0x294A, 0});
}

void Sgb::WriteJoypad(uint8_t before, uint8_t after) {
    // Note: SGB sends 128-bit command packets by bit-banging the joypad P14/P15 select lines.
    // Peak 1994 Nintendo hardware engineering — zero extra pins, pure chaos haha.
    before &= 0x30; after &= 0x30;
    if ((before & 0x20) == 0 && (after & 0x20) != 0) { player_ = (player_ + 1) & players_; }
    if (after == before) { return; }
    if (after == 0) { receiving_ = true; bits_ = 0; return; }
    if (!receiving_ || before != 0x30) { return; } // every bit is one line going low, with both high in between
    const bool one = after == 0x10;
    if (bits_ < 128) {
        auto& byte = command_[packets_ * 16 + bits_ / 8];
        const auto bit = static_cast<uint8_t>(1u << (bits_ % 8));
        byte = one ? byte | bit : byte & ~bit;
        ++bits_;
        return;
    }
    receiving_ = false;
    if (one) { packets_ = 0; return; } // no stop bit: not a packet
    if (++packets_ < (command_[0] & 7)) { return; }
    // Bytes behind the command must not be what a longer one left there.
    std::fill(command_.begin() + packets_ * 16, command_.end(), uint8_t{0});
    packets_ = 0;
    if ((command_[0] & 7) != 0) { Run(); }
}

void Sgb::Run() {
    const auto command = static_cast<uint8_t>(command_[0] >> 3);
    switch (command) {
    case PAL01: SetPalettes(0, 1); break;
    case PAL23: SetPalettes(2, 3); break;
    case PAL03: SetPalettes(0, 3); break;
    case PAL12: SetPalettes(1, 2); break;
    case ATTR_BLK: AttributeBlocks(); break;
    case ATTR_LIN: AttributeLines(); break;
    case ATTR_DIV: AttributeDivide(); break;
    case ATTR_CHR: AttributeCharacters(); break;
    case PAL_SET:
        for (unsigned i = 0; i < 4; ++i) {
            const auto from = system_palettes_.begin() + (Word(1 + i * 2) & 511) * 4;
            std::copy(from, from + 4, palettes_[i].begin());
        }
        if ((command_[9] & 0x80) != 0) { ApplyAttributeFile(command_[9] & 63); }
        if ((command_[9] & 0x40) != 0) { mask_ = kShow; }
        break;
    case ATTR_SET:
        ApplyAttributeFile(command_[1] & 63);
        if ((command_[1] & 0x40) != 0) { mask_ = kShow; }
        break;
    case PAL_TRN: case CHR_TRN: case PCT_TRN: case ATTR_TRN:
        // The data is the next whole picture, so the one being drawn now has to end first.
        transfer_ = command; transfer_target_ = command_[1] & 1; transfer_wait_ = 2;
        break;
    case MLT_REQ:
        players_ = (command_[1] & 1) != 0 ? command_[1] & 3 : 0;
        player_ &= players_;
        break;
    case MASK_EN: mask_ = command_[1] & 3; break;
    default: break; // sound, SNES programs and SNES sprites need the console behind the adapter
    }
}

void Sgb::SetPalettes(unsigned first, unsigned second) {
    palettes_[0][0] = Word(1);
    for (unsigned i = 0; i < 3; ++i) {
        palettes_[first][i + 1] = Word(3 + i * 2);
        palettes_[second][i + 1] = Word(9 + i * 2);
    }
}

void Sgb::ApplyAttributeFile(unsigned number) {
    if (number >= kAtfCount) { return; }
    for (unsigned i = 0; i < attributes_.size(); ++i) {
        attributes_[i] = (attribute_files_[number * kAtfBytes + i / 4] >> (6 - i % 4 * 2)) & 3;
    }
}

void Sgb::AttributeBlocks() {
    const unsigned count = std::min<unsigned>(command_[1], (command_.size() - 2) / 6);
    for (unsigned n = 0; n < count; ++n) {
        const uint8_t* set = &command_[2 + n * 6];
        const bool inside = (set[0] & 1) != 0, outside = (set[0] & 4) != 0;
        bool edge = (set[0] & 2) != 0;
        const uint8_t inner = set[1] & 3, outer = (set[1] >> 4) & 3;
        uint8_t line = (set[1] >> 2) & 3;
        // On its own, the inside or the outside takes the line around the block with it.
        if (!edge && inside != outside) { edge = true; line = inside ? inner : outer; }
        const unsigned x1 = set[2] & 31, y1 = set[3] & 31, x2 = set[4] & 31, y2 = set[5] & 31;
        for (unsigned y = 0; y < kRows; ++y) {
            for (unsigned x = 0; x < kColumns; ++x) {
                auto& tile = attributes_[y * kColumns + x];
                if (x < x1 || x > x2 || y < y1 || y > y2) { if (outside) { tile = outer; } }
                else if (x > x1 && x < x2 && y > y1 && y < y2) { if (inside) { tile = inner; } }
                else if (edge) { tile = line; }
            }
        }
    }
}

void Sgb::AttributeLines() {
    const unsigned count = std::min<unsigned>(command_[1], command_.size() - 2);
    for (unsigned n = 0; n < count; ++n) {
        const uint8_t set = command_[2 + n], palette = (set >> 5) & 3;
        const unsigned at = set & 31;
        if ((set & 0x80) != 0) {
            for (unsigned x = 0; x < kColumns && at < kRows; ++x) { attributes_[at * kColumns + x] = palette; }
        } else {
            for (unsigned y = 0; y < kRows && at < kColumns; ++y) { attributes_[y * kColumns + at] = palette; }
        }
    }
}

void Sgb::AttributeDivide() {
    const uint8_t colors = command_[1];
    const unsigned at = command_[2] & 31;
    for (unsigned i = 0; i < attributes_.size(); ++i) {
        const unsigned position = (colors & 0x40) != 0 ? i / kColumns : i % kColumns;
        attributes_[i] = (colors >> (position < at ? 2 : position == at ? 4 : 0)) & 3;
    }
}

void Sgb::AttributeCharacters() {
    unsigned x = command_[1], y = command_[2];
    const unsigned count = std::min<unsigned>({Word(3), static_cast<unsigned>(attributes_.size()), static_cast<unsigned>(command_.size() - 6) * 4});
    for (unsigned n = 0; n < count && x < kColumns && y < kRows; ++n) {
        attributes_[y * kColumns + x] = (command_[6 + n / 4] >> (6 - n % 4 * 2)) & 3;
        if (command_[5] == 0) { if (++x == kColumns) { x = 0; ++y; } }
        else if (++y == kRows) { y = 0; ++x; }
    }
}

void Sgb::EndFrame(const Ppu::Frame& frame) {
    std::array<uint8_t, Ppu::kWidth * Ppu::kHeight> shades;
    // The PPU's four grays are 85 apart.
    std::transform(frame.begin(), frame.end(), shades.begin(), [](uint32_t pixel) { return static_cast<uint8_t>(3 - (pixel & 0xFF) / 85); });
    if (mask_ != kFreeze) { screen_ = shades; }
    if (transfer_wait_ == 0 || --transfer_wait_ != 0) { return; }

    // The picture's first 256 tiles are 4 KiB of data, read off the video signal and not from VRAM.
    std::array<uint8_t, 0x1000> data{};
    for (unsigned i = 0; i < data.size() / 2; ++i) {
        const unsigned tile = i / 8, row = (tile / kColumns * 8 + i % 8) * Ppu::kWidth + tile % kColumns * 8;
        for (unsigned x = 0; x < 8; ++x) {
            data[i * 2] = static_cast<uint8_t>((data[i * 2] << 1) | (shades[row + x] & 1));
            data[i * 2 + 1] = static_cast<uint8_t>((data[i * 2 + 1] << 1) | (shades[row + x] >> 1));
        }
    }
    const auto words = [&data](auto& out, unsigned at) {
        for (auto& word : out) { word = static_cast<uint16_t>(data[at] | (data[at + 1] << 8)); at += 2; }
    };
    switch (transfer_) {
    case PAL_TRN: words(system_palettes_, 0); break;
    case CHR_TRN: std::copy(data.begin(), data.end(), tiles_.begin() + transfer_target_ * 0x1000); has_tiles_ = true; break;
    case PCT_TRN: words(map_, 0); words(border_palettes_, 0x800); has_map_ = true; break;
    default: std::copy_n(data.begin(), attribute_files_.size(), attribute_files_.begin()); break;
    }
}

void Sgb::Compose(bool border) {
    border = border && has_tiles_ && has_map_;
    const unsigned width = border ? kWidth : Ppu::kWidth, height = border ? kHeight : Ppu::kHeight;
    const uint32_t backdrop = Rgb555(palettes_[0][0]);
    picture_.assign(static_cast<size_t>(width) * height, backdrop);

    std::array<uint32_t, 16> colors{};
    for (unsigned i = 0; i < 16; ++i) { colors[i] = i % 4 == 0 ? backdrop : Rgb555(palettes_[i / 4][i % 4]); }
    const unsigned left = (width - Ppu::kWidth) / 2, top = (height - Ppu::kHeight) / 2;
    for (unsigned y = 0; y < Ppu::kHeight && mask_ != kColorZero; ++y) {
        for (unsigned x = 0; x < Ppu::kWidth; ++x) {
            picture_[(top + y) * width + left + x] = mask_ == kBlack ? 0xFF000000u :
                colors[attributes_[y / 8 * kColumns + x / 8] * 4 + screen_[y * Ppu::kWidth + x]];
        }
    }
    if (!border) { return; }
    for (unsigned y = 0; y < kHeight; ++y) {
        for (unsigned x = 0; x < kWidth; ++x) {
            const uint16_t entry = map_[y / 8 * 32 + x / 8];
            const unsigned row = (entry & 0x8000) != 0 ? 7 - y % 8 : y % 8, bit = (entry & 0x4000) != 0 ? x % 8 : 7 - x % 8;
            const uint8_t* planes = &tiles_[(entry & 0xFF) * 32 + row * 2];
            const unsigned color = ((planes[0] >> bit) & 1) | (((planes[1] >> bit) & 1) << 1) |
                (((planes[16] >> bit) & 1) << 2) | (((planes[17] >> bit) & 1) << 3);
            // Color 0 is a hole; anything else covers the game too, which some borders make use of.
            if (color != 0) { picture_[y * kWidth + x] = Rgb555(border_palettes_[((entry >> 10) & 3) * 16 + color]); }
        }
    }
}

void Sgb::SyncState(core::StateStream& s) {
    s.Value(command_); s.Value(palettes_); s.Value(system_palettes_); s.Value(attributes_); s.Value(attribute_files_);
    s.Value(tiles_); s.Value(map_); s.Value(border_palettes_); s.Value(screen_);
    s.Value(bits_); s.Value(packets_); s.Value(transfer_); s.Value(transfer_target_); s.Value(transfer_wait_);
    s.Value(mask_); s.Value(players_); s.Value(player_);
    s.Value(receiving_); s.Value(has_tiles_); s.Value(has_map_);
    const auto two_bits = [](uint8_t value) { return value < 4; };
    s.Require(std::all_of(attributes_.begin(), attributes_.end(), two_bits) && std::all_of(screen_.begin(), screen_.end(), two_bits));
    s.Require(bits_ <= 128 && packets_ < 7 && transfer_target_ < 2 && transfer_wait_ <= 2);
    s.Require(mask_ < 4 && players_ < 4 && players_ != 2 && (player_ & ~players_) == 0);
}

} // namespace emugbds::ingb
