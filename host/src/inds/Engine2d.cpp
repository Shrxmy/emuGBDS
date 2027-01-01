#include "emugbds/inds/Engine2d.h"
#include "emugbds/core/StateStream.h"

#include <algorithm>
#include <cstring>

namespace emugbds::inds {
namespace {

using Area = VideoMemory::Area;

constexpr uint32_t kBgCnt = 0x08u;
constexpr uint32_t kBgOfs = 0x10u;
constexpr uint32_t kAffine = 0x20u; // BG2; BG3 at +10h
constexpr uint32_t kWin0H = 0x40u;
constexpr uint32_t kWinIn = 0x48u;
constexpr uint32_t kWinOut = 0x4Au;
constexpr uint32_t kMosaic = 0x4Cu;
constexpr uint32_t kBldCnt = 0x50u;
constexpr uint32_t kBldAlpha = 0x52u;
constexpr uint32_t kBldY = 0x54u;
constexpr uint32_t kMasterBright = 0x6Cu;
constexpr uint32_t kCaptureControl = 0x64u; // DISPCAPCNT (engine A)
constexpr uint32_t kMainMemoryFifo = 0x68u; // DISP_MMEM_FIFO (engine A)
constexpr uint32_t kCaptureEnable = 1u << 31;
constexpr uint32_t kLayerObj = 4u;
constexpr uint32_t kLayerBackdrop = 5u;
constexpr uint8_t kAllLayers = 0x3Fu;

// Packed layers carry RGB555, layer ID, priority rank, and the two BLDCNT target bits.
constexpr uint32_t kLayerRankMask = 31u << 19u;

constexpr uint32_t LayerRank(uint32_t priority, uint32_t layer) noexcept {
    return (priority * 5u + (layer == kLayerObj ? 0u : layer + 1u)) << 19u;
}

constexpr uint32_t LayerTag(uint16_t bldcnt, uint32_t layer) noexcept {
    return (layer << 16u) | (((bldcnt >> layer) & 1u) << 24u) | (((bldcnt >> (layer + 8u)) & 1u) << 25u);
}

// Affine BG kinds.
enum : uint32_t { kAffine8, kAffine16, kBitmap256, kBitmapDirect, kLargeBitmap };

constexpr std::array<std::array<uint8_t, 2>, 12> kObjSizes = {{
    {{8, 8}}, {{16, 16}}, {{32, 32}}, {{64, 64}},
    {{16, 8}}, {{32, 8}}, {{32, 16}}, {{64, 32}},
    {{8, 16}}, {{8, 32}}, {{16, 32}}, {{32, 64}},
}};

// 15-bit colour `index` of a little-endian palette array.
inline int16_t PaletteColor(const uint8_t* colors, uint32_t index) noexcept {
    uint16_t raw = 0u;
    std::memcpy(&raw, colors + index * 2u, 2u);
    return static_cast<int16_t>(raw & 0x7FFFu);
}

int32_t SignExtend28(uint32_t value) noexcept {
    return static_cast<int32_t>(value << 4u) >> 4u;
}

// 5-bit channel blend: (a*eva + b*evb) / 16, saturated.
inline uint16_t Blend(uint16_t a, uint16_t b, uint32_t eva, uint32_t evb) noexcept {
    const uint32_t r = ((a & 31u) * eva + (b & 31u) * evb) >> 4u;
    const uint32_t g = (((a >> 5u) & 31u) * eva + ((b >> 5u) & 31u) * evb) >> 4u;
    const uint32_t bl = (((a >> 10u) & 31u) * eva + ((b >> 10u) & 31u) * evb) >> 4u;
    return static_cast<uint16_t>(
        (r > 31u ? 31u : r) |
        ((g > 31u ? 31u : g) << 5u) |
        ((bl > 31u ? 31u : bl) << 10u));
}

// Brightness up (mode 1) or down (mode 2) by factor/16 as a table of 5-bit channels; other modes leave
// channels unchanged.
ChannelTable BrightnessTable(uint32_t mode, uint32_t factor) noexcept {
    ChannelTable table{};
    for (uint32_t channel = 0u; channel < 32u; ++channel) {
        table[channel] = static_cast<uint8_t>(mode == 1u ? channel + (31u - channel) * factor / 16u
            : mode == 2u ? channel - channel * factor / 16u : channel);
    }
    return table;
}

uint16_t ApplyTable(uint16_t color, const ChannelTable& table) noexcept {
    return static_cast<uint16_t>(table[color & 31u] | (table[(color >> 5u) & 31u] << 5u) | (table[(color >> 10u) & 31u] << 10u));
}

// MASTER_BRIGHT as a table from 5-bit channels to displayed 8-bit ones.
ChannelTable DisplayTable(uint16_t bright) noexcept {
    ChannelTable table = BrightnessTable(bright >> 14u, std::min<uint32_t>(bright & 31u, 16u));
    for (uint8_t& channel : table) {
        channel = static_cast<uint8_t>((channel << 3u) | (channel >> 2u));
    }
    return table;
}

uint32_t ToAbgr(uint16_t color, const ChannelTable& display) noexcept {
    return 0xFF000000u | (static_cast<uint32_t>(display[(color >> 10u) & 31u]) << 16u) |
        (static_cast<uint32_t>(display[(color >> 5u) & 31u]) << 8u) | display[color & 31u];
}

} // namespace

void Engine2d::Reset() noexcept {
    regs_ = {};
    ref_x_ = {};
    ref_y_ = {};
    mmem_fifo_.clear();
    mmem_line_ = {};
}


uint32_t Engine2d::ReadWord(uint32_t offset) const noexcept {
    if (offset + 4u > kRegisterBytes) {
        return 0u;
    }
    switch (offset) {
    case 0x00u: // DISPCNT
    case 0x08u: // BG0CNT, BG1CNT
    case 0x0Cu: // BG2CNT, BG3CNT
    case 0x48u: // WININ, WINOUT
    case 0x50u: // BLDCNT, BLDALPHA
    case 0x64u: // DISPCAPCNT
        return Reg32(offset);
    case 0x60u: // DISP3DCNT; bit 12 (rendering underflow) stays 0: the renderer is never behind
        return Reg32(offset) | (gpu3d_ != nullptr && gpu3d_->ram_overflow() ? 1u << 13 : 0u);
    case 0x6Cu:
        return Reg16(offset); // MASTER_BRIGHT
    default:
        return 0u; // Scroll, affine, window size, mosaic, and BLDY are write-only.
    }
}


void Engine2d::WriteWord(uint32_t offset, uint32_t value, uint32_t mask) noexcept {
    if (offset + 4u > kRegisterBytes) {
        return;
    }
    for (uint32_t lane = 0u; lane < 4u; ++lane) {
        if ((mask & (0xFFu << (lane * 8u))) != 0u) {
            regs_[offset + lane] = static_cast<uint8_t>(value >> (lane * 8u));
        }
    }
    if (offset == 0x60u) { // DISP3DCNT bits 12-13 are flags that writing 1 acknowledges
        regs_[0x61u] &= 0xCFu;
        if (gpu3d_ != nullptr && (value & mask & (1u << 13)) != 0u) {
            gpu3d_->AcknowledgeRamOverflow();
        }
    }
    // DISP_MMEM_FIFO takes two pixels per word (usually from main memory display DMA).
    if (engine_ == 0 && offset == kMainMemoryFifo) {
        for (uint32_t half = 0u; half < 2u; ++half) {
            if ((mask & (0xFFFFu << (half * 16u))) != 0u) {
                mmem_fifo_.push_back(static_cast<uint16_t>(value >> (half * 16u)));
            }
        }
        while (mmem_fifo_.size() > kWidth * 4u) {
            mmem_fifo_.pop_front(); // nothing reads it: keep only the newest lines
        }
    }
    // Writing a reference point reloads the internal one at once.
    for (uint32_t i = 0u; i < 2u; ++i) {
        const uint32_t base = kAffine + i * 0x10u;
        if (offset == base + 8u) {
            ref_x_[i] = SignExtend28(Reg32(base + 8u));
        } else if (offset == base + 12u) {
            ref_y_[i] = SignExtend28(Reg32(base + 12u));
        }
    }
}


void Engine2d::RenderLine(uint32_t y, bool enabled, uint32_t* out) noexcept {
    if (y == 0u) {
        for (uint32_t i = 0u; i < 2u; ++i) {
            ref_x_[i] = SignExtend28(Reg32(kAffine + i * 0x10u + 8u));
            ref_y_[i] = SignExtend28(Reg32(kAffine + i * 0x10u + 12u));
        }
    }
    DrawLine(y, enabled, out);
    for (uint32_t i = 0u; i < 2u; ++i) { // Affine references step every line, drawn or not.
        ref_x_[i] += static_cast<int16_t>(Reg16(kAffine + i * 0x10u + 2u));
        ref_y_[i] += static_cast<int16_t>(Reg16(kAffine + i * 0x10u + 6u));
    }
}


void Engine2d::RenderLineHd(uint32_t y, bool enabled, const uint32_t* native, uint32_t* out, uint32_t scale) noexcept {
    if (unseen_) return;
    const uint32_t control = dispcnt() & ~(static_cast<uint32_t>(hidden_layers_) << 8u);
    const bool use_3d = gpu3d_ && enabled && ((control >> 16u) & 3u) == 1u &&
        (control & (1u << 7)) == 0u && (control & (1u << 8)) != 0u &&
        ((control & (1u << 3)) != 0u || (control & 7u) == 6u);
    if (!use_3d) {
        for (uint32_t dy = 0; dy < scale; ++dy) for (uint32_t x = 0; x < kWidth; ++x)
            std::fill_n(out + dy * kWidth * scale + x * scale, scale, native[x]);
        return;
    }
    // BG1-3, sprites and window masks are constant for all subsamples of this native line.
    // Find the two layers beneath or above BG0 once, then insert each visible 3D sample in priority order.
    const LineSetup setup = SetupLine(true);
    uint32_t top[kWidth];
    uint32_t below[kWidth];
    FindTopLayers(setup, top, below);
    UpdateDisplayTable();
    const uint32_t bg_rank = LayerRank(Reg16(kBgCnt) & 3u, 0u);
    const uint32_t bg_tag = bg_rank | LayerTag(setup.bldcnt, 0u);
    const bool bg_brightness = ((setup.bldcnt >> 6u) & 3u) >= 2u && (setup.bldcnt & 1u) != 0u;
    const uint32_t hofs = Reg16(kBgOfs) & 511u;
    const uint32_t stride = kWidth * scale;
    for (uint32_t x = 0; x < kWidth; ++x) {
        const uint8_t win = setup.windows ? window_mask_[x] : kAllLayers;
        const uint8_t obj_alpha = obj_line_[x].blend_alpha;
        const uint32_t p0 = top[x];
        const uint32_t p1 = below[x];
        const uint32_t base = ToAbgr(BlendLayers(setup, win, 0, obj_alpha, p0, p1), cached_display_table_);
        const uint32_t sx = (x + hofs) & 511u;
        const bool in_front = bg_rank < (p0 & kLayerRankMask);
        if (sx >= kWidth || (win & 1u) == 0u || bg_rank >= (p1 & kLayerRankMask)) {
            for (uint32_t dy = 0; dy < scale; ++dy) {
                std::fill_n(out + dy * stride + x * scale, scale, base);
            }
            continue;
        }
        for (uint32_t dy = 0; dy < scale; ++dy) {
            const uint16_t* colors = gpu3d_->hd_color_row(y * scale + dy) + sx * scale;
            const uint8_t* alphas = gpu3d_->hd_alpha_row(y * scale + dy) + sx * scale;
            uint32_t* dst = out + dy * stride + x * scale;
            for (uint32_t dx = 0; dx < scale; ++dx) {
                const uint8_t alpha = alphas[dx];
                if (alpha == 0) {
                    dst[dx] = base;
                    continue;
                }
                const uint32_t color = colors[dx] & 0x7FFFu;
                const uint32_t bg = bg_tag | color;
                const uint16_t blended = in_front && alpha == 31u && !bg_brightness
                    ? static_cast<uint16_t>(color)
                    : BlendLayers(setup, win, alpha, obj_alpha, in_front ? bg : p0, in_front ? p0 : bg);
                dst[dx] = ToAbgr(blended, cached_display_table_);
            }
        }
    }
}


void Engine2d::DrawLine(uint32_t y, bool enabled, uint32_t* out) noexcept {
    const uint32_t control = dispcnt() & ~(static_cast<uint32_t>(hidden_layers_) << 8u);
    uint32_t display_mode = (control >> 16u) & 3u;
    if (engine_ == 1) {
        display_mode &= 1u;
    }
    // Capture starts at the line 0 after it is enabled and ends (clearing the enable bit) at line 192.
    if (engine_ == 0 && y == 0u) {
        capturing_ = enabled && (Reg32(kCaptureControl) & kCaptureEnable) != 0u;
    }
    const uint32_t capture = Reg32(kCaptureControl);
    capturing_ = capturing_ && (capture & kCaptureEnable) != 0u; // clearing the enable bit stops it
    // A line of main memory display pixels, for the screen or for capture source B.
    if (engine_ == 0 && enabled && (display_mode == 3u || (capturing_ && (capture & (1u << 25)) != 0u))) {
        for (uint32_t x = 0u; x < kWidth; ++x) {
            mmem_line_[x] = 0u; // an underrun shows black
            if (!mmem_fifo_.empty()) {
                mmem_line_[x] = mmem_fifo_.front();
                mmem_fifo_.pop_front();
            }
        }
    }
    const bool capture_graphics = capturing_ && (capture & (1u << 24)) == 0u && ((capture >> 29u) & 3u) != 1u;
    // The layers are composed for the screen, and for capture whatever the screen shows.
    const bool compose = enabled && ((display_mode == 1u && !unseen_) || capture_graphics);
    if (compose) {
        ComposeLine(y, control);
    }
    if (!unseen_) {
        ShowLine(y, enabled, control, display_mode, out); // before the capture, which may write to the bank on show
    }
    if (capturing_) {
        CaptureLine(y, compose);
        if (y == kHeight - 1u) {
            capturing_ = false;
            regs_[kCaptureControl + 3u] &= 0x7Fu;
        }
    }
}


void Engine2d::UpdateDisplayTable() noexcept {
    const uint16_t bright = Reg16(kMasterBright);
    if (bright != cached_master_bright_) {
        cached_display_table_ = DisplayTable(bright);
        cached_master_bright_ = bright;
        const uint32_t bmode = bright >> 14u;
        cached_bright_identity_ = (bmode == 0u || bmode == 3u || (bright & 31u) == 0u);
    }
}


void Engine2d::ShowLine(uint32_t y, bool enabled, uint32_t control, uint32_t display_mode, uint32_t* out) noexcept {
    UpdateDisplayTable();
    const ChannelTable& display = cached_display_table_;
    if (!enabled || display_mode == 0u) {
        std::fill(out, out + kWidth, 0xFFFFFFFFu); // Display off is white.
    } else if (display_mode == 1u && (control & (1u << 7)) != 0u) {
        std::fill(out, out + kWidth, 0xFFFFFFFFu); // Forced blank is white, whatever the master brightness
    } else if (display_mode == 1u) {
        const uint16_t* src = composed_.data();
        if (cached_bright_identity_) {
            for (uint32_t x = 0u; x < kWidth; ++x) {
                const uint32_t c = src[x];
                const uint32_t r5 = c & 31u;
                const uint32_t g5 = (c >> 5u) & 31u;
                const uint32_t b5 = (c >> 10u) & 31u;
                out[x] = 0xFF000000u |
                    (((b5 << 3u) | (b5 >> 2u)) << 16u) |
                    (((g5 << 3u) | (g5 >> 2u)) << 8u) |
                    ((r5 << 3u) | (r5 >> 2u));
            }
        } else {
            const uint8_t* disp = display.data();
            for (uint32_t x = 0u; x < kWidth; ++x) {
                const uint16_t color = src[x];
                out[x] = 0xFF000000u | (static_cast<uint32_t>(disp[(color >> 10u) & 31u]) << 16u) |
                    (static_cast<uint32_t>(disp[(color >> 5u) & 31u]) << 8u) | disp[color & 31u];
            }
        }
    } else if (display_mode == 2u) {
        const uint32_t bank = (control >> 18u) & 3u;
        for (uint32_t x = 0u; x < kWidth; ++x) {
            out[x] = ToAbgr(memory_.LcdcBank16(bank, y * kWidth + x), display);
        }
    } else {
        for (uint32_t x = 0u; x < kWidth; ++x) {
            out[x] = ToAbgr(mmem_line_[x] & 0x7FFFu, display);
        }
    }
}


void Engine2d::ComposeLine(uint32_t y, uint32_t control) noexcept {
    if ((control & (1u << 7)) != 0u) {
        composed_.fill(0x7FFFu); // Forced blank is white
        return;
    }

    const uint32_t mode = control & 7u;
    const uint32_t mosaic_h = (Reg16(kMosaic) & 15u) + 1u;
    bg_active_ = {};
    bg0_translucent_ = false;
    for (uint32_t bg = 0u; bg < 4u; ++bg) {
        if ((control & (1u << (8u + bg))) == 0u) {
            continue;
        }
        auto& line = bg_line_[bg];
        if (bg == 0u && engine_ == 0 && ((control & (1u << 3)) != 0u || mode == 6u)) {
            if (gpu3d_ == nullptr) {
                continue;
            }
            // 3D BG0 scrolls horizontally only, over 512 pixels: the 3D picture, then 256 transparent ones.
            const uint32_t hofs = Reg16(kBgOfs) & 0x1FFu;
            const uint32_t from = hofs < kWidth ? hofs : 0u; // the part of the picture that is in view
            const uint32_t to = hofs < kWidth ? 0u : 2u * kWidth - hofs;
            const uint32_t count = kWidth - std::max(from, to);
            if (count != kWidth) {
                line.fill(-1);
                bg0_alpha_.fill(0u);
            }
            const uint16_t* colors = gpu3d_->color_row(y) + from;
            const uint8_t* alphas = gpu3d_->alpha_row(y) + from;
            int16_t* out = line.data() + to;
            uint32_t seen = 0u; // plain locals: the compiler does many pixels at a time
            uint32_t translucent = 0u;
            for (uint32_t x = 0u; x < count; ++x) {
                const uint32_t alpha = alphas[x];
                out[x] = static_cast<int16_t>(alpha == 0u ? 0xFFFFu : colors[x] & 0x7FFFu);
                seen |= alpha;
                translucent |= alpha != 0u && alpha != 31u ? 1u : 0u;
            }
            std::copy_n(alphas, count, bg0_alpha_.data() + to);
            bg0_translucent_ = translucent != 0u;
            bg_active_[bg] = seen != 0u;
            continue;
        }
        const uint16_t bgcnt = Reg16(kBgCnt + bg * 2u);
        const uint32_t extended = (bgcnt & 0x80u) == 0u ? kAffine16 : (bgcnt & 4u) != 0u ? kBitmapDirect : kBitmap256;
        bool affine = false;
        uint32_t kind = kAffine8;
        if (bg == 2u) {
            affine = mode == 2u || mode == 4u || mode == 5u || mode == 6u;
            kind = mode == 5u ? extended : mode == 6u ? kLargeBitmap : kAffine8;
            if (engine_ == 1 && mode == 6u) {
                continue;
            }
        } else if (bg == 3u) {
            affine = mode >= 1u && mode <= 5u;
            kind = mode >= 3u ? extended : kAffine8;
            if (mode == 6u) {
                continue;
            }
        } else if (bg == 1u && mode == 6u) {
            continue;
        }
        if (mode == 7u) {
            continue;
        }
        const bool any_opaque = affine ? RenderAffineBg(bg, kind, y, line) : RenderTextBg(bg, y, line);
        if (!any_opaque) {
            continue;
        }
        // Mosaic: each block of H pixels shows its first pixel (the vertical part is in the renderers).
        if ((bgcnt & 0x40u) != 0u && mosaic_h > 1u) {
            for (uint32_t x = 0u; x < kWidth; ++x) {
                line[x] = line[x - x % mosaic_h];
            }
        }
        bg_active_[bg] = true;
    }
    obj_any_ = false;
    obj_pri_mask_ = 0u;
    obj_blend_ = false;
    obj_window_any_ = false;
    if ((control & (1u << 12)) != 0u) {
        obj_line_.fill(ObjPixel{});
        if ((control & (1u << 15)) != 0u) {
            obj_window_.fill(false);
        }
        RenderObjs(y, control);
    }
    const LineSetup setup = SetupLine();
    const uint32_t bld_mode = (setup.bldcnt >> 6u) & 3u;
    uint32_t active_mask = 1u << kLayerBackdrop;
    for (uint32_t i = 0u; i < setup.bg_count; ++i) {
        active_mask |= 1u << setup.bgs[i];
    }
    if (obj_any_) {
        active_mask |= 1u << kLayerObj;
    }
    const bool bld1_possible = bld_mode == 1u && (setup.bldcnt & active_mask) != 0u &&
        ((setup.bldcnt >> 8u) & active_mask) != 0u;
    const bool need_blend = bld1_possible || obj_blend_ || bg0_translucent_;
    if (need_blend) {
        ComposeBlendLine(setup);
        return;
    }

    const int16_t* bg_ptrs[4]{};
    uint8_t bg_bits[4]{};
    uint8_t bg_pri[4]{};
    for (uint32_t i = 0u; i < setup.bg_count; ++i) {
        bg_ptrs[i] = bg_line_[setup.bgs[i]].data();
        bg_bits[i] = static_cast<uint8_t>(1u << setup.bgs[i]);
        bg_pri[i] = setup.bg_priority[i];
    }

    const bool has_brightness = bld_mode >= 2u;
    const uint32_t bld_t1 = setup.bldcnt & 0x3Fu;
    uint16_t* dst = composed_.data();
    const uint32_t bg_count = setup.bg_count;

    if (!setup.windows && !has_brightness) {
        if (!obj_any_) {
            composed_.fill(setup.backdrop);
            for (uint32_t i = bg_count; i-- > 0u;) {
                const int16_t* src = bg_ptrs[i];
                for (uint32_t x = 0u; x < kWidth; ++x) {
                    const int16_t c = src[x];
                    if (c >= 0) {
                        dst[x] = static_cast<uint16_t>(c);
                    }
                }
            }
        } else {
            const ObjPixel* objs = obj_line_.data();
            for (uint32_t x = 0u; x < kWidth; ++x) {
                const ObjPixel obj = objs[x];
                uint16_t result = setup.backdrop;
                bool done = false;
                for (uint32_t i = 0u; i < bg_count; ++i) {
                    if (obj.color >= 0 && obj.priority <= bg_pri[i]) {
                        result = static_cast<uint16_t>(obj.color);
                        done = true;
                        break;
                    }
                    const int16_t c = bg_ptrs[i][x];
                    if (c >= 0) {
                        result = static_cast<uint16_t>(c);
                        done = true;
                        break;
                    }
                }
                if (!done && obj.color >= 0) {
                    result = static_cast<uint16_t>(obj.color);
                }
                dst[x] = result;
            }
        }
        return;
    }

    if (!has_brightness) {
        const uint8_t* win = window_mask_.data();
        const ObjPixel* objs = obj_line_.data();
        const bool has_obj = obj_any_;
        for (uint32_t x = 0u; x < kWidth; ++x) {
            const uint8_t w = win[x];
            const ObjPixel obj = has_obj ? objs[x] : ObjPixel{};
            const bool obj_vis = has_obj && obj.color >= 0 && (w & (1u << kLayerObj)) != 0u;
            uint16_t result = setup.backdrop;
            bool done = false;
            for (uint32_t i = 0u; i < bg_count; ++i) {
                if (obj_vis && obj.priority <= bg_pri[i]) {
                    result = static_cast<uint16_t>(obj.color);
                    done = true;
                    break;
                }
                if ((w & bg_bits[i]) != 0u) {
                    const int16_t c = bg_ptrs[i][x];
                    if (c >= 0) {
                        result = static_cast<uint16_t>(c);
                        done = true;
                        break;
                    }
                }
            }
            if (!done && obj_vis) {
                result = static_cast<uint16_t>(obj.color);
            }
            dst[x] = result;
        }
        return;
    }

    // Brightness up/down (BLDCNT mode 2/3), with or without windows, no alpha blending.
    const bool has_windows = setup.windows;
    const uint8_t* win = window_mask_.data();
    const ObjPixel* objs = obj_line_.data();
    const bool has_obj = obj_any_;
    for (uint32_t x = 0u; x < kWidth; ++x) {
        const uint8_t w = has_windows ? win[x] : kAllLayers;
        const ObjPixel obj = has_obj ? objs[x] : ObjPixel{};
        const bool obj_vis = has_obj && obj.color >= 0 && (w & (1u << kLayerObj)) != 0u;
        uint16_t color = setup.backdrop;
        uint32_t layer = kLayerBackdrop;
        for (uint32_t i = 0u; i < bg_count; ++i) {
            if (obj_vis && obj.priority <= bg_pri[i]) {
                color = static_cast<uint16_t>(obj.color);
                layer = kLayerObj;
                break;
            }
            if ((w & bg_bits[i]) != 0u) {
                const int16_t c = bg_ptrs[i][x];
                if (c >= 0) {
                    color = static_cast<uint16_t>(c);
                    layer = setup.bgs[i];
                    break;
                }
            }
        }
        if (layer == kLayerBackdrop && obj_vis) {
            color = static_cast<uint16_t>(obj.color);
            layer = kLayerObj;
        }
        if ((w & 0x20u) != 0u && (bld_t1 & (1u << layer)) != 0u) {
            color = ApplyTable(color, setup.effect);
        }
        dst[x] = color;
    }
}


void Engine2d::CaptureLine(uint32_t y, bool composed) noexcept {
    const uint32_t capture = Reg32(kCaptureControl);
    const uint32_t size = (capture >> 20u) & 3u;
    const uint32_t width = size == 0u ? 128u : 256u;
    const uint32_t height = size == 0u ? 128u : size == 1u ? 64u : size == 2u ? 128u : 192u;
    if (y >= height) {
        return;
    }
    const uint32_t source = (capture >> 29u) & 3u; // 0 = A, 1 = B, 2/3 = A and B blended
    const uint32_t eva = std::min<uint32_t>(capture & 31u, 16u);
    const uint32_t evb = std::min<uint32_t>((capture >> 8u) & 31u, 16u);
    const bool source_a_3d = (capture & (1u << 24)) != 0u;
    const bool source_b_fifo = (capture & (1u << 25)) != 0u;
    const uint32_t control = dispcnt();
    // Offsets are in 32 KiB steps and wrap within the 128 KiB bank; VRAM display mode reads from 0.
    const uint32_t read_bank = (control >> 18u) & 3u;
    const uint32_t read_base = ((control >> 16u) & 3u) == 2u ? 0u : ((capture >> 26u) & 3u) * 0x4000u;
    const uint32_t write_bank = (capture >> 16u) & 3u;
    const uint32_t write_base = ((capture >> 18u) & 3u) * 0x4000u;
    for (uint32_t x = 0u; x < width; ++x) {
        const uint32_t pixel = y * width + x;
        // Source A is the composed graphics (opaque), or the 3D picture with its alpha; a line the
        // engine did not draw (powered off) is transparent.
        uint16_t a = 0u;
        if (source_a_3d) {
            a = gpu3d_ != nullptr && gpu3d_->alpha(x, y) != 0u ? static_cast<uint16_t>(gpu3d_->color(x, y) | 0x8000u) : 0u;
        } else if (composed) {
            a = static_cast<uint16_t>(composed_[x] | 0x8000u);
        }
        // shortcut: main memory display pixels count as opaque (GBATEK leaves bit 15 unused).
        const uint16_t b = source_b_fifo ? static_cast<uint16_t>(mmem_line_[x] | 0x8000u)
                                         : memory_.LcdcBank16(read_bank, (read_base + pixel) & 0xFFFFu);
        uint16_t value = source == 0u ? a : b;
        if (source >= 2u) {
            const uint32_t factor_a = (a & 0x8000u) != 0u ? eva : 0u;
            const uint32_t factor_b = (b & 0x8000u) != 0u ? evb : 0u;
            value = (factor_a != 0u || factor_b != 0u) ? 0x8000u : 0u;
            for (uint32_t shift = 0u; shift < 15u; shift += 5u) {
                const uint32_t channel = (((a >> shift) & 31u) * factor_a + ((b >> shift) & 31u) * factor_b) / 16u;
                value = static_cast<uint16_t>(value | (std::min(channel, 31u) << shift));
            }
        }
        memory_.WriteLcdcBank16(write_bank, (write_base + pixel) & 0xFFFFu, value);
    }
}


bool Engine2d::RenderTextBg(uint32_t bg, uint32_t y, std::array<int16_t, kWidth>& line) const noexcept {
    const uint32_t control = dispcnt();
    const uint16_t bgcnt = Reg16(kBgCnt + bg * 2u);
    const uint32_t hofs = Reg16(kBgOfs + bg * 4u) & 0x1FFu;
    const uint32_t vofs = Reg16(kBgOfs + bg * 4u + 2u) & 0x1FFu;
    const uint32_t width = (bgcnt & 0x4000u) != 0u ? 512u : 256u;
    const uint32_t height = (bgcnt & 0x8000u) != 0u ? 512u : 256u;
    const uint32_t extra = engine_ == 0 ? 1u : 0u;
    const uint32_t map_base = ((bgcnt >> 8u) & 31u) * 0x800u + extra * ((control >> 27u) & 7u) * 0x10000u;
    const uint32_t char_base = ((bgcnt >> 2u) & 15u) * 0x4000u + extra * ((control >> 24u) & 7u) * 0x10000u;
    const bool colors256 = (bgcnt & 0x80u) != 0u;
    const bool ext_palette = colors256 && (control & (1u << 30)) != 0u;
    const uint32_t slot = bg >= 2u ? bg : bg + ((bgcnt & 0x2000u) != 0u ? 2u : 0u);
    // Vertical mosaic: each block of V lines shows its first line.
    const uint32_t mosaic_v = ((Reg16(kMosaic) >> 4u) & 15u) + 1u;
    const uint32_t line_y = (bgcnt & 0x40u) != 0u ? y - y % mosaic_v : y;
    const uint32_t sy = (line_y + vofs) & (height - 1u);
    const uint32_t sy_fine = sy & 7u;
    const Area area = engine_ == 0 ? Area::EngineABg : Area::EngineBBg;

    const uint32_t sy_block_row = (sy >> 8u) * (width >> 8u);
    const uint32_t map_row_in_block = ((sy & 255u) >> 3u) * 64u;
    const uint8_t* map_row0 = memory_.Row(area, map_base + sy_block_row * 0x800u + map_row_in_block);
    const uint8_t* map_row1 = width == 512u
        ? memory_.Row(area, map_base + (sy_block_row + 1u) * 0x800u + map_row_in_block)
        : map_row0;
    const uint32_t width_mask = width - 1u;
    const uint8_t* standard = memory_.palette_data(engine_, false);
    int16_t* dst = line.data();
    bool any_opaque = false;

    if (!colors256) {
        uint32_t cached_entry = ~0u;
        bool cached_empty = true;
        int16_t cached_pixels[8]{};
        for (uint32_t x = 0u; x < kWidth;) {
            const uint32_t sx = (x + hofs) & width_mask;
            const uint8_t* map_row = (sx & 256u) != 0u ? map_row1 : map_row0;
            const uint32_t map_col = ((sx & 255u) >> 3u) * 2u;
            uint16_t entry = 0u;
            if (map_row != nullptr) {
                std::memcpy(&entry, map_row + map_col, 2u);
            }
            const uint32_t col_start = sx & 7u;
            const uint32_t count = std::min(8u - col_start, kWidth - x);
            if (entry != cached_entry) {
                cached_entry = entry;
                const uint32_t tile = entry & 0x3FFu;
                const uint32_t py = (entry & 0x800u) != 0u ? 7u - sy_fine : sy_fine;
                const uint8_t* row = memory_.Row(area, char_base + tile * 32u + py * 4u);
                uint32_t packed = 0u;
                if (row != nullptr) {
                    std::memcpy(&packed, row, 4u);
                }
                if (packed == 0u) {
                    cached_empty = true;
                } else {
                    cached_empty = false;
                    const uint8_t* colors = standard + (entry >> 12u) * 32u;
                    const bool hflip = (entry & 0x400u) != 0u;
                    if (!hflip) {
                        const uint32_t n0 = packed & 0xFu;
                        const uint32_t n1 = (packed >> 4u) & 0xFu;
                        const uint32_t n2 = (packed >> 8u) & 0xFu;
                        const uint32_t n3 = (packed >> 12u) & 0xFu;
                        const uint32_t n4 = (packed >> 16u) & 0xFu;
                        const uint32_t n5 = (packed >> 20u) & 0xFu;
                        const uint32_t n6 = (packed >> 24u) & 0xFu;
                        const uint32_t n7 = (packed >> 28u) & 0xFu;
                        cached_pixels[0] = n0 == 0u ? -1 : PaletteColor(colors, n0);
                        cached_pixels[1] = n1 == 0u ? -1 : PaletteColor(colors, n1);
                        cached_pixels[2] = n2 == 0u ? -1 : PaletteColor(colors, n2);
                        cached_pixels[3] = n3 == 0u ? -1 : PaletteColor(colors, n3);
                        cached_pixels[4] = n4 == 0u ? -1 : PaletteColor(colors, n4);
                        cached_pixels[5] = n5 == 0u ? -1 : PaletteColor(colors, n5);
                        cached_pixels[6] = n6 == 0u ? -1 : PaletteColor(colors, n6);
                        cached_pixels[7] = n7 == 0u ? -1 : PaletteColor(colors, n7);
                    } else {
                        const uint32_t n0 = (packed >> 28u) & 0xFu;
                        const uint32_t n1 = (packed >> 24u) & 0xFu;
                        const uint32_t n2 = (packed >> 20u) & 0xFu;
                        const uint32_t n3 = (packed >> 16u) & 0xFu;
                        const uint32_t n4 = (packed >> 12u) & 0xFu;
                        const uint32_t n5 = (packed >> 8u) & 0xFu;
                        const uint32_t n6 = (packed >> 4u) & 0xFu;
                        const uint32_t n7 = packed & 0xFu;
                        cached_pixels[0] = n0 == 0u ? -1 : PaletteColor(colors, n0);
                        cached_pixels[1] = n1 == 0u ? -1 : PaletteColor(colors, n1);
                        cached_pixels[2] = n2 == 0u ? -1 : PaletteColor(colors, n2);
                        cached_pixels[3] = n3 == 0u ? -1 : PaletteColor(colors, n3);
                        cached_pixels[4] = n4 == 0u ? -1 : PaletteColor(colors, n4);
                        cached_pixels[5] = n5 == 0u ? -1 : PaletteColor(colors, n5);
                        cached_pixels[6] = n6 == 0u ? -1 : PaletteColor(colors, n6);
                        cached_pixels[7] = n7 == 0u ? -1 : PaletteColor(colors, n7);
                    }
                }
            }
            if (cached_empty) {
                if (count == 8u) {
                    std::memset(dst + x, 0xFF, 16u);
                } else {
                    for (uint32_t i = 0u; i < count; ++i) {
                        dst[x + i] = -1;
                    }
                }
            } else {
                any_opaque = true;
                if (count == 8u) {
                    std::memcpy(dst + x, cached_pixels, 16u);
                } else {
                    for (uint32_t i = 0u; i < count; ++i) {
                        dst[x + i] = cached_pixels[col_start + i];
                    }
                }
            }
            x += count;
        }
        return any_opaque;
    }

    const uint8_t* extended = ext_palette ? memory_.bg_ext_palette_data(engine_, slot) : nullptr;
    uint32_t cached_entry = ~0u;
    bool cached_empty = true;
    int16_t cached_pixels[8]{};
    for (uint32_t x = 0u; x < kWidth;) {
        const uint32_t sx = (x + hofs) & width_mask;
        const uint8_t* map_row = (sx & 256u) != 0u ? map_row1 : map_row0;
        const uint32_t map_col = ((sx & 255u) >> 3u) * 2u;
        uint16_t entry = 0u;
        if (map_row != nullptr) {
            std::memcpy(&entry, map_row + map_col, 2u);
        }
        const uint32_t col_start = sx & 7u;
        const uint32_t count = std::min(8u - col_start, kWidth - x);
        if (entry != cached_entry) {
            cached_entry = entry;
            const uint32_t tile = entry & 0x3FFu;
            const uint32_t py = (entry & 0x800u) != 0u ? 7u - sy_fine : sy_fine;
            const uint8_t* row = memory_.Row(area, char_base + tile * 64u + py * 8u);
            uint64_t packed = 0u;
            if (row != nullptr) {
                std::memcpy(&packed, row, 8u);
            }
            if (packed == 0u) {
                cached_empty = true;
            } else {
                cached_empty = false;
                const uint8_t* colors = !ext_palette ? standard
                    : extended != nullptr ? extended + (entry >> 12u) * 512u : nullptr;
                const bool hflip = (entry & 0x400u) != 0u;
                if (colors == nullptr) {
                    for (uint32_t c = 0u; c < 8u; ++c) {
                        const uint32_t px = hflip ? 7u - c : c;
                        cached_pixels[c] = row[px] == 0u ? -1 : 0;
                    }
                } else if (!hflip) {
                    cached_pixels[0] = row[0] == 0u ? -1 : PaletteColor(colors, row[0]);
                    cached_pixels[1] = row[1] == 0u ? -1 : PaletteColor(colors, row[1]);
                    cached_pixels[2] = row[2] == 0u ? -1 : PaletteColor(colors, row[2]);
                    cached_pixels[3] = row[3] == 0u ? -1 : PaletteColor(colors, row[3]);
                    cached_pixels[4] = row[4] == 0u ? -1 : PaletteColor(colors, row[4]);
                    cached_pixels[5] = row[5] == 0u ? -1 : PaletteColor(colors, row[5]);
                    cached_pixels[6] = row[6] == 0u ? -1 : PaletteColor(colors, row[6]);
                    cached_pixels[7] = row[7] == 0u ? -1 : PaletteColor(colors, row[7]);
                } else {
                    cached_pixels[0] = row[7] == 0u ? -1 : PaletteColor(colors, row[7]);
                    cached_pixels[1] = row[6] == 0u ? -1 : PaletteColor(colors, row[6]);
                    cached_pixels[2] = row[5] == 0u ? -1 : PaletteColor(colors, row[5]);
                    cached_pixels[3] = row[4] == 0u ? -1 : PaletteColor(colors, row[4]);
                    cached_pixels[4] = row[3] == 0u ? -1 : PaletteColor(colors, row[3]);
                    cached_pixels[5] = row[2] == 0u ? -1 : PaletteColor(colors, row[2]);
                    cached_pixels[6] = row[1] == 0u ? -1 : PaletteColor(colors, row[1]);
                    cached_pixels[7] = row[0] == 0u ? -1 : PaletteColor(colors, row[0]);
                }
            }
        }
        if (cached_empty) {
            if (count == 8u) {
                std::memset(dst + x, 0xFF, 16u);
            } else {
                for (uint32_t i = 0u; i < count; ++i) {
                    dst[x + i] = -1;
                }
            }
        } else {
            any_opaque = true;
            if (count == 8u) {
                std::memcpy(dst + x, cached_pixels, 16u);
            } else {
                for (uint32_t i = 0u; i < count; ++i) {
                    dst[x + i] = cached_pixels[col_start + i];
                }
            }
        }
        x += count;
    }
    return any_opaque;
}


bool Engine2d::RenderAffineBg(uint32_t bg, uint32_t kind, uint32_t y, std::array<int16_t, kWidth>& line) const noexcept {
    const uint32_t control = dispcnt();
    const uint16_t bgcnt = Reg16(kBgCnt + bg * 2u);
    const uint32_t affine = kAffine + (bg - 2u) * 0x10u;
    const int32_t pa = static_cast<int16_t>(Reg16(affine));
    const int32_t pc = static_cast<int16_t>(Reg16(affine + 4u));
    const uint32_t size = (bgcnt >> 14u) & 3u;
    const bool wrap = (bgcnt & 0x2000u) != 0u;
    const Area area = engine_ == 0 ? Area::EngineABg : Area::EngineBBg;
    const uint32_t extra = engine_ == 0 ? 1u : 0u;
    const uint32_t map_base = ((bgcnt >> 8u) & 31u) * 0x800u + extra * ((control >> 27u) & 7u) * 0x10000u;
    const uint32_t char_base = ((bgcnt >> 2u) & 15u) * 0x4000u + extra * ((control >> 24u) & 7u) * 0x10000u;
    const uint32_t bitmap_base = ((bgcnt >> 8u) & 31u) * 0x4000u;

    uint32_t width = 128u << size;
    uint32_t height = width;
    if (kind == kBitmap256 || kind == kBitmapDirect) {
        static constexpr std::array<std::array<uint32_t, 2>, 4> kBitmapSizes = {{{{128u, 128u}}, {{256u, 256u}}, {{512u, 256u}}, {{512u, 512u}}}};
        width = kBitmapSizes[size][0];
        height = kBitmapSizes[size][1];
    } else if (kind == kLargeBitmap) {
        width = (size & 1u) != 0u ? 1024u : 512u;
        height = (size & 1u) != 0u ? 512u : 1024u;
    }

    int32_t tx = ref_x_[bg - 2u];
    int32_t ty = ref_y_[bg - 2u];
    if ((bgcnt & 0x40u) != 0u) { // vertical mosaic: the reference point of the block's first line
        const int32_t back = static_cast<int32_t>(y % (((Reg16(kMosaic) >> 4u) & 15u) + 1u));
        tx -= back * static_cast<int16_t>(Reg16(affine + 2u));
        ty -= back * static_cast<int16_t>(Reg16(affine + 6u));
    }

    const uint8_t* standard = memory_.palette_data(engine_, false);
    const uint32_t w_mask = width - 1u;
    const uint32_t h_mask = height - 1u;
    const int32_t iwidth = static_cast<int32_t>(width);
    const int32_t iheight = static_cast<int32_t>(height);
    int16_t* dst = line.data();
    bool any_opaque = false;

    switch (kind) {
    case kAffine8: {
        const uint32_t tiles_per_row = width >> 3u;
        for (uint32_t x = 0u; x < kWidth; ++x, tx += pa, ty += pc) {
            int32_t u = tx >> 8;
            int32_t v = ty >> 8;
            if (wrap) {
                u &= static_cast<int32_t>(w_mask);
                v &= static_cast<int32_t>(h_mask);
            } else if (static_cast<uint32_t>(u) >= width || static_cast<uint32_t>(v) >= height) {
                dst[x] = -1;
                continue;
            }
            const uint32_t uu = static_cast<uint32_t>(u);
            const uint32_t vv = static_cast<uint32_t>(v);
            const uint8_t tile = memory_.Read8(area, map_base + (vv >> 3u) * tiles_per_row + (uu >> 3u));
            const uint8_t index = memory_.Read8(area, char_base + tile * 64u + (vv & 7u) * 8u + (uu & 7u));
            if (index == 0u) {
                dst[x] = -1;
            } else {
                dst[x] = PaletteColor(standard, index);
                any_opaque = true;
            }
        }
        break;
    }
    case kAffine16: {
        const uint32_t tiles_per_row = width >> 3u;
        const bool ext_pal = (control & (1u << 30)) != 0u;
        const uint8_t* extended = ext_pal ? memory_.bg_ext_palette_data(engine_, bg) : nullptr;
        for (uint32_t x = 0u; x < kWidth; ++x, tx += pa, ty += pc) {
            int32_t u = tx >> 8;
            int32_t v = ty >> 8;
            if (wrap) {
                u &= static_cast<int32_t>(w_mask);
                v &= static_cast<int32_t>(h_mask);
            } else if (static_cast<uint32_t>(u) >= width || static_cast<uint32_t>(v) >= height) {
                dst[x] = -1;
                continue;
            }
            const uint32_t uu = static_cast<uint32_t>(u);
            const uint32_t vv = static_cast<uint32_t>(v);
            const uint16_t entry = memory_.Read16(area, map_base + ((vv >> 3u) * tiles_per_row + (uu >> 3u)) * 2u);
            const uint32_t px = (entry & 0x400u) != 0u ? 7u - (uu & 7u) : uu & 7u;
            const uint32_t py = (entry & 0x800u) != 0u ? 7u - (vv & 7u) : vv & 7u;
            const uint8_t index = memory_.Read8(area, char_base + (entry & 0x3FFu) * 64u + py * 8u + px);
            if (index == 0u) {
                dst[x] = -1;
            } else {
                if (ext_pal) {
                    dst[x] = extended != nullptr ? PaletteColor(extended + (entry >> 12u) * 512u, index) : 0;
                } else {
                    dst[x] = PaletteColor(standard, index);
                }
                any_opaque = true;
            }
        }
        break;
    }
    case kBitmap256:
    case kLargeBitmap: {
        const uint32_t base = kind == kLargeBitmap ? 0u : bitmap_base;
        for (uint32_t x = 0u; x < kWidth; ++x, tx += pa, ty += pc) {
            int32_t u = tx >> 8;
            int32_t v = ty >> 8;
            if (wrap) {
                u &= static_cast<int32_t>(w_mask);
                v &= static_cast<int32_t>(h_mask);
            } else if (static_cast<uint32_t>(u) >= width || static_cast<uint32_t>(v) >= height) {
                dst[x] = -1;
                continue;
            }
            const uint8_t index = memory_.Read8(area, base + static_cast<uint32_t>(v) * width + static_cast<uint32_t>(u));
            if (index == 0u) {
                dst[x] = -1;
            } else {
                dst[x] = PaletteColor(standard, index);
                any_opaque = true;
            }
        }
        break;
    }
    default: { // Direct colour: bit 15 is the alpha (opaque) flag.
        (void)iwidth;
        (void)iheight;
        if (pa == 0x100 && pc == 0) { // neither turned nor scaled, as games show a captured 3D picture: whole runs at once
            const uint32_t v = static_cast<uint32_t>(ty >> 8) & (wrap ? h_mask : ~0u);
            uint32_t seen = 0u;
            for (uint32_t x = 0u; x < kWidth;) {
                const uint32_t u = (static_cast<uint32_t>(tx >> 8) + x) & (wrap ? w_mask : ~0u);
                if (u >= width || v >= height) {
                    dst[x++] = -1;
                    continue;
                }
                const uint32_t offset = bitmap_base + (v * width + u) * 2u;
                const uint32_t count = std::min(kWidth - x, width - u);
                const uint8_t* row = memory_.Row(area, offset); // a bitmap line never crosses a page
                if (row == nullptr) {
                    std::fill_n(dst + x, count, static_cast<int16_t>(-1));
                } else {
                    for (uint32_t i = 0u; i < count; ++i) {
                        const uint32_t color = row[i * 2u] | (static_cast<uint32_t>(row[i * 2u + 1u]) << 8u);
                        dst[x + i] = static_cast<int16_t>((color & 0x8000u) != 0u ? color & 0x7FFFu : 0xFFFFu);
                        seen |= color;
                    }
                }
                x += count;
            }
            return (seen & 0x8000u) != 0u;
        }
        for (uint32_t x = 0u; x < kWidth; ++x, tx += pa, ty += pc) {
            int32_t u = tx >> 8;
            int32_t v = ty >> 8;
            if (wrap) {
                u &= static_cast<int32_t>(w_mask);
                v &= static_cast<int32_t>(h_mask);
            } else if (static_cast<uint32_t>(u) >= width || static_cast<uint32_t>(v) >= height) {
                dst[x] = -1;
                continue;
            }
            const uint16_t color = memory_.Read16(area, bitmap_base + (static_cast<uint32_t>(v) * width + static_cast<uint32_t>(u)) * 2u);
            if ((color & 0x8000u) != 0u) {
                dst[x] = static_cast<int16_t>(color & 0x7FFFu);
                any_opaque = true;
            } else {
                dst[x] = -1;
            }
        }
        break;
    }
    }
    return any_opaque;
}


void Engine2d::RenderObjs(uint32_t y, uint32_t control) noexcept {
    const uint8_t* oam = memory_.oam(engine_);
    const Area area = engine_ == 0 ? Area::EngineAObj : Area::EngineBObj;
    const auto oam16 = [&](uint32_t offset) { return static_cast<uint16_t>(oam[offset] | (oam[offset + 1u] << 8u)); };
    const uint32_t mosaic_h = ((Reg16(kMosaic) >> 8u) & 15u) + 1u;
    const uint32_t mosaic_v = ((Reg16(kMosaic) >> 12u) & 15u) + 1u;
    const bool obj_win_enabled = (control & (1u << 15)) != 0u;
    const uint8_t* standard = memory_.palette_data(engine_, true);
    const uint8_t* extended = memory_.obj_ext_palette_data(engine_);

    for (uint32_t i = 0u; i < 128u; ++i) {
        const uint16_t attr0 = oam16(i * 8u);
        const bool affine = (attr0 & 0x100u) != 0u;
        if (!affine && (attr0 & 0x200u) != 0u) {
            continue; // Disabled
        }
        const uint32_t shape = attr0 >> 14u;
        if (shape == 3u) {
            continue;
        }
        const uint32_t mode = (attr0 >> 10u) & 3u;
        if (mode == 2u && !obj_win_enabled) {
            continue;
        }
        const uint16_t attr1 = oam16(i * 8u + 2u);
        const uint32_t width = kObjSizes[shape * 4u + (attr1 >> 14u)][0];
        const uint32_t height = kObjSizes[shape * 4u + (attr1 >> 14u)][1];
        const bool double_size = affine && (attr0 & 0x200u) != 0u;
        const uint32_t box_w = double_size ? width * 2u : width;
        const uint32_t box_h = double_size ? height * 2u : height;
        if (((y - (attr0 & 0xFFu)) & 0xFFu) >= box_h) {
            continue; // not on this line
        }
        // OBJ mosaic samples the first line of each block of V screen lines.
        const bool mosaic = (attr0 & 0x1000u) != 0u;
        const uint32_t sample_y = mosaic ? y - y % mosaic_v : y;
        const uint32_t dy = (sample_y - (attr0 & 0xFFu)) & 0xFFu; // wraps at both screen edges
        if (dy >= box_h) {
            continue; // the block's first line is above the OBJ
        }
        const uint16_t attr2 = oam16(i * 8u + 4u);
        int32_t obj_x = attr1 & 0x1FFu;
        if (obj_x >= 256) {
            obj_x -= 512;
        }
        int32_t pa = 0x100, pb = 0, pc = 0, pd = 0x100;
        if (affine) {
            const uint32_t group = ((attr1 >> 9u) & 31u) * 32u;
            pa = static_cast<int16_t>(oam16(group + 6u));
            pb = static_cast<int16_t>(oam16(group + 14u));
            pc = static_cast<int16_t>(oam16(group + 22u));
            pd = static_cast<int16_t>(oam16(group + 30u));
        }
        const bool colors256 = (attr0 & 0x2000u) != 0u;
        const uint32_t tile = attr2 & 0x3FFu;
        const uint32_t priority = (attr2 >> 10u) & 3u;
        const uint32_t palette = attr2 >> 12u;
        // Palette for this OBJ: 16 colours of the standard one, all 256, or an extended palette
        // (nullptr: no bank behind it, reads as colour 0).
        const uint8_t* colors = !colors256 ? standard + palette * 32u
            : (control & (1u << 31)) == 0u ? standard
            : extended != nullptr ? extended + palette * 512u : nullptr;
        uint32_t cached_row_address = ~0u; // tile row bytes for the pixels just drawn
        const uint8_t* cached_row = nullptr;

        // Only the part of the box on screen.
        const uint32_t first = obj_x < 0 ? static_cast<uint32_t>(-obj_x) : 0u;
        const int32_t visible_end = std::min(static_cast<int32_t>(box_w), static_cast<int32_t>(kWidth) - obj_x);
        const uint32_t end = visible_end > 0 ? static_cast<uint32_t>(visible_end) : 0u;
        for (uint32_t box_x = first; box_x < end; ++box_x) {
            const int32_t screen_x = obj_x + static_cast<int32_t>(box_x);
            // OBJ mosaic samples the first pixel of each block of H screen pixels.
            const int32_t sample_x = mosaic ? screen_x - screen_x % static_cast<int32_t>(mosaic_h) : screen_x;
            if (sample_x < obj_x) {
                continue;
            }
            const uint32_t sx = static_cast<uint32_t>(sample_x - obj_x);
            int32_t u = 0;
            int32_t v = 0;
            if (affine) {
                const int32_t cx = static_cast<int32_t>(sx) - static_cast<int32_t>(box_w / 2u);
                const int32_t cy = static_cast<int32_t>(dy) - static_cast<int32_t>(box_h / 2u);
                u = ((pa * cx + pb * cy) >> 8) + static_cast<int32_t>(width / 2u);
                v = ((pc * cx + pd * cy) >> 8) + static_cast<int32_t>(height / 2u);
                if (u < 0 || v < 0 || u >= static_cast<int32_t>(width) || v >= static_cast<int32_t>(height)) {
                    continue;
                }
            } else {
                u = (attr1 & 0x1000u) != 0u ? static_cast<int32_t>(width - 1u - sx) : static_cast<int32_t>(sx);
                v = (attr1 & 0x2000u) != 0u ? static_cast<int32_t>(height - 1u - dy) : static_cast<int32_t>(dy);
            }
            const uint32_t uu = static_cast<uint32_t>(u);
            const uint32_t vv = static_cast<uint32_t>(v);

            int16_t color = -1;
            if (mode == 3u) { // Bitmap OBJ: direct colour with alpha flag
                uint32_t address = 0u;
                if ((control & (1u << 6)) != 0u) {
                    const uint32_t boundary = engine_ == 0 && (control & (1u << 22)) != 0u ? 256u : 128u;
                    address = tile * boundary + (vv * width + uu) * 2u;
                } else {
                    const uint32_t mask_x = (control & (1u << 5)) != 0u ? 0x1Fu : 0x0Fu;
                    const uint32_t row_bytes = (control & (1u << 5)) != 0u ? 512u : 256u;
                    address = (tile & mask_x) * 0x10u + (tile & ~mask_x) * 0x80u + vv * row_bytes + uu * 2u;
                }
                const uint16_t pixel = memory_.Read16(area, address);
                color = (pixel & 0x8000u) != 0u ? static_cast<int16_t>(pixel & 0x7FFFu) : -1;
            } else {
                const uint32_t tile_bytes = colors256 ? 64u : 32u;
                uint32_t address = 0u;
                if ((control & (1u << 4)) != 0u) { // 1D mapping
                    const uint32_t boundary = 32u << ((control >> 20u) & 3u);
                    address = tile * boundary + ((vv / 8u) * (width / 8u) + uu / 8u) * tile_bytes;
                } else {
                    // 2D: 32 tiles per row; 256-colour OBJs ignore tile bit 0.
                    address = (colors256 ? tile & ~1u : tile) * 32u + (vv / 8u) * 1024u + (uu / 8u) * tile_bytes;
                }
                const uint32_t row_address = address + (vv & 7u) * (colors256 ? 8u : 4u);
                if (row_address != cached_row_address) {
                    cached_row_address = row_address;
                    cached_row = memory_.Row(area, row_address); // a tile row never crosses a 16 KiB page
                }
                uint32_t index = 0u;
                if (cached_row != nullptr) {
                    const uint8_t byte = cached_row[colors256 ? uu & 7u : (uu & 7u) / 2u];
                    index = colors256 ? byte : (uu & 1u) != 0u ? byte >> 4u : byte & 15u;
                }
                if (index != 0u) {
                    color = colors == nullptr ? 0 : PaletteColor(colors, index);
                }
            }
            if (color < 0) {
                continue;
            }
            const uint32_t x = static_cast<uint32_t>(screen_x);
            if (mode == 2u) {
                obj_window_[x] = true;
                obj_window_any_ = true;
                continue;
            }
            ObjPixel& pixel = obj_line_[x];
            if (pixel.color < 0 || priority < pixel.priority) { // lower OAM index wins ties
                pixel.color = color;
                pixel.priority = static_cast<uint8_t>(priority);
                const uint8_t blend_alpha = mode == 3u ? static_cast<uint8_t>(palette + 1u)
                    : mode == 1u ? 0xFFu : 0u;
                pixel.blend_alpha = blend_alpha;
                obj_any_ = true;
                obj_pri_mask_ |= static_cast<uint8_t>(1u << priority);
                obj_blend_ = obj_blend_ || blend_alpha != 0u;
            }
        }
    }
}


// GBATEK "DS Window Glitches": a window opens on the line equal to Y1 and closes on the one equal to Y2, and only the lower 8
// bits of all 263 lines are compared. Lines 256-262 pass for 0-6, so a window with Y1 = 1-6 opens in V-Blank and shows from
// line 0. Games get around it by turning the window off in V-Blank: one that is off does not open.
void Engine2d::StartLine(uint32_t vcount) noexcept {
    for (uint32_t window = 0u; window < 2u; ++window) {
        const uint32_t range = Reg16(kWin0H + 4u + window * 2u);
        const bool on = (dispcnt() & (1u << (13u + window))) != 0u;
        window_open_[window] = (window_open_[window] || (on && (range >> 8u) == (vcount & 0xFFu))) && (range & 0xFFu) != (vcount & 0xFFu);
    }
}


void Engine2d::FillWindowMasks(std::array<uint8_t, kWidth>& masks) const noexcept {
    const uint32_t control = dispcnt();
    // Lowest priority first, so window 0 lands last: outside, OBJ window, window 1, window 0.
    masks.fill(static_cast<uint8_t>(Reg16(kWinOut) & kAllLayers));
    if ((control & (1u << 15)) != 0u && obj_window_any_) {
        const uint8_t obj_mask = static_cast<uint8_t>((Reg16(kWinOut) >> 8u) & kAllLayers);
        for (uint32_t x = 0u; x < kWidth; ++x) {
            if (obj_window_[x]) {
                masks[x] = obj_mask;
            }
        }
    }
    for (uint32_t window = 2u; window-- > 0u;) {
        if ((control & (1u << (13u + window))) == 0u || !window_open_[window]) {
            continue;
        }
        const uint8_t mask = static_cast<uint8_t>((Reg16(kWinIn) >> (window * 8u)) & kAllLayers);
        const uint16_t range = Reg16(kWin0H + window * 2u);
        const uint32_t end = range & 0xFFu;
        const uint32_t start = range >> 8u;
        if (start <= end) {
            std::fill(masks.begin() + start, masks.begin() + end, mask);
        } else {
            std::fill(masks.begin() + start, masks.end(), mask);
            std::fill(masks.begin(), masks.begin() + end, mask);
        }
    }
}


Engine2d::LineSetup Engine2d::SetupLine(bool omit_bg0) noexcept {
    LineSetup setup;
    setup.backdrop = static_cast<uint16_t>(memory_.Palette(engine_, false, 0u) & 0x7FFFu);
    setup.bldcnt = Reg16(kBldCnt);
    const uint16_t bldalpha = Reg16(kBldAlpha);
    setup.eva = std::min<uint32_t>(bldalpha & 31u, 16u);
    setup.evb = std::min<uint32_t>((bldalpha >> 8u) & 31u, 16u);
    setup.evy = std::min<uint32_t>(Reg16(kBldY) & 31u, 16u);
    setup.windows = (dispcnt() & 0xE000u) != 0u;
    if (setup.windows) {
        FillWindowMasks(window_mask_);
    }
    const uint32_t bld_mode = (setup.bldcnt >> 6u) & 3u;
    if (bld_mode == 1u && engine_ == 0 && ((dispcnt() & (1u << 3)) != 0u || (dispcnt() & 7u) == 6u)) {
        setup.bldcnt &= ~1u; // 3D over 2D blends by each 3D pixel's own alpha, never by EVA/EVB: solid ones stay solid
    }
    if (bld_mode >= 2u) {
        setup.effect = BrightnessTable(bld_mode - 1u, setup.evy); // BLDCNT modes 2/3: up/down
    }
    for (uint32_t priority = 0u; priority < 4u; ++priority) {
        for (uint32_t bg = omit_bg0 ? 1u : 0u; bg < 4u; ++bg) {
            if (bg_active_[bg] && (Reg16(kBgCnt + bg * 2u) & 3u) == priority) {
                setup.bgs[setup.bg_count] = static_cast<uint8_t>(bg);
                setup.bg_priority[setup.bg_count] = static_cast<uint8_t>(priority);
                ++setup.bg_count;
            }
        }
    }
    return setup;
}


void Engine2d::FindTopLayers(const LineSetup& setup, uint32_t* top0, uint32_t* top1) const noexcept {
    const uint32_t backdrop = LayerTag(setup.bldcnt, kLayerBackdrop) | LayerRank(4u, kLayerObj) | setup.backdrop;
    std::fill_n(top0, kWidth, backdrop);
    std::fill_n(top1, kWidth, backdrop);

    const bool has_windows = setup.windows;
    const uint8_t* win = window_mask_.data();
    const ObjPixel* objs = obj_line_.data();

    // Paint layers back-to-front (priority 3 down to 0). Within a priority, BGs are painted in
    // reverse index order (3..0) and OBJs are painted last so OBJs beat BGs of equal priority.
    // `setup.bgs` is sorted ascending by (priority, bg), so walking it in reverse paints
    // BGs in exact back-to-front order!
    int32_t bg_idx = static_cast<int32_t>(setup.bg_count) - 1;
    for (int32_t pri = 3; pri >= 0; --pri) {
        while (bg_idx >= 0 && setup.bg_priority[bg_idx] == static_cast<uint8_t>(pri)) {
            const uint32_t bg = setup.bgs[bg_idx];
            const int16_t* src = bg_line_[bg].data();
            const uint32_t tag = LayerTag(setup.bldcnt, bg) | LayerRank(static_cast<uint32_t>(pri), bg);
            if (!has_windows) {
                for (uint32_t x = 0u; x < kWidth; ++x) {
                    const int16_t c = src[x];
                    if (c >= 0) {
                        top1[x] = top0[x];
                        top0[x] = tag | static_cast<uint16_t>(c);
                    }
                }
            } else {
                const uint8_t bit = static_cast<uint8_t>(1u << bg);
                for (uint32_t x = 0u; x < kWidth; ++x) {
                    const int16_t c = src[x];
                    if (c >= 0 && (win[x] & bit) != 0u) {
                        top1[x] = top0[x];
                        top0[x] = tag | static_cast<uint16_t>(c);
                    }
                }
            }
            --bg_idx;
        }
        if ((obj_pri_mask_ & (1u << pri)) != 0u) {
            const uint8_t target_pri = static_cast<uint8_t>(pri);
            const uint32_t obj_tag = LayerTag(setup.bldcnt, kLayerObj) | LayerRank(target_pri, kLayerObj);
            if (!has_windows) {
                for (uint32_t x = 0u; x < kWidth; ++x) {
                    const ObjPixel obj = objs[x];
                    if (obj.color >= 0 && obj.priority == target_pri) {
                        top1[x] = top0[x];
                        top0[x] = obj_tag | static_cast<uint16_t>(obj.color);
                    }
                }
            } else {
                for (uint32_t x = 0u; x < kWidth; ++x) {
                    const ObjPixel obj = objs[x];
                    if (obj.color >= 0 && obj.priority == target_pri && (win[x] & (1u << kLayerObj)) != 0u) {
                        top1[x] = top0[x];
                        top0[x] = obj_tag | static_cast<uint16_t>(obj.color);
                    }
                }
            }
        }
    }

}


uint16_t Engine2d::BlendLayers(const LineSetup& setup, uint8_t window, uint8_t alpha3d, uint8_t obj_alpha,
    uint32_t top, uint32_t below) const noexcept {
    const uint16_t c0 = static_cast<uint16_t>(top & 0x7FFFu);
    const uint16_t c1 = static_cast<uint16_t>(below & 0x7FFFu);
    const uint32_t layer = (top >> 16u) & 7u;
    const bool second_target = (below & (1u << 25u)) != 0u;
    if (layer == 0u && alpha3d != 0u && alpha3d != 31u && second_target) {
        const uint32_t eva = alpha3d >> 1u;
        return Blend(c0, c1, eva, 16u - eva);
    }
    if (obj_blend_ && layer == kLayerObj && obj_alpha != 0u && second_target) {
        return obj_alpha == 0xFFu ? Blend(c0, c1, setup.eva, setup.evb) : Blend(c0, c1, obj_alpha, 16u - obj_alpha);
    }
    if ((window & 0x20u) != 0u && (top & (1u << 24u)) != 0u) {
        const uint32_t mode = (setup.bldcnt >> 6u) & 3u;
        if (mode == 1u && second_target) return Blend(c0, c1, setup.eva, setup.evb);
        if (mode >= 2u) return ApplyTable(c0, setup.effect);
    }
    return c0;
}


void Engine2d::ComposeBlendLine(const LineSetup& setup) noexcept {
    uint32_t top0[kWidth];
    uint32_t top1[kWidth];
    FindTopLayers(setup, top0, top1);
    const uint32_t bld_mode = (setup.bldcnt >> 6u) & 3u;
    const bool has_windows = setup.windows;
    const uint8_t* win = window_mask_.data();
    const ObjPixel* objs = obj_line_.data();
    uint16_t* dst = composed_.data();
    const uint32_t eva = setup.eva;
    const uint32_t evb = setup.evb;
    const bool has_obj_blend = obj_blend_;
    const bool has_3d_translucent = bg0_translucent_;

    if (!has_obj_blend && !has_3d_translucent && bld_mode == 1u) {
        if (!has_windows) {
            for (uint32_t x = 0u; x < kWidth; ++x) {
                const uint32_t p0 = top0[x];
                const uint32_t p1 = top1[x];
                const uint16_t c0 = static_cast<uint16_t>(p0 & 0x7FFFu);
                dst[x] = ((p0 & (1u << 24u)) != 0u && (p1 & (1u << 25u)) != 0u)
                    ? Blend(c0, static_cast<uint16_t>(p1 & 0x7FFFu), eva, evb)
                    : c0;
            }
        } else {
            for (uint32_t x = 0u; x < kWidth; ++x) {
                const uint32_t p0 = top0[x];
                const uint32_t p1 = top1[x];
                const uint16_t c0 = static_cast<uint16_t>(p0 & 0x7FFFu);
                dst[x] = ((win[x] & 0x20u) != 0u && (p0 & (1u << 24u)) != 0u && (p1 & (1u << 25u)) != 0u)
                    ? Blend(c0, static_cast<uint16_t>(p1 & 0x7FFFu), eva, evb)
                    : c0;
            }
        }
        return;
    }

    if (has_obj_blend && !has_3d_translucent && bld_mode == 0u) {
        for (uint32_t x = 0u; x < kWidth; ++x) {
            const uint32_t p0 = top0[x];
            const uint16_t c0 = static_cast<uint16_t>(p0 & 0x7FFFu);
            if (((p0 >> 16u) & 7u) == kLayerObj && objs[x].blend_alpha != 0u && (top1[x] & (1u << 25u)) != 0u) {
                const uint16_t c1 = static_cast<uint16_t>(top1[x] & 0x7FFFu);
                const uint8_t ba = objs[x].blend_alpha;
                dst[x] = ba != 0xFFu ? Blend(c0, c1, ba, 16u - ba) : Blend(c0, c1, eva, evb);
            } else {
                dst[x] = c0;
            }
        }
        return;
    }

    for (uint32_t x = 0; x < kWidth; ++x) {
        dst[x] = BlendLayers(setup, has_windows ? win[x] : kAllLayers, has_3d_translucent ? bg0_alpha_[x] : 0,
            objs[x].blend_alpha, top0[x], top1[x]);
    }
}



void Engine2d::SyncState(core::StateStream& s) {
    s.Tag("EN2D");
    s.Value(regs_);
    s.Value(ref_x_);
    s.Value(ref_y_);
    s.Value(composed_);
    s.Value(capturing_);
    s.Deque(mmem_fifo_);
    s.Value(mmem_line_);
    if (s.version() >= 13u) {
        s.Value(window_open_[0]);
        s.Value(window_open_[1]);
    } else if (s.loading()) {
        for (uint32_t line = 0u; line < 263u; ++line) {
            StartLine(line); // as if the last frame had had these registers
        }
    }
}

} // namespace emugbds::inds
