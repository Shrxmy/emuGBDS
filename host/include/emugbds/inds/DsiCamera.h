#pragma once

// DSi Camera controller (4004200h..4004218h): CAM_MCNT, CAM_CNT, CAM_DAT,
// CAM_SOFS, CAM_EOFS, plus ARM9 NDMA mode 11 and IRQ 25.
// The actual Aptina sensors hang off I2C (see DsiI2c).
// Note: the CAM_CNT bit layout is wildly unintuitive — double-check GBATEK before touching any mask here.

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <vector>

namespace emugbds::core { class StateStream; }
namespace emugbds::inds {

class DsiCamera {
public:
    static constexpr uint32_t kWidth = 256u; // of an external frame
    static constexpr uint32_t kHeight = 192u;

    uint32_t ReadWord(uint32_t offset);
    void WriteWord(uint32_t offset, uint32_t value, uint32_t mask);

    // Called once per LCD scanline with the picture size of the sensor that drives the data bus (0 x 0: none does).
    void OnScanline(uint32_t width, uint32_t height);
    // A block of CAM_CNT's scanline count waits in the FIFO, or what is left of it.
    bool DmaRequest() const noexcept { return !fifo_.empty() && fifo_.size() >= block_words_; }
    bool TakeIrq() noexcept { const bool r = irq_; irq_ = false; return r; }

    // Supplies an external 256x192 ABGR8888 frame (e.g. from host webcam).
    // Passing nullptr reverts to the built-in animated color-bar test pattern.
    void SetExternalFrame(const uint32_t* abgr_256x192);
    void SyncState(core::StateStream& s);

private:
    uint32_t SamplePixel(uint32_t x, uint32_t y) const noexcept;
    static uint32_t PackPair(uint32_t p0, uint32_t p1, bool rgb_mode) noexcept;
    void Flush();

    uint16_t mcnt_ = 0u;
    uint16_t cnt_ = 0u;
    uint32_t sofs_ = 0u;
    uint32_t eofs_ = 0u;
    uint32_t line_ = 0u; // of the sensor's frame, blanking included
    uint32_t block_words_ = 0u; // FIFO level that requests DMA
    uint32_t frame_tick_ = 0u;
    bool capturing_ = false; // this picture goes into the FIFO
    bool irq_ = false;
    std::deque<uint32_t> fifo_;
    std::vector<uint32_t> external_frame_; // empty = built-in test pattern
};

} // namespace emugbds::inds
