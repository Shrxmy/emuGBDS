#include "emugbds/inds/DsiCamera.h"
#include "emugbds/core/StateStream.h"

#include <algorithm>

namespace emugbds::inds {
namespace {
// CAM_CNT
constexpr uint16_t kOverrun = 1u << 4, kFlush = 1u << 5, kVsyncIrq = 3u << 8, kErrorIrq = 1u << 10, kIrqEnable = 1u << 11,
    kToRgb = 1u << 13, kTrimming = 1u << 14, kTransfer = 1u << 15;
constexpr uint32_t kFifoWords = 512u; // the usual block of 256 x 4 pixels
// shortcut: the sensor runs at two LCD frames per picture (30 Hz), one line per LCD line, whatever its clocks are set
// to; derive this from PLL and MODE_SENSOR_* if a game turns out to depend on another rate.
constexpr uint32_t kLinesPerFrame = 2u * 263u;
constexpr uint32_t kBlankLines = 32u; // from V-sync to the first line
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

void DsiCamera::Flush() {
    fifo_.clear();
    capturing_ = false; // the rest of this picture is dropped
}

void DsiCamera::WriteWord(uint32_t offset, uint32_t value, uint32_t mask) {
    const bool running = (cnt_ & kTransfer) != 0u;
    if (offset == 0x00u) {
        const uint16_t lo_mask = static_cast<uint16_t>(mask & 0x007Fu);
        mcnt_ = static_cast<uint16_t>((mcnt_ & ~lo_mask) | (value & lo_mask));
        // The picture's layout is locked while the transfer runs.
        const uint16_t hi_mask = static_cast<uint16_t>((mask >> 16u) & (running ? 0x8F00u : 0xEF0Fu));
        const uint16_t hi = static_cast<uint16_t>(value >> 16u);
        cnt_ = static_cast<uint16_t>((cnt_ & ~hi_mask) | (hi & hi_mask));
        if ((value & mask & (uint32_t{kFlush} << 16u)) != 0u) {
            cnt_ &= static_cast<uint16_t>(~kOverrun);
            Flush();
        }
        if ((cnt_ & kTransfer) == 0u) capturing_ = false;
    } else if (offset == 0x10u && !running) {
        sofs_ = (sofs_ & ~mask) | (value & mask & 0x01FF03FEu);
    } else if (offset == 0x14u && !running) {
        eofs_ = (eofs_ & ~mask) | (value & mask & 0x01FF03FEu);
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

void DsiCamera::OnScanline(uint32_t width, uint32_t height) {
    if (width == 0u) { // no sensor, no V-sync
        line_ = 0u;
        capturing_ = false;
        return;
    }
    const uint32_t line = line_;
    line_ = (line_ + 1u) % kLinesPerFrame;
    if (line == 0u) {
        ++frame_tick_;
        // Also without a transfer: DSi Camera counts a few of the sensor's V-syncs before it starts one.
        irq_ |= (cnt_ & kIrqEnable) != 0u && (cnt_ & kVsyncIrq) != 0u;
    }
    // The handler of that IRQ arms the DMA and starts the transfer, which takes the picture that follows.
    if (line == kBlankLines) capturing_ = (cnt_ & kTransfer) != 0u && (cnt_ & kOverrun) == 0u;
    const uint32_t y = line - kBlankLines;
    if (line >= kBlankLines && y >= height) capturing_ = false; // a taller mode set from here on waits for the next picture
    if (!capturing_ || line < kBlankLines) return;
    uint32_t x_start = 0u, x_end = width, y_start = 0u, y_end = height;
    if ((cnt_ & kTrimming) != 0u) { // both corners belong to the picture
        x_start = sofs_ & 0x3FEu;
        x_end = std::min(width, (eofs_ & 0x3FEu) + 2u);
        y_start = sofs_ >> 16u;
        y_end = std::min(height, (eofs_ >> 16u) + 1u);
    }
    if (y < y_start || y >= y_end || x_start >= x_end) return;
    if (fifo_.size() + (x_end - x_start) / 2u > kFifoWords) {
        cnt_ |= kOverrun;
        capturing_ = false;
        irq_ |= (cnt_ & kIrqEnable) != 0u && (cnt_ & kErrorIrq) != 0u;
        return;
    }
    const auto pixel = [&](uint32_t x) { return SamplePixel(x * kWidth / width, y * kHeight / height); };
    for (uint32_t x = x_start; x + 1u < x_end; x += 2u) {
        fifo_.push_back(PackPair(pixel(x), pixel(x + 1u), (cnt_ & kToRgb) != 0u));
    }
    block_words_ = y + 1u == y_end ? 1u : ((cnt_ & 0x000Fu) + 1u) * ((x_end - x_start) / 2u); // the last block may be shorter
}

void DsiCamera::SyncState(core::StateStream& s) {
    s.Tag("DCAM");
    s.Value(mcnt_); s.Value(cnt_); s.Value(sofs_); s.Value(eofs_); s.Value(line_); s.Value(block_words_);
    s.Value(frame_tick_); s.Value(capturing_); s.Value(irq_); s.Deque(fifo_);
    s.Require(line_ < kLinesPerFrame && fifo_.size() <= kFifoWords);
}

} // namespace emugbds::inds
