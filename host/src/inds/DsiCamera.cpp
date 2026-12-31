#include "emugbds/inds/DsiCamera.h"

#include <algorithm>

namespace emugbds::inds {

void DsiCamera::Reset() {
    mcnt_ = 0u;
    cnt_ = 0u;
    sofs_ = 0u;
    eofs_ = 0u;
    lines_buffered_ = 0u;
    frame_tick_ = 0u;
    irq_ = false;
    fifo_.clear();
}

void DsiCamera::SetExternalFrame(const uint32_t* abgr_256x192) {
    if (abgr_256x192 == nullptr) {
        external_frame_.clear();
        return;
    }
    external_frame_.assign(abgr_256x192, abgr_256x192 + static_cast<size_t>(kWidth) * kHeight);
}

uint32_t DsiCamera::ReadWord(uint32_t offset) {
    if (offset == 0x00u) {
        return uint32_t{mcnt_} | (uint32_t{cnt_} << 16u);
    }
    if (offset == 0x04u) {
        if (fifo_.empty()) return 0u;
        const uint32_t word = fifo_.front();
        fifo_.pop_front();
        return word;
    }
    if (offset == 0x10u) return sofs_;
    if (offset == 0x14u) return eofs_;
    return 0u;
}

void DsiCamera::WriteWord(uint32_t offset, uint32_t value, uint32_t mask) {
    if (offset == 0x00u) {
        const uint16_t lo_mask = static_cast<uint16_t>(mask & 0x007Fu);
        if (lo_mask != 0u) {
            mcnt_ = static_cast<uint16_t>((mcnt_ & ~lo_mask) | (static_cast<uint16_t>(value) & lo_mask));
        }
        const uint16_t hi_mask = static_cast<uint16_t>((mask >> 16u) & 0xEF3Fu);
        if (hi_mask != 0u) {
            const uint16_t hi = static_cast<uint16_t>(value >> 16u);
            if ((hi & hi_mask & 0x0010u) != 0u) { // flush FIFO
                fifo_.clear();
                lines_buffered_ = 0u;
            }
            if ((hi & hi_mask & 0x0800u) != 0u) { // clear transfer error flag
                cnt_ &= ~0x0800u;
            }
            const uint16_t store_mask = static_cast<uint16_t>(hi_mask & ~0x0810u);
            cnt_ = static_cast<uint16_t>((cnt_ & ~store_mask) | (hi & store_mask));
        }
    } else if (offset == 0x10u) {
        sofs_ = (sofs_ & ~mask) | (value & mask & 0x00FF03FFu);
    } else if (offset == 0x14u) {
        eofs_ = (eofs_ & ~mask) | (value & mask & 0x00FF03FFu);
    }
}

uint32_t DsiCamera::SamplePixel(uint32_t x, uint32_t y) const noexcept {
    if (external_frame_.size() == static_cast<size_t>(kWidth) * kHeight) {
        return external_frame_[y * kWidth + x];
    }
    // Built-in animated SMPTE-style color bars + moving highlight when no PC webcam is enabled.
    static constexpr uint32_t kBars[8] = {
        0xFFEBEBEBu, // white
        0xFF00EBEBu, // yellow
        0xFFEBEB00u, // cyan
        0xFF00EB00u, // green
        0xFFEB00EBu, // magenta
        0xFF0000EBu, // red
        0xFFEB0000u, // blue
        0xFF181818u, // dark gray
    };
    const uint32_t bar = (x * 8u) / kWidth;
    if (y < 144u) {
        const uint32_t band = (x + frame_tick_ * 2u) & 255u;
        if (y >= 132u && band < 16u) return 0xFFFFFFFFu;
        return kBars[bar & 7u];
    }
    const uint8_t grad = static_cast<uint8_t>(x);
    return 0xFF000000u | (uint32_t{grad} << 16u) | (uint32_t{grad} << 8u) | uint32_t{grad};
}

uint32_t DsiCamera::PackPair(uint32_t p0, uint32_t p1, bool rgb_mode) noexcept {
    const auto r = [](uint32_t p) -> int { return static_cast<int>(p & 0xFFu); };
    const auto g = [](uint32_t p) -> int { return static_cast<int>((p >> 8u) & 0xFFu); };
    const auto b = [](uint32_t p) -> int { return static_cast<int>((p >> 16u) & 0xFFu); };
    if (rgb_mode) {
        const auto to555 = [&](uint32_t p) -> uint16_t {
            return static_cast<uint16_t>(0x8000u | ((b(p) >> 3) << 10) | ((g(p) >> 3) << 5) | (r(p) >> 3));
        };
        return uint32_t{to555(p0)} | (uint32_t{to555(p1)} << 16u);
    }
    // YUV422 (Y0 U Y1 V) per GBATEK DSi Camera format.
    const auto clamp8 = [](int v) -> uint8_t { return static_cast<uint8_t>(std::clamp(v, 0, 255)); };
    const int r0 = r(p0), g0 = g(p0), b0 = b(p0);
    const int r1 = r(p1), g1 = g(p1), b1 = b(p1);
    const uint8_t y0 = clamp8((77 * r0 + 150 * g0 + 29 * b0) >> 8);
    const uint8_t y1 = clamp8((77 * r1 + 150 * g1 + 29 * b1) >> 8);
    const int ra = (r0 + r1) >> 1, ga = (g0 + g1) >> 1, ba = (b0 + b1) >> 1;
    const uint8_t u = clamp8(((-43 * ra - 85 * ga + 128 * ba) >> 8) + 128);
    const uint8_t v = clamp8(((128 * ra - 107 * ga - 21 * ba) >> 8) + 128);
    return uint32_t{y0} | (uint32_t{u} << 8u) | (uint32_t{y1} << 16u) | (uint32_t{v} << 24u);
}

void DsiCamera::OnScanline(uint32_t y) {
    if (y == 0u) {
        ++frame_tick_;
        lines_buffered_ = 0u;
    }
    if ((cnt_ & 0x8000u) == 0u || y >= kHeight) {
        return;
    }
    uint32_t x_start = 0u;
    uint32_t x_end = kWidth;
    if ((cnt_ & 0x2000u) != 0u) {
        const uint32_t y_start = (sofs_ >> 16u) & 0xFFu;
        const uint32_t y_end = std::min(kHeight, ((eofs_ >> 16u) & 0xFFu) + 1u);
        if (y < y_start || y >= y_end) return;
        x_start = std::min(kWidth, sofs_ & 0x3FEu);
        x_end = std::min(kWidth, ((eofs_ & 0x3FFu) + 1u) & ~1u);
        if (x_end <= x_start) return;
    }
    const bool rgb_mode = (cnt_ & 0x0020u) != 0u;
    // Cap FIFO at 2048 words so an unread camera stream never grows unboundedly.
    if (fifo_.size() < 2048u) {
        for (uint32_t x = x_start; x + 1u < x_end; x += 2u) {
            fifo_.push_back(PackPair(SamplePixel(x, y), SamplePixel(x + 1u, y), rgb_mode));
        }
    }
    ++lines_buffered_;
    const uint32_t threshold = (cnt_ & 0x000Fu) + 1u;
    if (lines_buffered_ >= threshold) {
        lines_buffered_ = 0u;
        if ((cnt_ & 0x0400u) != 0u) {
            irq_ = true;
        }
    }
}

} // namespace emugbds::inds
