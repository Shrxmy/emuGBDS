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

constexpr uint32_t kObjVramBase = 0x06010000u;
constexpr uint32_t kObjOamBase = 0x07000000u;
constexpr uint32_t kWindow0HAddress = 0x04000040u;
constexpr uint32_t kWindow1HAddress = 0x04000042u;
constexpr uint32_t kWindow0VAddress = 0x04000044u;
constexpr uint32_t kWindow1VAddress = 0x04000046u;
constexpr uint32_t kWindowInAddress = 0x04000048u;
constexpr uint32_t kWindowOutAddress = 0x0400004Au;
constexpr uint32_t kMosaicAddress = 0x0400004Cu;
constexpr uint32_t kBlendCntAddress = 0x04000050u;
constexpr uint32_t kBlendAlphaAddress = 0x04000052u;
constexpr uint32_t kBlendYAddress = 0x04000054u;

constexpr std::array<std::array<uint32_t, 2u>, 12u> kObjSizes = {{
    {{8u, 8u}}, {{16u, 16u}}, {{32u, 32u}}, {{64u, 64u}},
    {{16u, 8u}}, {{32u, 8u}}, {{32u, 16u}}, {{64u, 32u}},
    {{8u, 16u}}, {{8u, 32u}}, {{16u, 32u}}, {{32u, 64u}},
}};

uint32_t MixColors(uint32_t first, uint32_t second, uint32_t first_weight, uint32_t second_weight) {
    auto mix_channel = [&](uint32_t shift) {
        const uint32_t a = (first >> shift) & 0xFFu;
        const uint32_t b = (second >> shift) & 0xFFu;
        return std::min(255u, (a * first_weight + b * second_weight) / 16u);
    };

    return 0xFF000000u |
        (mix_channel(16u) << 16u) |
        (mix_channel(8u) << 8u) |
        mix_channel(0u);
}

uint32_t BrightenColor(uint32_t color, uint32_t amount) {
    amount = std::min(amount, 16u);
    auto brighten_channel = [amount](uint32_t channel) {
        return channel + ((255u - channel) * amount) / 16u;
    };
    const uint32_t r = brighten_channel(color & 0xFFu);
    const uint32_t g = brighten_channel((color >> 8u) & 0xFFu);
    const uint32_t b = brighten_channel((color >> 16u) & 0xFFu);
    return 0xFF000000u | (b << 16u) | (g << 8u) | r;
}

uint32_t DarkenColor(uint32_t color, uint32_t amount) {
    amount = std::min(amount, 16u);
    const uint32_t scale = 16u - amount;
    const uint32_t r = ((color & 0xFFu) * scale) / 16u;
    const uint32_t g = (((color >> 8u) & 0xFFu) * scale) / 16u;
    const uint32_t b = (((color >> 16u) & 0xFFu) * scale) / 16u;
    return 0xFF000000u | (b << 16u) | (g << 8u) | r;
}

} // namespace

void Core::AdvanceLcdTiming(uint32_t elapsed_cycles) noexcept {
    const uint16_t vcount = static_cast<uint16_t>((elapsed_cycles / kCyclesPerScanline) % kTotalScanlines);
    const uint32_t line_cycle = elapsed_cycles % kCyclesPerScanline;
    const bool vblank = vcount >= kVisibleScanlines;
    const bool hblank = line_cycle >= kHBlankStartCycle;
    const uint16_t dispstat = bus_.Read16(kDispStatAddress);
    const uint16_t vcount_target = static_cast<uint16_t>((dispstat >> 8u) & 0x00FFu);
    const bool vcounter_match = vcount == vcount_target;
    if (line_cycle == 0u && vcount < kVisibleScanlines) {
        CaptureVideoScanlineState(vcount);
    }

    if (vblank && !in_vblank_) {
        if ((dispstat & kDispStatVBlankIrqEnable) != 0u) {
            bus_.SetInterruptRequest(0x0001u);
        }
        bus_.TriggerDmaTiming(0x1u);
    }
    if (hblank && !in_hblank_) {
        if ((dispstat & kDispStatHBlankIrqEnable) != 0u) {
            bus_.SetInterruptRequest(0x0002u);
        }
        if (!vblank) {
            bus_.TriggerDmaTiming(0x2u);
            if (vcount >= 2u && vcount < (kVisibleScanlines + 2u)) {
                bus_.TriggerDmaTiming(0x3u); // Display-start DMA (DMA3 only).
            }
        }
    }
    if (vcounter_match && !in_vcounter_match_ && (dispstat & kDispStatVCounterIrqEnable) != 0u) {
        bus_.SetInterruptRequest(0x0004u);
    }
    in_vblank_ = vblank;
    in_hblank_ = hblank;
    in_vcounter_match_ = vcounter_match;
    bus_.SetLcdStatus(vcount, vblank, hblank, vcounter_match);
}


void Core::CaptureVideoScanlineState(uint16_t scanline) noexcept {
    if (scanline >= kVideoHeight) {
        return;
    }
    auto& state = video_scanline_states_[scanline];
    state.dispcnt = bus_.Read16(kDispCntAddress);
    for (uint32_t bg = 0u; bg < 4u; ++bg) {
        state.bgcnt[bg] = bus_.Read16(kBgCntAddressBase + bg * 2u);
        state.hofs[bg] = bus_.Read16(kBgHofsAddressBase + bg * 4u);
        state.vofs[bg] = bus_.Read16(kBgVofsAddressBase + bg * 4u);
    }
    for (uint32_t affine = 0u; affine < 2u; ++affine) {
        const uint32_t address = 0x04000020u + affine * 0x10u;
        state.affine_pa[affine + 2u] = static_cast<int16_t>(bus_.Read16(address));
        state.affine_pb[affine + 2u] = static_cast<int16_t>(bus_.Read16(address + 2u));
        state.affine_pc[affine + 2u] = static_cast<int16_t>(bus_.Read16(address + 4u));
        state.affine_pd[affine + 2u] = static_cast<int16_t>(bus_.Read16(address + 6u));
        const auto sign_extend_28 = [](uint32_t value) {
            return static_cast<int32_t>(value << 4u) >> 4u;
        };
        state.reference_x[affine + 2u] = sign_extend_28(bus_.Read32(address + 8u));
        state.reference_y[affine + 2u] = sign_extend_28(bus_.Read32(address + 12u));
    }
    state.blend_control = bus_.Read16(kBlendCntAddress);
    state.blend_alpha = bus_.Read16(kBlendAlphaAddress);
    state.blend_y = bus_.Read16(kBlendYAddress);
}


void Core::UpdateVideoFrame() {
    const uint16_t dispcnt = static_cast<uint16_t>(bus_.Read16(kDispCntAddress) & ~(hidden_layers_ << 8u));
    if ((dispcnt & (1u << 7u)) != 0u) {
        video_buffer_.fill(0xFFFFFFFFu);
        return;
    }

    uint32_t palette[512];
    for (uint32_t i = 0u; i < 512u; i += 2u) {
        const uint32_t pair = bus_.Read32(kPaletteBase + i * 2u);
        palette[i] = Bgr555ToAbgr8888(static_cast<uint16_t>(pair & 0xFFFFu));
        palette[i + 1u] = Bgr555ToAbgr8888(static_cast<uint16_t>(pair >> 16u));
    }

    const uint32_t backdrop = palette[0];
    const uint32_t mode = dispcnt & kModeMask;
    const bool bg2_enabled = (dispcnt & (1u << 10u)) != 0u;

    std::array<bool, 4u> bg_enabled{};
    std::array<uint8_t, 4u> bg_priority{};
    for (uint32_t bg = 0u; bg < 4u; ++bg) {
        bg_enabled[bg] = (dispcnt & (1u << (8u + bg))) != 0u;
        bg_priority[bg] = static_cast<uint8_t>(bus_.Read16(kBgCntAddressBase + (bg * 2u)) & 0x3u);
    }

    // Active BGs for modes 0/1/2 sorted front-to-back by (priority, bg).
    uint8_t sorted_bgs[4]{};
    uint8_t sorted_bg_pri[4]{};
    bool sorted_bg_affine[4]{};
    uint32_t active_bg_count = 0u;
    if (mode <= 2u) {
        const uint32_t text_end = mode == 0u ? 4u : mode == 1u ? 2u : 0u;
        const uint32_t affine_start = mode == 0u ? 4u : 2u;
        const uint32_t affine_end = mode == 0u ? 4u : mode == 1u ? 3u : 4u;
        for (uint32_t pri = 0u; pri < 4u; ++pri) {
            for (uint32_t bg = 0u; bg < 4u; ++bg) {
                if (!bg_enabled[bg] || bg_priority[bg] != pri) {
                    continue;
                }
                const bool is_text = bg < text_end;
                const bool is_affine = bg >= affine_start && bg < affine_end;
                if (!is_text && !is_affine) {
                    continue;
                }
                sorted_bgs[active_bg_count] = static_cast<uint8_t>(bg);
                sorted_bg_pri[active_bg_count] = static_cast<uint8_t>(pri);
                sorted_bg_affine[active_bg_count] = is_affine;
                ++active_bg_count;
            }
        }
    }

    const bool win0_enabled = (dispcnt & (1u << 13u)) != 0u;
    const bool win1_enabled = (dispcnt & (1u << 14u)) != 0u;
    const bool objwin_enabled = (dispcnt & (1u << 15u)) != 0u;
    const bool any_window_enabled = win0_enabled || win1_enabled || objwin_enabled;
    const uint16_t win0_h = any_window_enabled ? bus_.Read16(kWindow0HAddress) : 0u;
    const uint16_t win1_h = any_window_enabled ? bus_.Read16(kWindow1HAddress) : 0u;
    const uint16_t win0_v = any_window_enabled ? bus_.Read16(kWindow0VAddress) : 0u;
    const uint16_t win1_v = any_window_enabled ? bus_.Read16(kWindow1VAddress) : 0u;
    const uint16_t win_in = any_window_enabled ? (bus_.Read16(kWindowInAddress) & 0x3F3Fu) : 0u;
    const uint16_t win_out = any_window_enabled ? (bus_.Read16(kWindowOutAddress) & 0x3F3Fu) : 0u;
    const auto in_window_axis = [](uint32_t coordinate, uint32_t start, uint32_t end) {
        if (start == end) {
            return false;
        }
        return start < end
            ? coordinate >= start && coordinate < end
            : coordinate >= start || coordinate < end;
    };

    const uint16_t mosaic = bus_.Read16(kMosaicAddress);
    const uint32_t obj_mosaic_h = ((mosaic >> 8u) & 0xFu) + 1u;
    const uint32_t obj_mosaic_v = ((mosaic >> 12u) & 0xFu) + 1u;

    struct ActiveObj {
        int object_x;
        int object_y;
        int screen_x_start;
        int screen_x_end;
        uint32_t width;
        uint32_t height;
        uint32_t draw_width;
        uint32_t draw_height;
        uint32_t tile;
        uint32_t tiles_per_row;
        int32_t pa;
        int32_t pb;
        int32_t pc;
        int32_t pd;
        uint8_t priority;
        uint8_t mode;
        uint8_t palette_base;
        bool color_256;
        bool hflip;
        bool vflip;
        bool mosaic;
        bool affine;
    };

    ActiveObj active_objs[128];
    uint32_t active_obj_count = 0u;
    const bool objects_enabled = (dispcnt & (1u << 12u)) != 0u;
    const bool one_dimensional_mapping = (dispcnt & (1u << 6u)) != 0u;
    if (objects_enabled) {
        for (uint32_t object = 0u; object < 128u; ++object) {
            const uint32_t oam_address = kObjOamBase + object * 8u;
            const uint32_t attr01 = bus_.Read32(oam_address);
            const uint16_t attr0 = static_cast<uint16_t>(attr01 & 0xFFFFu);
            const uint16_t attr1 = static_cast<uint16_t>(attr01 >> 16u);
            const uint32_t object_mode = (attr0 >> 10u) & 0x3u;
            if (object_mode == 3u || (object_mode == 2u && !objwin_enabled)) {
                continue;
            }
            const bool affine = (attr0 & (1u << 8u)) != 0u;
            if (!affine && (attr0 & (1u << 9u)) != 0u) {
                continue;
            }
            const uint32_t shape = (attr0 >> 14u) & 0x3u;
            const uint32_t size = (attr1 >> 14u) & 0x3u;
            const uint32_t size_index = shape * 4u + size;
            if (size_index >= kObjSizes.size() || kObjSizes[size_index][0] == 0u) {
                continue;
            }
            const uint16_t attr2 = bus_.Read16(oam_address + 4u);
            if (mode >= 3u && (attr2 & 0x03FFu) < 512u) {
                continue;
            }
            const uint32_t width = kObjSizes[size_index][0];
            const uint32_t height = kObjSizes[size_index][1];
            const bool double_size = affine && ((attr0 & (1u << 9u)) != 0u);
            const uint32_t draw_width = width << (double_size ? 1u : 0u);
            const uint32_t draw_height = height << (double_size ? 1u : 0u);
            const int object_x = (attr1 & 0x01FFu) >= 256u
                ? static_cast<int>(attr1 & 0x01FFu) - 512
                : static_cast<int>(attr1 & 0x01FFu);
            const int screen_x_start = std::max(object_x, 0);
            const int screen_x_end = std::min(object_x + static_cast<int>(draw_width), static_cast<int>(kVideoWidth));
            if (screen_x_start >= screen_x_end) {
                continue;
            }

            ActiveObj& obj = active_objs[active_obj_count++];
            obj.object_x = object_x;
            obj.object_y = static_cast<int>(attr0 & 0x00FFu);
            obj.screen_x_start = screen_x_start;
            obj.screen_x_end = screen_x_end;
            obj.width = width;
            obj.height = height;
            obj.draw_width = draw_width;
            obj.draw_height = draw_height;
            obj.color_256 = (attr0 & (1u << 13u)) != 0u;
            uint32_t tile = attr2 & 0x03FFu;
            if (obj.color_256 && !one_dimensional_mapping) {
                tile &= ~1u;
            }
            obj.tile = tile;
            obj.tiles_per_row = one_dimensional_mapping ? (width >> 3u) : (obj.color_256 ? 16u : 32u);
            obj.priority = static_cast<uint8_t>((attr2 >> 10u) & 0x3u);
            obj.mode = static_cast<uint8_t>(object_mode);
            obj.palette_base = static_cast<uint8_t>(((attr2 >> 12u) & 0xFu) << 4u);
            obj.hflip = (attr1 & (1u << 12u)) != 0u;
            obj.vflip = (attr1 & (1u << 13u)) != 0u;
            obj.mosaic = (attr0 & (1u << 12u)) != 0u;
            obj.affine = affine;
            if (affine) {
                const uint32_t matrix_index = (attr1 >> 9u) & 0x1Fu;
                const uint32_t matrix_address = kObjOamBase + matrix_index * 32u + 6u;
                obj.pa = static_cast<int16_t>(bus_.Read16(matrix_address));
                obj.pb = static_cast<int16_t>(bus_.Read16(matrix_address + 8u));
                obj.pc = static_cast<int16_t>(bus_.Read16(matrix_address + 16u));
                obj.pd = static_cast<int16_t>(bus_.Read16(matrix_address + 24u));
            } else {
                obj.pa = 0;
                obj.pb = 0;
                obj.pc = 0;
                obj.pd = 0;
            }
        }
    }

    uint32_t bg_color[kVideoWidth];
    uint8_t bg_pri[kVideoWidth];
    uint8_t bg_layer[kVideoWidth];
    uint32_t bg2_color[kVideoWidth];
    uint8_t bg2_layer[kVideoWidth];
    uint8_t win_ctrl[kVideoWidth];
    uint8_t win_explicit[kVideoWidth];
    uint32_t obj_color[kVideoWidth];
    uint8_t obj_pri[kVideoWidth];
    uint8_t obj_mode[kVideoWidth];
    uint8_t obj_win[kVideoWidth];

    auto fill_window_span = [](uint8_t* dst, uint8_t* exp_dst, uint16_t h_reg, uint8_t value, bool mark_exp) {
        const uint32_t start = (h_reg >> 8u) & 0xFFu;
        const uint32_t end = h_reg & 0xFFu;
        if (start == end) {
            return;
        }
        if (start < end) {
            const uint32_t s = std::min(start, kVideoWidth);
            const uint32_t e = std::min(end, kVideoWidth);
            if (s < e) {
                std::fill(dst + s, dst + e, value);
                if (mark_exp) {
                    std::fill(exp_dst + s, exp_dst + e, static_cast<uint8_t>(1u));
                }
            }
        } else {
            const uint32_t e = std::min(end, kVideoWidth);
            if (e > 0u) {
                std::fill(dst, dst + e, value);
                if (mark_exp) {
                    std::fill(exp_dst, exp_dst + e, static_cast<uint8_t>(1u));
                }
            }
            if (start < kVideoWidth) {
                std::fill(dst + start, dst + kVideoWidth, value);
                if (mark_exp) {
                    std::fill(exp_dst + start, exp_dst + kVideoWidth, static_cast<uint8_t>(1u));
                }
            }
        }
    };

    const auto sample_obj_pixel = [&](const ActiveObj& obj, uint32_t source_x, uint32_t source_y,
                                      uint8_t& out_palette_index) -> bool {
        const uint32_t tile_x = source_x >> 3u;
        const uint32_t tile_y = source_y >> 3u;
        const uint32_t bytes_per_tile = obj.color_256 ? 64u : 32u;
        uint32_t byte_offset = obj.tile * 32u + (tile_y * obj.tiles_per_row + tile_x) * bytes_per_tile;
        byte_offset += (source_y & 7u) * (obj.color_256 ? 8u : 4u);
        byte_offset += obj.color_256 ? (source_x & 7u) : ((source_x & 7u) >> 1u);
        const uint8_t packed = bus_.Read8(kObjVramBase + (byte_offset & 0x7FFFu));
        if (obj.color_256) {
            out_palette_index = packed;
            return packed != 0u;
        }
        const uint8_t texel = static_cast<uint8_t>((packed >> ((source_x & 1u) * 4u)) & 0x0Fu);
        if (texel == 0u) {
            return false;
        }
        out_palette_index = static_cast<uint8_t>(obj.palette_base + texel);
        return true;
    };

    for (uint32_t y = 0u; y < kVideoHeight; ++y) {
        const auto& line_state = video_scanline_states_[y];
        const uint16_t blend_control = line_state.blend_control;
        const uint32_t blend_effect = (blend_control >> 6u) & 0x3u;
        const bool need_second_bg = blend_effect == 1u;

        // 1. Per-scanline window masks (win0, win1, win_out; objwin applied after OBJ pass).
        if (any_window_enabled) {
            std::fill_n(win_ctrl, kVideoWidth, static_cast<uint8_t>(win_out & 0x3Fu));
            if (objwin_enabled) {
                std::fill_n(win_explicit, kVideoWidth, static_cast<uint8_t>(0u));
            }
            if (win1_enabled && in_window_axis(y, (win1_v >> 8u) & 0xFFu, win1_v & 0xFFu)) {
                fill_window_span(win_ctrl, win_explicit, win1_h, static_cast<uint8_t>((win_in >> 8u) & 0x3Fu), objwin_enabled);
            }
            if (win0_enabled && in_window_axis(y, (win0_v >> 8u) & 0xFFu, win0_v & 0xFFu)) {
                fill_window_span(win_ctrl, win_explicit, win0_h, static_cast<uint8_t>(win_in & 0x3Fu), objwin_enabled);
            }
        }

        // 2. Initialize scanline background buffers to backdrop.
        std::fill_n(bg_color, kVideoWidth, backdrop);
        std::fill_n(bg_pri, kVideoWidth, static_cast<uint8_t>(4u));
        std::fill_n(bg_layer, kVideoWidth, static_cast<uint8_t>(4u));
        if (need_second_bg) {
            std::fill_n(bg2_color, kVideoWidth, backdrop);
            std::fill_n(bg2_layer, kVideoWidth, static_cast<uint8_t>(4u));
        }

        // 3. Render backgrounds for scanline y.
        if (mode <= 2u && active_bg_count > 0u) {
            auto put_bg_pixel = [&](uint32_t x, uint8_t bg, uint8_t pri, uint32_t color) {
                if (need_second_bg) {
                    if (bg_layer[x] == 4u) {
                        bg_color[x] = color;
                        bg_pri[x] = pri;
                        bg_layer[x] = bg;
                    } else if (bg2_layer[x] == 4u) {
                        bg2_color[x] = color;
                        bg2_layer[x] = bg;
                    }
                } else {
                    bg_color[x] = color;
                    bg_pri[x] = pri;
                    bg_layer[x] = bg;
                }
            };

            // Front-to-back when we need top 2 layers; back-to-front when only top 1 is needed.
            for (uint32_t step = 0u; step < active_bg_count; ++step) {
                const uint32_t idx = need_second_bg ? step : (active_bg_count - 1u - step);
                const uint8_t bg = sorted_bgs[idx];
                const uint8_t pri = sorted_bg_pri[idx];
                const uint8_t bg_bit = static_cast<uint8_t>(1u << bg);
                const uint16_t cnt = line_state.bgcnt[bg];

                if (!sorted_bg_affine[idx]) {
                    const bool color_256 = (cnt & (1u << 7u)) != 0u;
                    const uint32_t char_base = static_cast<uint32_t>((cnt >> 2u) & 0x3u) * 0x4000u;
                    const uint32_t screen_base = static_cast<uint32_t>((cnt >> 8u) & 0x1Fu) * 0x0800u;
                    const uint32_t size = (cnt >> 14u) & 0x3u;
                    const uint32_t width = (size == 0u || size == 2u) ? 256u : 512u;
                    const uint32_t height = (size == 0u || size == 1u) ? 256u : 512u;
                    const uint32_t width_mask = width - 1u;
                    const uint32_t hofs = line_state.hofs[bg];
                    const uint32_t sy = (y + line_state.vofs[bg]) & (height - 1u);
                    const uint32_t tile_y = sy >> 3u;
                    const uint32_t pixel_y = sy & 7u;
                    const uint32_t block_y = tile_y >> 5u;
                    const uint32_t local_tile_y = tile_y & 31u;

                    uint32_t block0 = 0u;
                    uint32_t block1 = 0u;
                    if (size == 1u) {
                        block1 = 1u;
                    } else if (size == 2u) {
                        block0 = block_y;
                        block1 = block_y;
                    } else if (size == 3u) {
                        block0 = block_y * 2u;
                        block1 = block0 + 1u;
                    }
                    const uint32_t map_row0 = kVramBase + screen_base + block0 * 0x0800u + local_tile_y * 64u;
                    const uint32_t map_row1 = kVramBase + screen_base + block1 * 0x0800u + local_tile_y * 64u;

                    if (!color_256) {
                        for (uint32_t sx_screen = 0u; sx_screen < kVideoWidth;) {
                            const uint32_t tx = (sx_screen + hofs) & width_mask;
                            const uint32_t col_start = tx & 7u;
                            const uint32_t count = std::min(8u - col_start, kVideoWidth - sx_screen);
                            const uint32_t map_addr = ((tx & 256u) != 0u ? map_row1 : map_row0) + (((tx & 255u) >> 3u) * 2u);
                            const uint16_t map_entry = bus_.Read16(map_addr);
                            const uint32_t tile_index = map_entry & 0x03FFu;
                            const uint32_t tile_py = (map_entry & (1u << 11u)) != 0u ? (7u - pixel_y) : pixel_y;
                            const uint32_t tile_row_offset = char_base + (tile_index * 32u) + (tile_py * 4u);
                            if (tile_row_offset >= 0x00010000u) {
                                sx_screen += count;
                                continue;
                            }
                            const uint32_t packed = bus_.Read32(kVramBase + tile_row_offset);
                            if (packed == 0u) {
                                sx_screen += count;
                                continue;
                            }
                            const uint32_t* pal = palette + ((map_entry >> 12u) << 4u);
                            const bool hflip = (map_entry & (1u << 10u)) != 0u;
                            if (count == 8u && !any_window_enabled && !need_second_bg) {
                                if (!hflip) {
                                    uint32_t p = packed;
                                    for (uint32_t i = 0u; i < 8u; ++i, p >>= 4u) {
                                        const uint32_t texel = p & 0xFu;
                                        if (texel != 0u) {
                                            bg_color[sx_screen + i] = pal[texel];
                                            bg_pri[sx_screen + i] = pri;
                                            bg_layer[sx_screen + i] = bg;
                                        }
                                    }
                                } else {
                                    uint32_t p = packed;
                                    for (uint32_t i = 0u; i < 8u; ++i, p >>= 4u) {
                                        const uint32_t texel = p & 0xFu;
                                        if (texel != 0u) {
                                            bg_color[sx_screen + 7u - i] = pal[texel];
                                            bg_pri[sx_screen + 7u - i] = pri;
                                            bg_layer[sx_screen + 7u - i] = bg;
                                        }
                                    }
                                }
                                sx_screen += 8u;
                            } else {
                                for (uint32_t c = col_start; c < col_start + count; ++c, ++sx_screen) {
                                    if (any_window_enabled && (win_ctrl[sx_screen] & bg_bit) == 0u) {
                                        continue;
                                    }
                                    const uint32_t tile_px = hflip ? (7u - c) : c;
                                    const uint32_t texel = (packed >> (tile_px * 4u)) & 0xFu;
                                    if (texel != 0u) {
                                        put_bg_pixel(sx_screen, bg, pri, pal[texel]);
                                    }
                                }
                            }
                        }
                    } else {
                        for (uint32_t sx_screen = 0u; sx_screen < kVideoWidth;) {
                            const uint32_t tx = (sx_screen + hofs) & width_mask;
                            const uint32_t col_start = tx & 7u;
                            const uint32_t count = std::min(8u - col_start, kVideoWidth - sx_screen);
                            const uint32_t map_addr = ((tx & 256u) != 0u ? map_row1 : map_row0) + (((tx & 255u) >> 3u) * 2u);
                            const uint16_t map_entry = bus_.Read16(map_addr);
                            const uint32_t tile_index = map_entry & 0x03FFu;
                            const uint32_t tile_py = (map_entry & (1u << 11u)) != 0u ? (7u - pixel_y) : pixel_y;
                            const uint32_t tile_row_offset = char_base + (tile_index * 64u) + (tile_py * 8u);
                            if (tile_row_offset >= 0x00010000u) {
                                sx_screen += count;
                                continue;
                            }
                            const uint32_t lo = bus_.Read32(kVramBase + tile_row_offset);
                            const uint32_t hi = bus_.Read32(kVramBase + tile_row_offset + 4u);
                            if ((lo | hi) == 0u) {
                                sx_screen += count;
                                continue;
                            }
                            uint8_t row_bytes[8];
                            std::memcpy(row_bytes, &lo, 4u);
                            std::memcpy(row_bytes + 4u, &hi, 4u);
                            const bool hflip = (map_entry & (1u << 10u)) != 0u;
                            for (uint32_t c = col_start; c < col_start + count; ++c, ++sx_screen) {
                                if (any_window_enabled && (win_ctrl[sx_screen] & bg_bit) == 0u) {
                                    continue;
                                }
                                const uint32_t tile_px = hflip ? (7u - c) : c;
                                const uint8_t pal_idx = row_bytes[tile_px];
                                if (pal_idx != 0u) {
                                    put_bg_pixel(sx_screen, bg, pri, palette[pal_idx]);
                                }
                            }
                        }
                    }
                } else {
                    const uint32_t size = (cnt >> 14u) & 0x3u;
                    const uint32_t size_pixels = 128u << size;
                    const uint32_t size_fixed = size_pixels << 8u;
                    const uint32_t char_base = static_cast<uint32_t>((cnt >> 2u) & 0x3u) * 0x4000u;
                    const uint32_t screen_base = static_cast<uint32_t>((cnt >> 8u) & 0x1Fu) * 0x0800u;
                    const uint32_t tiles_per_row = 16u << size;
                    const bool wrap = (cnt & (1u << 13u)) != 0u;
                    const int32_t pa = line_state.affine_pa[bg];
                    const int32_t pc = line_state.affine_pc[bg];
                    int32_t cur_x = line_state.reference_x[bg] + line_state.affine_pb[bg] * static_cast<int32_t>(y);
                    int32_t cur_y = line_state.reference_y[bg] + line_state.affine_pd[bg] * static_cast<int32_t>(y);
                    for (uint32_t x = 0u; x < kVideoWidth; ++x, cur_x += pa, cur_y += pc) {
                        if (any_window_enabled && (win_ctrl[x] & bg_bit) == 0u) {
                            continue;
                        }
                        int32_t source_x = cur_x;
                        int32_t source_y = cur_y;
                        if (wrap) {
                            source_x &= static_cast<int32_t>(size_fixed - 1u);
                            source_y &= static_cast<int32_t>(size_fixed - 1u);
                        } else if (source_x < 0 || source_y < 0 ||
                                   source_x >= static_cast<int32_t>(size_fixed) ||
                                   source_y >= static_cast<int32_t>(size_fixed)) {
                            continue;
                        }
                        const uint32_t pixel_x = static_cast<uint32_t>(source_x) >> 8u;
                        const uint32_t pixel_y = static_cast<uint32_t>(source_y) >> 8u;
                        const uint32_t map_address = kVramBase + screen_base + (pixel_y >> 3u) * tiles_per_row + (pixel_x >> 3u);
                        const uint32_t tile_address = kVramBase + char_base + (static_cast<uint32_t>(bus_.Read8(map_address)) * 64u) +
                            ((pixel_y & 0x7u) * 8u) + (pixel_x & 0x7u);
                        const uint8_t pal_idx = bus_.Read8(tile_address);
                        if (pal_idx != 0u) {
                            put_bg_pixel(x, bg, pri, palette[pal_idx]);
                        }
                    }
                }
            }
        } else if (mode == 3u && bg2_enabled) {
            const uint32_t row_base = kVramBase + y * kVideoWidth * 2u;
            for (uint32_t x = 0u; x < kVideoWidth; x += 2u) {
                const uint32_t pair = bus_.Read32(row_base + x * 2u);
                if (!any_window_enabled || (win_ctrl[x] & (1u << 2u)) != 0u) {
                    bg_color[x] = Bgr555ToAbgr8888(static_cast<uint16_t>(pair & 0xFFFFu));
                    bg_pri[x] = 0u;
                    bg_layer[x] = 2u;
                }
                if (!any_window_enabled || (win_ctrl[x + 1u] & (1u << 2u)) != 0u) {
                    bg_color[x + 1u] = Bgr555ToAbgr8888(static_cast<uint16_t>(pair >> 16u));
                    bg_pri[x + 1u] = 0u;
                    bg_layer[x + 1u] = 2u;
                }
            }
        } else if (mode == 4u && bg2_enabled) {
            const uint32_t page_offset = (dispcnt & (1u << 4u)) != 0u ? 0x0000A000u : 0u;
            const uint32_t row_base = kVramBase + page_offset + y * kVideoWidth;
            for (uint32_t x = 0u; x < kVideoWidth; x += 4u) {
                const uint32_t quad = bus_.Read32(row_base + x);
                if (quad == 0u) {
                    continue;
                }
                for (uint32_t i = 0u; i < 4u; ++i) {
                    const uint8_t pal_idx = static_cast<uint8_t>((quad >> (i * 8u)) & 0xFFu);
                    if (pal_idx != 0u && (!any_window_enabled || (win_ctrl[x + i] & (1u << 2u)) != 0u)) {
                        bg_color[x + i] = palette[pal_idx];
                        bg_pri[x + i] = 0u;
                        bg_layer[x + i] = 2u;
                    }
                }
            }
        } else if (mode == 5u && bg2_enabled && y < 128u) {
            const uint32_t page_offset = (dispcnt & (1u << 4u)) != 0u ? 0x0000A000u : 0u;
            const uint32_t row_base = kVramBase + page_offset + y * 160u * 2u;
            for (uint32_t x = 0u; x < 160u; x += 2u) {
                const uint32_t pair = bus_.Read32(row_base + x * 2u);
                if (!any_window_enabled || (win_ctrl[x] & (1u << 2u)) != 0u) {
                    bg_color[x] = Bgr555ToAbgr8888(static_cast<uint16_t>(pair & 0xFFFFu));
                    bg_pri[x] = 0u;
                    bg_layer[x] = 2u;
                }
                if (!any_window_enabled || (win_ctrl[x + 1u] & (1u << 2u)) != 0u) {
                    bg_color[x + 1u] = Bgr555ToAbgr8888(static_cast<uint16_t>(pair >> 16u));
                    bg_pri[x + 1u] = 0u;
                    bg_layer[x + 1u] = 2u;
                }
            }
        }

        // 4. Render objects for scanline y.
        bool line_has_obj = false;
        bool line_has_obj_win = false;
        if (active_obj_count > 0u) {
            std::fill_n(obj_pri, kVideoWidth, static_cast<uint8_t>(4u));
            if (objwin_enabled) {
                std::fill_n(obj_win, kVideoWidth, static_cast<uint8_t>(0u));
            }
            for (uint32_t oi = 0u; oi < active_obj_count; ++oi) {
                const ActiveObj& obj = active_objs[oi];
                uint32_t sample_screen_y = y;
                if (obj.mosaic && obj_mosaic_v > 1u) {
                    sample_screen_y -= sample_screen_y % obj_mosaic_v;
                    if (sample_screen_y < static_cast<uint32_t>(obj.object_y) && obj.object_y < static_cast<int>(kVideoHeight)) {
                        sample_screen_y = static_cast<uint32_t>(obj.object_y);
                    }
                }
                int local_y = static_cast<int>(sample_screen_y) - obj.object_y;
                if (local_y < 0) {
                    local_y += 256;
                }
                if (local_y < 0 || local_y >= static_cast<int>(obj.draw_height)) {
                    continue;
                }

                const bool object_window_sprite = obj.mode == 2u;
                if (!obj.affine) {
                    const uint32_t source_y = obj.vflip
                        ? (obj.height - static_cast<uint32_t>(local_y) - 1u)
                        : static_cast<uint32_t>(local_y);
                    if (!(obj.mosaic && obj_mosaic_h > 1u)) {
                        const uint32_t tile_y = source_y >> 3u;
                        const uint32_t bytes_per_tile = obj.color_256 ? 64u : 32u;
                        const uint32_t row_base_y = obj.tile * 32u + tile_y * obj.tiles_per_row * bytes_per_tile +
                            (source_y & 7u) * (obj.color_256 ? 8u : 4u);
                        uint32_t cached_tile_x = ~0u;
                        uint32_t cached_lo = 0u;
                        uint8_t cached_bytes[8]{};
                        for (int sx_val = obj.screen_x_start; sx_val < obj.screen_x_end; ++sx_val) {
                            const uint32_t screen_x = static_cast<uint32_t>(sx_val);
                            const uint32_t local_x = static_cast<uint32_t>(sx_val - obj.object_x);
                            const uint32_t source_x = obj.hflip ? (obj.width - local_x - 1u) : local_x;
                            const uint32_t tile_x = source_x >> 3u;
                            if (tile_x != cached_tile_x) {
                                cached_tile_x = tile_x;
                                const uint32_t row_off = (row_base_y + tile_x * bytes_per_tile) & 0x7FFFu;
                                cached_lo = bus_.Read32(kObjVramBase + row_off);
                                if (obj.color_256) {
                                    const uint32_t hi = bus_.Read32(kObjVramBase + ((row_off + 4u) & 0x7FFFu));
                                    std::memcpy(cached_bytes, &cached_lo, 4u);
                                    std::memcpy(cached_bytes + 4u, &hi, 4u);
                                }
                            }
                            uint8_t pal_idx = 0u;
                            if (obj.color_256) {
                                pal_idx = cached_bytes[source_x & 7u];
                                if (pal_idx == 0u) {
                                    continue;
                                }
                            } else {
                                if (cached_lo == 0u) {
                                    continue;
                                }
                                const uint32_t texel = (cached_lo >> ((source_x & 7u) * 4u)) & 0xFu;
                                if (texel == 0u) {
                                    continue;
                                }
                                pal_idx = static_cast<uint8_t>(obj.palette_base + texel);
                            }
                            if (object_window_sprite) {
                                obj_win[screen_x] = 1u;
                                line_has_obj_win = true;
                            } else if (obj_pri[screen_x] > obj.priority) {
                                obj_color[screen_x] = palette[0x100u + pal_idx];
                                obj_pri[screen_x] = obj.priority;
                                obj_mode[screen_x] = obj.mode;
                                line_has_obj = true;
                            }
                        }
                    } else {
                        for (int sx_val = obj.screen_x_start; sx_val < obj.screen_x_end; ++sx_val) {
                            const uint32_t screen_x = static_cast<uint32_t>(sx_val);
                            uint32_t sample_screen_x = screen_x - (screen_x % obj_mosaic_h);
                            if (sample_screen_x < static_cast<uint32_t>(obj.screen_x_start) && obj.object_x < static_cast<int>(kVideoWidth)) {
                                sample_screen_x = static_cast<uint32_t>(obj.screen_x_start);
                            }
                            const int local_x = static_cast<int>(sample_screen_x) - obj.object_x;
                            if (local_x < 0 || local_x >= static_cast<int>(obj.width)) {
                                continue;
                            }
                            const uint32_t source_x = obj.hflip
                                ? obj.width - static_cast<uint32_t>(local_x) - 1u
                                : static_cast<uint32_t>(local_x);
                            uint8_t pal_idx = 0u;
                            if (!sample_obj_pixel(obj, source_x, source_y, pal_idx)) {
                                continue;
                            }
                            if (object_window_sprite) {
                                obj_win[screen_x] = 1u;
                                line_has_obj_win = true;
                            } else if (obj_pri[screen_x] > obj.priority) {
                                obj_color[screen_x] = palette[0x100u + pal_idx];
                                obj_pri[screen_x] = obj.priority;
                                obj_mode[screen_x] = obj.mode;
                                line_has_obj = true;
                            }
                        }
                    }
                } else {
                    const int32_t centered_y = local_y - static_cast<int>(obj.draw_height / 2u);
                    const int32_t base_x = obj.pb * centered_y + static_cast<int32_t>(obj.width << 7u);
                    const int32_t base_y = obj.pd * centered_y + static_cast<int32_t>(obj.height << 7u);
                    for (int sx_val = obj.screen_x_start; sx_val < obj.screen_x_end; ++sx_val) {
                        const uint32_t screen_x = static_cast<uint32_t>(sx_val);
                        uint32_t sample_screen_x = screen_x;
                        if (obj.mosaic && obj_mosaic_h > 1u) {
                            sample_screen_x -= sample_screen_x % obj_mosaic_h;
                            if (sample_screen_x < static_cast<uint32_t>(obj.screen_x_start) && obj.object_x < static_cast<int>(kVideoWidth)) {
                                sample_screen_x = static_cast<uint32_t>(obj.screen_x_start);
                            }
                        }
                        const int local_x = static_cast<int>(sample_screen_x) - obj.object_x;
                        if (local_x < 0 || local_x >= static_cast<int>(obj.draw_width)) {
                            continue;
                        }
                        const int32_t centered_x = local_x - static_cast<int>(obj.draw_width / 2u);
                        const int32_t source_x = (obj.pa * centered_x + base_x) >> 8u;
                        const int32_t source_y = (obj.pc * centered_x + base_y) >> 8u;
                        if (source_x < 0 || source_y < 0 ||
                            source_x >= static_cast<int32_t>(obj.width) ||
                            source_y >= static_cast<int32_t>(obj.height)) {
                            continue;
                        }
                        uint8_t pal_idx = 0u;
                        if (!sample_obj_pixel(obj, static_cast<uint32_t>(source_x), static_cast<uint32_t>(source_y), pal_idx)) {
                            continue;
                        }
                        if (object_window_sprite) {
                            obj_win[screen_x] = 1u;
                            line_has_obj_win = true;
                        } else if (obj_pri[screen_x] > obj.priority) {
                            obj_color[screen_x] = palette[0x100u + pal_idx];
                            obj_pri[screen_x] = obj.priority;
                            obj_mode[screen_x] = obj.mode;
                            line_has_obj = true;
                        }
                    }
                }
            }
        }

        if (objwin_enabled && line_has_obj_win) {
            const uint8_t objwin_mask = static_cast<uint8_t>((win_out >> 8u) & 0x3Fu);
            for (uint32_t x = 0u; x < kVideoWidth; ++x) {
                if (obj_win[x] != 0u && win_explicit[x] == 0u) {
                    win_ctrl[x] = objwin_mask;
                }
            }
        }

        // 5. Final composition for scanline y.
        uint32_t* dst = video_buffer_.data() + static_cast<size_t>(y) * kVideoWidth;
        if (blend_effect == 0u) {
            if (!line_has_obj) {
                std::memcpy(dst, bg_color, kVideoWidth * sizeof(uint32_t));
            } else if (!any_window_enabled) {
                for (uint32_t x = 0u; x < kVideoWidth; ++x) {
                    dst[x] = (obj_pri[x] < 4u && obj_pri[x] <= bg_pri[x]) ? obj_color[x] : bg_color[x];
                }
            } else {
                for (uint32_t x = 0u; x < kVideoWidth; ++x) {
                    const bool object_visible = obj_pri[x] < 4u && obj_pri[x] <= bg_pri[x] &&
                        (win_ctrl[x] & (1u << 4u)) != 0u;
                    dst[x] = object_visible ? obj_color[x] : bg_color[x];
                }
            }
        } else {
            const uint32_t eva = std::min<uint32_t>(line_state.blend_alpha & 0x1Fu, 16u);
            const uint32_t evb = std::min<uint32_t>((line_state.blend_alpha >> 8u) & 0x1Fu, 16u);
            const uint32_t bldy = std::min<uint32_t>(line_state.blend_y & 0x1Fu, 16u);
            auto target1_enabled = [blend_control](uint8_t layer) {
                return (blend_control & (1u << (layer == 4u ? 5u : layer))) != 0u;
            };
            auto target2_enabled = [blend_control](uint8_t layer) {
                return (blend_control & (1u << (8u + (layer == 4u ? 5u : layer)))) != 0u;
            };
            for (uint32_t x = 0u; x < kVideoWidth; ++x) {
                uint32_t color = bg_color[x];
                const uint8_t wc = any_window_enabled ? win_ctrl[x] : 0x3Fu;
                const bool object_visible = line_has_obj && obj_pri[x] < 4u &&
                    obj_pri[x] <= bg_pri[x] && (wc & (1u << 4u)) != 0u;
                const bool blend_enabled = (wc & (1u << 5u)) != 0u;
                if (object_visible) {
                    if (obj_mode[x] == 1u && blend_effect == 1u &&
                        blend_enabled && target2_enabled(bg_layer[x])) {
                        color = MixColors(obj_color[x], color, eva, evb);
                    } else {
                        color = obj_color[x];
                    }
                    if (blend_effect == 2u && (blend_control & (1u << 4u)) != 0u && blend_enabled) {
                        color = BrightenColor(color, bldy);
                    } else if (blend_effect == 3u && (blend_control & (1u << 4u)) != 0u && blend_enabled) {
                        color = DarkenColor(color, bldy);
                    }
                } else if (blend_effect == 1u && blend_enabled && target1_enabled(bg_layer[x]) &&
                           target2_enabled(bg2_layer[x])) {
                    color = MixColors(color, bg2_color[x], eva, evb);
                } else if (blend_effect == 2u && blend_enabled && target1_enabled(bg_layer[x])) {
                    color = BrightenColor(color, bldy);
                } else if (blend_effect == 3u && blend_enabled && target1_enabled(bg_layer[x])) {
                    color = DarkenColor(color, bldy);
                }
                dst[x] = color;
            }
        }
    }

    const char* dump_frame = std::getenv("EMUGBDS_DUMP_FRAME");
    if (dump_frame != nullptr && std::strtoull(dump_frame, nullptr, 10) == frame_counter_) {
        FILE* output = std::fopen("build/debug-frame.ppm", "wb");
        if (output != nullptr) {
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
    }
}


} // namespace emugbds::ingba
