#pragma once

// Clean-room Nintendo DSi Camera interface (0x04004200..0x04004218):
//   CAM_MCNT (4004200h), CAM_CNT (4004202h), CAM_DAT (4004204h),
//   CAM_SOFS (4004210h), CAM_EOFS (4004214h), ARM9 NDMA mode 11 & IRQ 25.

#include <array>
#include <cstdint>
#include <deque>
#include <vector>

namespace emugbds::inds {

class DsiCamera {
public:
    static constexpr uint32_t kWidth = 256u;
    static constexpr uint32_t kHeight = 192u;

    void Reset();
    uint32_t ReadWord(uint32_t offset);
    void WriteWord(uint32_t offset, uint32_t value, uint32_t mask);

    // Called once per visible scanline (0..191) to stream camera pixels into CAM_DAT.
    void OnScanline(uint32_t y);
    bool DmaRequest() const noexcept { return (cnt_ & 0x8000u) != 0u && !fifo_.empty(); }
    bool TakeIrq() noexcept { const bool r = irq_; irq_ = false; return r; }

    // Supplies an external 256x192 ABGR8888 frame (e.g. from host webcam).
    // Passing nullptr reverts to the built-in animated color-bar test pattern.
    void SetExternalFrame(const uint32_t* abgr_256x192);

private:
    uint32_t SamplePixel(uint32_t x, uint32_t y) const noexcept;
    static uint32_t PackPair(uint32_t p0, uint32_t p1, bool rgb_mode) noexcept;

    uint16_t mcnt_ = 0u;
    uint16_t cnt_ = 0u;
    uint32_t sofs_ = 0u;
    uint32_t eofs_ = 0u;
    uint32_t lines_buffered_ = 0u;
    uint32_t frame_tick_ = 0u;
    bool irq_ = false;
    std::deque<uint32_t> fifo_;
    std::vector<uint32_t> external_frame_; // empty = built-in test pattern
};

} // namespace emugbds::inds
