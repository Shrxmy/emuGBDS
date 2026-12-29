#pragma once

// ARM9 hardware divider and square root unit (4000280h-40002BFh). Results are
// ready at once; Io keeps the busy flags up for as long as a console takes.

#include <array>
#include <cstdint>

namespace emugbds::inds {

class MathUnit {
public:
    void Reset() noexcept { *this = MathUnit{}; }
    // offset = address - 4000280h (word aligned); mask selects the written byte lanes.
    uint32_t ReadWord(uint32_t offset) const noexcept;
    void WriteWord(uint32_t offset, uint32_t value, uint32_t mask) noexcept;
    static constexpr uint32_t kSquareRootFirst = 0x30u; // offset of its registers; the divider's come before
    // How long the calculation started by a write to `offset` takes, in ARM7 cycles.
    uint32_t Duration(uint32_t offset) const noexcept {
        return offset >= kSquareRootFirst ? 13u : (divcnt_ & 3u) == 0u ? 18u : 34u;
    }
    void ClearPadding() noexcept { // before version 10 save states had whatever was there
        padding_ = {};
        padding_middle_ = 0u;
    }

private:
    void Divide() noexcept;
    void SquareRoot() noexcept;

    uint16_t divcnt_ = 0;
    std::array<uint16_t, 3> padding_{}; // no gap whose leftovers would get into save states
    uint64_t numer_ = 0;
    uint64_t denom_ = 0;
    uint64_t result_ = 0;
    uint64_t remainder_ = 0;
    uint16_t sqrtcnt_ = 0;
    uint16_t padding_middle_ = 0;
    uint32_t sqrt_result_ = 0;
    uint64_t sqrt_param_ = 0;
};

} // namespace emugbds::inds
