#include "emugbds/ingba/Core.h"
#include "emugbds/ingba/MemoryConstants.h"
#include "emugbds/ingba/VideoConstants.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace emugbds::ingba {
namespace {

constexpr uint32_t kWidth = 240u;
constexpr uint32_t kHeight = 160u;
constexpr uint32_t kObjVramOffset = 0x10000u;

// A line pixel is 0 (transparent) or a colour with its layer in the top byte. The layer bits are
// BLDCNT's target bits and WININ's enable bits, so both registers mask pixels directly.
constexpr uint32_t kLayerShift = 24u;
constexpr uint32_t kObjLayer = 0x10u << kLayerShift;
constexpr uint32_t kBackdropLayer = 0x20u << kLayerShift;
constexpr uint32_t kEffectsWindowBit = 0x20u << kLayerShift;
constexpr uint32_t kSemiTransparent = 0x40u << kLayerShift;

using Line = std::array<uint32_t, kWidth>;

constexpr std::array<std::array<uint8_t, 2u>, 12u> kObjSizes = {{
    {{8u, 8u}}, {{16u, 16u}}, {{32u, 32u}}, {{64u, 64u}},
    {{16u, 8u}}, {{32u, 8u}}, {{32u, 16u}}, {{64u, 32u}},
    {{8u, 16u}}, {{8u, 32u}}, {{16u, 32u}}, {{32u, 64u}},
}};

template <typename T>
T Load(const uint8_t* bytes) {
    T value;
    std::memcpy(&value, bytes, sizeof(value));
    return value;
}

// The hardware mixes 5-bit intensities; colours here are 5-bit values expanded to 8.
constexpr uint32_t Expand(uint32_t color5) {
    return (color5 << 3u) | ((color5 >> 2u) & 0x070707u);
}

// I = MIN(31, I1st*EVA + I2nd*EVB), with red and blue side by side and green on its own.
uint32_t MixColors(uint32_t first, uint32_t second, uint32_t eva, uint32_t evb) {
    const auto mix = [&](uint32_t mask) {
        const uint32_t sum = ((((first >> 3u) & mask) * eva + ((second >> 3u) & mask) * evb) >> 4u) & (mask | (mask << 1u));
        const uint32_t overflow = sum & ~mask;
        return (sum | (overflow - (overflow >> 5u))) & mask;
    };
    return Expand(mix(0x1F001Fu) | mix(0x001F00u));
}

uint32_t FadeColor(uint32_t color, uint32_t target5, uint32_t evy) {
    uint32_t result = 0u;
    for (uint32_t shift = 3u; shift < 24u; shift += 8u) {
        const uint32_t c = (color >> shift) & 31u;
        const uint32_t faded = target5 != 0u ? c + (((31u - c) * evy) >> 4u) : c - ((c * evy) >> 4u);
        result |= faded << (shift - 3u);
    }
    return Expand(result);
}

bool InWindowAxis(uint32_t coordinate, uint16_t range) {
    const uint32_t start = range >> 8u;
    const uint32_t end = range & 0xFFu;
    return start <= end ? coordinate >= start && coordinate < end : coordinate >= start || coordinate < end;
}

void FillWindow(Line& window, uint16_t range, uint32_t value) {
    const uint32_t start = std::min<uint32_t>(range >> 8u, kWidth);
    const uint32_t end = std::min<uint32_t>(range & 0xFFu, kWidth);
    if (static_cast<uint32_t>(range >> 8u) <= (range & 0xFFu)) {
        std::fill(window.begin() + start, window.begin() + std::max(start, end), value);
    } else {
        std::fill(window.begin(), window.begin() + end, value);
        std::fill(window.begin() + start, window.end(), value);
    }
}

// Whole-line passes. __restrict lets the compiler run them several pixels at a time.
void CopyWhereOpaque(uint32_t* __restrict dst, const uint32_t* __restrict src, const uint32_t* __restrict line) {
    for (uint32_t x = 0u; x < kWidth; ++x) {
        const uint32_t transparent = line[x] == 0u ? 0xFFFFFFFFu : 0u;
        dst[x] = (dst[x] & transparent) | (src[x] & ~transparent);
    }
}

void KeepInWindow(uint32_t* __restrict line, const uint32_t* __restrict window, uint32_t layer) {
    for (uint32_t x = 0u; x < kWidth; ++x) {
        line[x] = (window[x] & layer) != 0u ? line[x] : 0u;
    }
}

// Draws one text BG line, `y` lines into the scrolled map. Returns where screen x=0 landed in `out`,
// which has room for the partly visible tiles at both ends, or null when the line is all transparent.
uint32_t* DrawTextBg(const uint8_t* vram, uint16_t cnt, uint32_t hofs, uint32_t y, const uint32_t* palette, uint32_t layer,
    std::array<uint32_t, kWidth + 8u>& out) {
    const uint32_t char_base = ((cnt >> 2u) & 3u) * 0x4000u;
    const uint32_t size = cnt >> 14u;
    const bool wide = (size & 1u) != 0u;
    y &= (size & 2u) != 0u ? 511u : 255u;
    const uint32_t block_y = y >> 8u;
    const uint8_t* map = vram + ((cnt >> 8u) & 0x1Fu) * 0x800u + block_y * (wide ? 0x1000u : 0x800u) + ((y & 255u) >> 3u) * 64u;
    const uint32_t row = y & 7u;
    const bool color_256 = (cnt & 0x80u) != 0u;
    uint32_t column = hofs >> 3u;
    bool drawn = false;

    for (uint32_t x = 0u; x < out.size(); x += 8u, ++column) {
        const uint32_t map_offset = (column & 31u) * 2u + (wide && (column & 32u) != 0u ? 0x800u : 0u);
        const uint16_t entry = Load<uint16_t>(map + map_offset);
        const uint32_t tile_row = (entry & 0x800u) != 0u ? 7u - row : row;
        const uint32_t flip = (entry & 0x400u) != 0u ? 7u : 0u;
        uint32_t* tile = out.data() + x;
        if (color_256) {
            const uint32_t offset = char_base + (entry & 0x3FFu) * 64u + tile_row * 8u;
            // shortcut: tiles past the 64 KiB of BG VRAM are blank as on the DS; a GBA shows map-coloured stripes.
            const uint64_t pixels = offset < kObjVramOffset ? Load<uint64_t>(vram + offset) : 0u;
            drawn |= pixels != 0u;
            for (uint32_t i = 0u; i < 8u; ++i) {
                const uint32_t index = static_cast<uint32_t>(pixels >> (i * 8u)) & 0xFFu;
                tile[i ^ flip] = index != 0u ? palette[index] | layer : 0u;
            }
        } else {
            const uint32_t offset = char_base + (entry & 0x3FFu) * 32u + tile_row * 4u;
            uint32_t pixels = offset < kObjVramOffset ? Load<uint32_t>(vram + offset) : 0u;
            if (pixels == 0u) {
                std::fill_n(tile, 8u, 0u);
                continue;
            }
            drawn = true;
            const uint32_t* bank = palette + (entry >> 12u) * 16u;
            for (uint32_t i = 0u; i < 8u; ++i, pixels >>= 4u) {
                const uint32_t index = pixels & 15u;
                tile[i ^ flip] = index != 0u ? bank[index] | layer : 0u;
            }
        }
    }
    return drawn ? out.data() + (hofs & 7u) : nullptr;
}

} // namespace

// What happens in a line, in order. The flags change first, the interrupts follow (measured by nba-emu's ppu/status-irq-dma).
enum LcdStep : uint32_t { kLineStart, kVCountCompare, kVBlankInterrupt, kVCountInterrupt, kHBlankStart, kHBlankInterrupt, kLcdSteps };
const std::array<uint32_t, kLcdSteps> kLcdStepCycles = {0u, 1u, 2u, 3u, 1007u, 1009u};

void Core::ScheduleLcd() noexcept {
    const auto now = static_cast<uint32_t>(bus_.now() - line_start_);
    lcd_step_ = kLineStart;
    for (uint32_t step = kLcdSteps; step-- > kVCountCompare;) {
        if (kLcdStepCycles[step] > now) {
            lcd_step_ = step;
        }
    }
    bus_.SetLineStart(line_start_);
    bus_.SetLcdEvent(line_start_ + (lcd_step_ == kLineStart ? kCyclesPerScanline : kLcdStepCycles[lcd_step_]));
}


void Core::RestoreLcd(uint32_t frame_cycle, bool from_older_state) noexcept {
    line_ = frame_cycle / kCyclesPerScanline;
    line_start_ = bus_.now() - frame_cycle % kCyclesPerScanline;
    ScheduleLcd();
    if (from_older_state) { // before version 13 a line had two steps, at 0 and 1006
        vcount_matched_ = false;
        const bool hblank = (bus_.Io16(kDispStatAddress) & kDispStatHBlank) != 0u;
        lcd_step_ = hblank ? kLineStart : kHBlankStart;
        bus_.SetLcdEvent(line_start_ + (hblank ? kCyclesPerScanline : kLcdStepCycles[kHBlankStart]));
    }
}


void Core::OnLcdEvent() {
    const uint16_t dispstat = bus_.Io16(kDispStatAddress);
    const auto line = static_cast<uint16_t>(line_);
    switch (lcd_step_) {
    case kLineStart: {
        line_start_ += kCyclesPerScanline;
        line_ = (line_ + 1u) % kTotalScanlines;
        layers_lately_ = (layers_lately_ << 8u) | LayersOn();
        const bool vblank = line_ >= kVisibleScanlines && line_ != kTotalScanlines - 1u; // GBATEK: not set in line 227
        bus_.SetLcdStatus(static_cast<uint16_t>(line_), vblank, false, (dispstat & kDispStatVCounter) != 0u);
        if (line_ == kVisibleScanlines) {
            bus_.TriggerDmaTiming(1u);
        } else if (line_ == 0u) {
            frame_ended_ = true;
            bus_.PauseDma(true);
            bus_.StartVideoCapture();
        }
        if (line_ == kVisibleScanlines + 2u) {
            bus_.StopVideoCapture(); // it runs in lines 2-161 and stops itself in line 162
        } else if (line_ >= 2u && line_ < kVisibleScanlines + 2u) {
            bus_.TriggerDmaTiming(3u);
        }
        break;
    }
    case kVCountCompare: {
        const bool matched = line_ == static_cast<uint32_t>(dispstat >> 8u);
        vcount_matched_ = matched;
        bus_.SetLcdStatus(line, (dispstat & kDispStatVBlank) != 0u, false, matched);
        break;
    }
    case kVBlankInterrupt:
        if (line_ < kVisibleScanlines) { // in the same cycle
            ReloadAffineReferences(static_cast<uint8_t>(bus_.ConsumeAffineWrites() | (line_ == 0u ? 0x0Fu : 0u)));
        }
        if (line_ == kVisibleScanlines && (dispstat & kDispStatVBlankIrqEnable) != 0u) {
            bus_.SetInterruptRequest(0x0001u);
        }
        break;
    case kVCountInterrupt:
        if (vcount_matched_ && (dispstat & kDispStatVCounterIrqEnable) != 0u) {
            bus_.SetInterruptRequest(0x0004u);
        }
        break;
    case kHBlankStart:
        if (line_ < kVisibleScanlines) {
            // The line is drawn by now; what H-Blank code changes belongs to the next one.
            DrawLine(line_, kWidth, bus_.video_registers());
            bus_.TriggerDmaTiming(2u);
        }
        bus_.SetLcdStatus(line, (dispstat & kDispStatVBlank) != 0u, true, (dispstat & kDispStatVCounter) != 0u);
        break;
    default:
        if ((dispstat & kDispStatHBlankIrqEnable) != 0u) {
            bus_.SetInterruptRequest(0x0002u);
        }
        break;
    }
    ScheduleLcd();
}


void Core::CompareVCount() {
    const uint16_t dispstat = bus_.Io16(kDispStatAddress);
    const bool matched = line_ == static_cast<uint32_t>(dispstat >> 8u);
    const bool before = (dispstat & kDispStatVCounter) != 0u;
    if (matched == before) {
        return;
    }
    bus_.SetLcdStatus(static_cast<uint16_t>(line_), (dispstat & kDispStatVBlank) != 0u, (dispstat & kDispStatHBlank) != 0u, matched);
    if (matched && (dispstat & kDispStatVCounterIrqEnable) != 0u) {
        bus_.SetInterruptRequest(0x0004u);
    }
}


// GBATEK "Internal Reference Point Registers": BGxX/Y are copied when a frame starts, or a line after they were written
// (nba-emu's hw-test ppu/bgx: not within the line; its picture gives the cycle, counted from the start of an H-Blank DMA),
// and move by PB/PD after every line.
void Core::ReloadAffineReferences(uint8_t written) noexcept {
    const uint8_t* const io = bus_.video_registers();
    const auto reference = [io](uint32_t address) {
        return static_cast<int32_t>(Load<uint32_t>(io + (address - kIoBase)) << 4u) >> 4;
    };
    for (uint32_t i = 0u; i < 2u; ++i) {
        const uint32_t base = kBg2AffineAddress + i * 0x10u;
        if ((written & (1u << (i * 2u))) != 0u) {
            affine_x_[i] = reference(base + 8u);
        }
        if ((written & (2u << (i * 2u))) != 0u) {
            affine_y_[i] = reference(base + 12u);
        }
    }
}


void Core::RefreshVideoCaches() noexcept {
    if (bus_.ConsumePaletteWrites()) {
        const uint8_t* palette = bus_.palette();
        for (uint32_t i = 0u; i < palette_rgb_.size(); ++i) {
            palette_rgb_[i] = Bgr555ToAbgr8888(Load<uint16_t>(palette + i * 2u)) & 0x00FFFFFFu;
        }
    }
    if (!bus_.ConsumeOamWrites()) {
        return;
    }
    const uint8_t* oam = bus_.oam();
    object_count_ = 0u;
    for (uint32_t i = 0u; i < 128u; ++i) {
        const uint16_t attr0 = Load<uint16_t>(oam + i * 8u);
        const uint16_t attr1 = Load<uint16_t>(oam + i * 8u + 2u);
        const uint16_t attr2 = Load<uint16_t>(oam + i * 8u + 4u);
        const bool affine = (attr0 & 0x100u) != 0u;
        const bool bit9 = (attr0 & 0x200u) != 0u; // double size when affine, else hidden
        const uint32_t mode = (attr0 >> 10u) & 3u;
        const uint32_t size = ((attr0 >> 14u) & 3u) * 4u + (attr1 >> 14u);
        if (mode == 3u || (!affine && bit9) || size >= kObjSizes.size()) {
            continue;
        }
        VideoObject object;
        object.width = kObjSizes[size][0];
        object.height = kObjSizes[size][1];
        object.draw_width = static_cast<uint8_t>(object.width << (affine && bit9 ? 1u : 0u));
        object.draw_height = static_cast<uint8_t>(object.height << (affine && bit9 ? 1u : 0u));
        object.x = static_cast<int16_t>((attr1 & 0x1FFu) >= 256u ? (attr1 & 0x1FFu) - 512 : attr1 & 0x1FFu);
        if (object.x + object.draw_width <= 0 || object.x >= static_cast<int>(kWidth)) {
            continue;
        }
        object.y = static_cast<uint8_t>(attr0);
        object.tile = attr2 & 0x3FFu;
        object.priority = (attr2 >> 10u) & 3u;
        object.palette = static_cast<uint8_t>((attr2 >> 12u) << 4u);
        object.mode = static_cast<uint8_t>(mode);
        object.color_256 = (attr0 & 0x2000u) != 0u;
        object.mosaic = (attr0 & 0x1000u) != 0u;
        object.affine = affine;
        object.hflip = !affine && (attr1 & 0x1000u) != 0u;
        object.vflip = !affine && (attr1 & 0x2000u) != 0u;
        if (affine) {
            const uint8_t* matrix = oam + ((attr1 >> 9u) & 31u) * 32u + 6u;
            for (uint32_t p = 0u; p < 4u; ++p) {
                object.matrix[p] = Load<int16_t>(matrix + p * 8u);
            }
        }
        objects_[object_count_++] = object;
    }
}


void Core::DrawSoFar() {
    const auto line_cycle = static_cast<uint32_t>(bus_.now() - line_start_);
    // shortcut: every register but BGxX/Y takes effect at the pixel being shown. The hardware fetches backgrounds a few pixels ahead
    // and objects a line ahead; palette, OAM and VRAM writes show from the next register write or line on.
    if (line_ < kVisibleScanlines && lcd_step_ != kLineStart && lcd_step_ <= kHBlankStart && line_cycle > kDrawStartCycle) {
        const uint32_t end = std::min((line_cycle - kDrawStartCycle + 3u) / 4u, kWidth - 1u); // H-Blank finishes the line
        if (end > drawn_x_) {
            DrawLine(line_, end, bus_.video_registers());
        }
    }
}


void Core::DrawLine(uint32_t y, uint32_t end, const uint8_t* io) {
    const auto parameter = [io](uint32_t bg2_or_3, uint32_t index) {
        return static_cast<int32_t>(Load<int16_t>(io + (kBg2AffineAddress - kIoBase) + bg2_or_3 * 0x10u + index * 2u));
    };
    const int32_t first = static_cast<int32_t>(drawn_x_);
    std::array<int32_t, 2u> line_x;
    std::array<int32_t, 2u> line_y;
    for (uint32_t i = 0u; i < 2u; ++i) {
        const int32_t pa = parameter(i, 0u);
        const int32_t pc = parameter(i, 2u);
        line_x[i] = first == 0 ? affine_x_[i] : pixel_x_[i] - pa * first;
        line_y[i] = first == 0 ? affine_y_[i] : pixel_y_[i] - pc * first;
        pixel_x_[i] = line_x[i] + pa * static_cast<int32_t>(end);
        pixel_y_[i] = line_y[i] + pc * static_cast<int32_t>(end);
        if (end == kWidth) {
            affine_x_[i] += parameter(i, 1u);
            affine_y_[i] += parameter(i, 3u);
        }
    }
    drawn_x_ = end == kWidth ? 0u : end;
    if (unseen_) {
        return; // the rest only makes pixels
    }
    uint32_t* const dst = video_buffer_.data() + static_cast<size_t>(y) * kWidth;
    const auto compose = [&](uint32_t* out) {
        ComposeLine(y, io, line_x, line_y, out);
        if ((io[kGreenSwapAddress - kIoBase] & 1u) != 0u) { // GBATEK "Undocumented - Green Swap": each two dots exchange their green
            for (uint32_t x = 0u; x < kWidth; x += 2u) {
                const uint32_t difference = (out[x] ^ out[x + 1u]) & 0x0000FF00u;
                out[x] ^= difference;
                out[x + 1u] ^= difference;
            }
        }
    };
    if (first == 0 && end == kWidth) {
        compose(dst);
        return;
    }
    Line line;
    compose(line.data());
    std::copy(line.begin() + first, line.begin() + end, dst + first);
}


void Core::ComposeLine(uint32_t y, const uint8_t* io, const std::array<int32_t, 2u>& line_x, const std::array<int32_t, 2u>& line_y,
    uint32_t* dst) {
    const auto io16 = [io](uint32_t address) { return Load<uint16_t>(io + (address - kIoBase)); };
    const auto affine_parameter = [io16](uint32_t bg2_or_3, uint32_t index) {
        return static_cast<int32_t>(static_cast<int16_t>(io16(kBg2AffineAddress + bg2_or_3 * 0x10u + index * 2u)));
    };
    // A background turned on, and the picture after a forced blank, show from the third line that starts with it
    // (nba-emu's hw-test ppu/dispcnt-latch); GBATEK's "following the display of two vertical lines".
    const uint32_t lately = layers_lately_ & (layers_lately_ >> 8u) & (layers_lately_ >> 16u);
    const uint32_t dispcnt = io16(kDispCntAddress) & ~(static_cast<uint32_t>(hidden_layers_) << 8u) & (0xFFFFF0FFu | ((lately & 0x0Fu) << 8u));
    if ((dispcnt & 0x80u) != 0u || (lately & 0x80u) == 0u) { // forced blank
        std::fill_n(dst, kWidth, 0xFFFFFFFFu);
        return;
    }
    RefreshVideoCaches();
    const uint8_t* const vram = bus_.vram();
    const uint32_t mode = dispcnt & kModeMask;
    const uint16_t mosaic = io16(kMosaicAddress);

    // 1. Objects. The top-most object pixel is picked first, whatever the backgrounds do (GBATEK "The OBJ Layer").
    Line obj_color;
    std::array<uint8_t, kWidth> obj_priority;
    std::array<uint8_t, kWidth> obj_window;
    uint32_t obj_priorities = 0u; // priorities present in this line
    bool has_obj_window = false;
    bool has_semi_transparent = false;
    const bool obj_window_enabled = (dispcnt & 0x8000u) != 0u;
    if ((dispcnt & 0x1000u) != 0u && object_count_ != 0u) {
        obj_priority.fill(4u);
        obj_window.fill(0u);
        const uint32_t mosaic_h = ((mosaic >> 8u) & 15u) + 1u;
        const uint32_t mosaic_v = (mosaic >> 12u) + 1u;
        const bool one_dimensional = (dispcnt & 0x40u) != 0u;
        constexpr uint8_t kNoMosaic = 0xFFu;
        std::array<uint8_t, kWidth> obj_mosaic; // the priority of the mosaic object there, also where it is transparent
        obj_mosaic.fill(kNoMosaic);
        bool mosaic_seen = false;
        for (uint32_t i = 0u; i < object_count_; ++i) {
            const VideoObject& object = objects_[i];
            uint32_t sample_y = y;
            if (object.mosaic && mosaic_v > 1u) {
                sample_y -= sample_y % mosaic_v;
                if (sample_y < object.y && object.y < kHeight) {
                    sample_y = object.y;
                }
            }
            const uint32_t local_y = (sample_y - object.y) & 0xFFu;
            if (local_y >= object.draw_height || (object.mode == 2u && !obj_window_enabled) ||
                (mode >= 3u && object.tile < 512u)) {
                continue;
            }
            const uint32_t tile = object.color_256 && !one_dimensional ? object.tile & ~1u : object.tile;
            const uint32_t tile_bytes = object.color_256 ? 64u : 32u;
            const uint32_t row_bytes = one_dimensional ? (object.width >> 3u) * tile_bytes : 1024u;
            const uint32_t layer = kObjLayer | (object.mode == 1u ? kSemiTransparent : 0u);
            const uint32_t* palette = palette_rgb_.data() + 256u + (object.color_256 ? 0u : object.palette);
            const uint32_t start = static_cast<uint32_t>(std::max<int>(object.x, 0));
            const uint32_t end = static_cast<uint32_t>(std::min<int>(object.x + object.draw_width, kWidth));
            const auto put = [&](uint32_t x, uint32_t index) {
                if (index == 0u) {
                    return;
                }
                if (object.mode == 2u) {
                    obj_window[x] = 1u;
                    has_obj_window = true;
                } else if (object.priority < obj_priority[x]) {
                    obj_color[x] = palette[index] | layer;
                    obj_priority[x] = object.priority;
                    obj_priorities |= 1u << object.priority;
                    has_semi_transparent |= object.mode == 1u;
                }
            };
            const auto tile_row = [&](uint32_t tile_x, uint32_t source_y) {
                const uint32_t offset = tile * 32u + (source_y >> 3u) * row_bytes + tile_x * tile_bytes +
                    (source_y & 7u) * (tile_bytes >> 3u);
                return vram + kObjVramOffset + (offset & 0x7FFFu);
            };
            const auto texel = [&](const uint8_t* row, uint32_t source_x) -> uint32_t {
                return object.color_256 ? row[source_x & 7u] : (row[(source_x & 7u) >> 1u] >> ((source_x & 1u) * 4u)) & 15u;
            };
            if (object.mosaic && mosaic_h > 1u) {
                for (uint32_t x = start; x < end; ++x) {
                    obj_mosaic[x] = std::min(obj_mosaic[x], object.priority);
                }
                mosaic_seen = true;
            }
            if (!object.affine) {
                const uint32_t source_y = object.vflip ? object.height - 1u - local_y : local_y;
                const uint32_t flip = object.hflip ? object.width - 1u : 0u; // sizes are powers of two
                for (uint32_t x = start; x < end;) {
                    const uint32_t local_x = static_cast<uint32_t>(static_cast<int>(x) - object.x);
                    const uint32_t count = std::min(8u - (local_x & 7u), end - x);
                    const uint8_t* row = tile_row((local_x ^ flip) >> 3u, source_y);
                    if (Load<uint32_t>(row) != 0u || object.color_256) {
                        for (uint32_t n = 0u; n < count; ++n) {
                            put(x + n, texel(row, (local_x + n) ^ flip));
                        }
                    }
                    x += count;
                }
                continue;
            }
            for (uint32_t x = start; x < end; ++x) {
                const int32_t dx = static_cast<int32_t>(x) - object.x - object.draw_width / 2;
                const int32_t dy = static_cast<int32_t>(local_y) - object.draw_height / 2;
                const uint32_t source_x = static_cast<uint32_t>(((object.matrix[0] * dx + object.matrix[1] * dy) >> 8) + object.width / 2);
                const uint32_t source_y = static_cast<uint32_t>(((object.matrix[2] * dx + object.matrix[3] * dy) >> 8) + object.height / 2);
                if (source_x < object.width && source_y < object.height) {
                    put(x, texel(tile_row(source_x >> 3u, source_y), source_x));
                }
            }
        }
        // The mosaic repeats dots of the finished line, whichever objects they are from, until one of higher priority comes
        // (nba-emu's hw-test ppu/sprite-hmosaic).
        for (uint32_t x = 1u; mosaic_seen && x < kWidth; ++x) {
            if (x % mosaic_h != 0u && obj_mosaic[x] != kNoMosaic && obj_mosaic[x - 1u] <= obj_mosaic[x]) {
                obj_mosaic[x] = obj_mosaic[x - 1u];
                obj_color[x] = obj_color[x - 1u];
                obj_priority[x] = obj_priority[x - 1u];
                obj_window[x] = obj_window[x - 1u];
            }
        }
    }

    // 2. Windows, lowest priority first: outside, object window, window 1, window 0.
    const bool windows = (dispcnt & 0xE000u) != 0u;
    Line window;
    if (windows) {
        const uint32_t inside = io16(kWindowInAddress);
        const uint32_t outside = io16(kWindowOutAddress);
        window.fill((outside & 0x3Fu) << kLayerShift);
        if (has_obj_window) {
            const uint32_t value = ((outside >> 8u) & 0x3Fu) << kLayerShift;
            for (uint32_t x = 0u; x < kWidth; ++x) {
                window[x] = obj_window[x] != 0u ? value : window[x];
            }
        }
        if ((dispcnt & 0x4000u) != 0u && InWindowAxis(y, io16(kWindow1VAddress))) {
            FillWindow(window, io16(kWindow1HAddress), ((inside >> 8u) & 0x3Fu) << kLayerShift);
        }
        if ((dispcnt & 0x2000u) != 0u && InWindowAxis(y, io16(kWindow0VAddress))) {
            FillWindow(window, io16(kWindow0HAddress), (inside & 0x3Fu) << kLayerShift);
        }
    }

    // 3. Stack the layers back to front, keeping the top two pixels when something may blend them.
    const uint32_t bldcnt = io16(kBlendCntAddress);
    const uint32_t effect = (bldcnt >> 6u) & 3u;
    const bool blend = effect == 1u || has_semi_transparent;
    Line top;
    Line below;
    top.fill(palette_rgb_[0] | kBackdropLayer);
    if (blend) {
        below.fill(0u);
    }
    const auto push = [&](uint32_t* line, uint32_t layer) {
        if (windows) {
            KeepInWindow(line, window.data(), layer);
        }
        if (blend) {
            CopyWhereOpaque(below.data(), top.data(), line);
        }
        CopyWhereOpaque(top.data(), line, line);
    };

    const uint32_t bg_mosaic_h = (mosaic & 15u) + 1u;
    const uint32_t bg_mosaic_v = ((mosaic >> 4u) & 15u) + 1u;
    // Modes 0-2: text BGs 0-3 / 0-1 / none, affine BGs none / 2 / 2-3. Modes 3-5: BG2 is a bitmap.
    static constexpr std::array<uint8_t, 8u> kModeLayers = {0x0Fu, 0x07u, 0x0Cu, 0x04u, 0x04u, 0x04u, 0u, 0u};
    const uint32_t enabled = (dispcnt >> 8u) & kModeLayers[mode];
    std::array<uint32_t, kWidth + 8u> bg_line;

    const auto draw_background = [&](uint32_t bg) {
        const uint16_t cnt = io16(kBgCntAddressBase + bg * 2u);
        const uint32_t layer = 1u << (kLayerShift + bg);
        const bool mosaic_bg = (cnt & 0x40u) != 0u;
        const uint32_t mosaic_lines = mosaic_bg ? y % bg_mosaic_v : 0u; // lines since the sampled one
        uint32_t* line = bg_line.data();
        if (mode == 0u || bg < 2u) {
            const uint32_t hofs = io16(kBgHofsAddressBase + bg * 4u) & 0x1FFu;
            const uint32_t vofs = io16(kBgVofsAddressBase + bg * 4u) & 0x1FFu;
            line = DrawTextBg(vram, cnt, hofs, y - mosaic_lines + vofs, palette_rgb_.data(), layer, bg_line);
            if (line == nullptr) {
                return;
            }
        } else {
            const uint32_t i = bg - 2u;
            const int32_t pa = affine_parameter(i, 0u);
            const int32_t pc = affine_parameter(i, 2u);
            const int32_t origin_x = line_x[i] - affine_parameter(i, 1u) * static_cast<int32_t>(mosaic_lines);
            const int32_t origin_y = line_y[i] - affine_parameter(i, 3u) * static_cast<int32_t>(mosaic_lines);
            const auto sample = [&](uint32_t width, uint32_t height, bool wrap, auto&& pixel) {
                int32_t fixed_x = origin_x;
                int32_t fixed_y = origin_y;
                for (uint32_t x = 0u; x < kWidth; ++x, fixed_x += pa, fixed_y += pc) {
                    uint32_t source_x = static_cast<uint32_t>(fixed_x >> 8);
                    uint32_t source_y = static_cast<uint32_t>(fixed_y >> 8);
                    if (wrap) {
                        source_x &= width - 1u;
                        source_y &= height - 1u;
                    }
                    line[x] = source_x < width && source_y < height ? pixel(source_x, source_y) : 0u;
                }
            };
            const auto indexed = [&](uint8_t index) { return index != 0u ? palette_rgb_[index] | layer : 0u; };
            const auto direct = [&](const uint8_t* color) {
                return (Bgr555ToAbgr8888(Load<uint16_t>(color)) & 0x00FFFFFFu) | layer;
            };
            const uint8_t* page = vram + ((dispcnt & 0x10u) != 0u ? 0xA000u : 0u);
            if (mode == 3u) {
                sample(240u, 160u, false, [&](uint32_t sx, uint32_t sy) { return direct(vram + (sy * 240u + sx) * 2u); });
            } else if (mode == 4u) {
                sample(240u, 160u, false, [&](uint32_t sx, uint32_t sy) { return indexed(page[sy * 240u + sx]); });
            } else if (mode == 5u) {
                sample(160u, 128u, false, [&](uint32_t sx, uint32_t sy) { return direct(page + (sy * 160u + sx) * 2u); });
            } else {
                const uint32_t size = 128u << (cnt >> 14u);
                const uint8_t* map = vram + ((cnt >> 8u) & 0x1Fu) * 0x800u;
                const uint8_t* tiles = vram + ((cnt >> 2u) & 3u) * 0x4000u;
                sample(size, size, (cnt & 0x2000u) != 0u, [&](uint32_t sx, uint32_t sy) {
                    const uint32_t tile = map[(sy >> 3u) * (size >> 3u) + (sx >> 3u)];
                    return indexed(tiles[tile * 64u + (sy & 7u) * 8u + (sx & 7u)]);
                });
            }
        }
        if (mosaic_bg && bg_mosaic_h > 1u) {
            for (uint32_t x = 0u; x < kWidth; ++x) {
                line[x] = line[x - x % bg_mosaic_h];
            }
        }
        push(line, layer);
    };

    for (uint32_t priority = 4u; priority-- > 0u;) {
        for (uint32_t bg = 4u; bg-- > 0u;) {
            if ((enabled & (1u << bg)) != 0u && (io16(kBgCntAddressBase + bg * 2u) & 3u) == priority) {
                draw_background(bg);
            }
        }
        if ((obj_priorities & (1u << priority)) != 0u) { // objects cover backgrounds of the same priority
            Line line;
            for (uint32_t x = 0u; x < kWidth; ++x) {
                line[x] = obj_priority[x] == priority ? obj_color[x] : 0u;
            }
            push(line.data(), kObjLayer);
        }
    }

    // 4. Colour special effects.
    if (effect == 0u && !blend) {
        for (uint32_t x = 0u; x < kWidth; ++x) {
            dst[x] = top[x] | 0xFF000000u;
        }
        return;
    }
    const uint32_t first_targets = (bldcnt & 0x3Fu) << kLayerShift;
    const uint32_t second_targets = ((bldcnt >> 8u) & 0x3Fu) << kLayerShift;
    const uint32_t alpha = io16(kBlendAlphaAddress);
    const uint32_t eva = std::min(alpha & 31u, 16u);
    const uint32_t evb = std::min((alpha >> 8u) & 31u, 16u);
    const uint32_t evy = std::min(io16(kBlendYAddress) & 31u, 16u);
    for (uint32_t x = 0u; x < kWidth; ++x) {
        uint32_t color = top[x];
        if (!windows || (window[x] & kEffectsWindowBit) != 0u) {
            const bool semi_transparent = (color & kSemiTransparent) != 0u;
            const bool first = (color & first_targets) != 0u;
            if (blend && (semi_transparent || (effect == 1u && first)) && (below[x] & second_targets) != 0u) {
                color = MixColors(color, below[x], eva, evb);
            } else if (effect >= 2u && first) {
                color = FadeColor(color, effect == 2u ? 31u : 0u, evy);
            }
        }
        dst[x] = color | 0xFF000000u;
    }
}


// Debug: writes the picture of frame EMUGBDS_DUMP_FRAME for the test tools.
void Core::DumpVideoFrame() const {
    const char* dump_frame = std::getenv("EMUGBDS_DUMP_FRAME");
    if (dump_frame == nullptr || std::strtoull(dump_frame, nullptr, 10) != frame_counter_) {
        return;
    }
    FILE* output = std::fopen("build/debug-frame.ppm", "wb");
    if (output == nullptr) {
        return;
    }
    std::fprintf(output, "P6\n%u %u\n255\n", kVideoWidth, kVideoHeight);
    for (uint32_t color : video_buffer_) {
        const uint8_t rgb[3] = {
            static_cast<uint8_t>(color & 0xFFu),
            static_cast<uint8_t>((color >> 8u) & 0xFFu),
            static_cast<uint8_t>((color >> 16u) & 0xFFu),
        };
        std::fwrite(rgb, sizeof(rgb), 1u, output);
    }
    std::fclose(output);
}

} // namespace emugbds::ingba
