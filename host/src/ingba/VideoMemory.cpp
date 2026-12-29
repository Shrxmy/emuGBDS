#include "emugbds/ingba/MemoryBus.h"
#include "emugbds/arm/ArmCpu.h"
#include "emugbds/ingba/MemoryConstants.h"
#include "emugbds/ingba/VideoConstants.h"

#include <algorithm>

// The LCD circuit reads VRAM, OAM and the palette while it draws, and has priority: the CPU and DMA wait for a cycle it leaves
// free. When it reads what was measured by nba-emu's hw-test; the patterns are written down in its hw-docs.

namespace emugbds::ingba {
namespace {

constexpr uint32_t kObjectStartCycle = 40u; // of the line before the one the sprites are for
constexpr uint32_t kObjectCycles = kCyclesPerScanline;

} // namespace

bool MemoryBus::VideoMemoryBusy() const noexcept {
    const uint32_t line = io_[kVCountAddress - kIoBase];
    return (line < kVisibleScanlines || line == kTotalScanlines - 1u) && (io_[kDispCntAddress - kIoBase] & 0x80u) == 0u;
}


uint32_t MemoryBus::LineCycle() const noexcept {
    return static_cast<uint32_t>(now_ - line_start_);
}


// Whether a background reads VRAM in this cycle of a visible line.
bool MemoryBus::BackgroundsRead(uint32_t line_cycle) const noexcept {
    if (line_cycle >= kFetchEndCycle) {
        return false;
    }
    const uint32_t dispcnt = Io16(kDispCntAddress);
    const uint32_t mode = dispcnt & kModeMask;
    const uint32_t enabled = (dispcnt >> 8u) & 15u;
    if (line_cycle >= kFetchStartCycle) {
        const uint32_t pixel_cycle = (line_cycle - kFetchStartCycle) & 3u;
        if (mode >= 3u) {
            return pixel_cycle == 3u && (enabled & 4u) != 0u;
        }
        if (mode != 0u && ((pixel_cycle >= 2u && (enabled & 4u) != 0u) || (mode == 2u && pixel_cycle < 2u && (enabled & 8u) != 0u))) {
            return true; // a map entry and a tile byte for every pixel
        }
    }
    const uint32_t text_backgrounds = mode == 0u ? 4u : mode == 1u ? 2u : 0u;
    for (uint32_t bg = 0u; bg < text_backgrounds; ++bg) {
        // 8 pixels at a time, the first of them left of the screen: one map entry, then 2 or 4 halfwords of the tile.
        const uint32_t start = kFetchStartCycle - 4u * (Io16(kBgHofsAddressBase + bg * 4u) & 7u) + bg;
        if ((enabled & (1u << bg)) == 0u || line_cycle < start) {
            continue;
        }
        const uint32_t cycle = (line_cycle - start) & 31u;
        const bool color_256 = (Io16(kBgCntAddressBase + bg * 2u) & 0x80u) != 0u;
        if (cycle == 0u || cycle == 4u || cycle == 20u || (color_256 && (cycle == 12u || cycle == 28u))) {
            return true;
        }
    }
    return false;
}


// Goes through OAM as the sprite circuit does for the line after `line`.
void MemoryBus::ScheduleObjects(uint32_t line) const noexcept {
    static constexpr std::array<std::array<uint8_t, 2u>, 16u> kSizes = {{{8u, 8u}, {16u, 16u}, {32u, 32u}, {64u, 64u},
        {16u, 8u}, {32u, 8u}, {32u, 16u}, {64u, 32u}, {8u, 16u}, {8u, 32u}, {16u, 32u}, {32u, 64u}, {8u, 8u}, {8u, 8u}, {8u, 8u}, {8u, 8u}}};
    ObjectSchedule& plan = object_schedule_;
    plan = {};
    plan.line = line;
    const uint32_t next_line = line == kTotalScanlines - 1u ? 0u : line + 1u;
    const uint32_t end = kObjectCycles / 2u;
    const auto mark = [end](std::array<uint64_t, 10u>& bits, uint32_t slot) {
        if (slot < end) {
            bits[slot / 64u] |= uint64_t{1u} << (slot % 64u);
        }
    };
    uint32_t slot = 0u;      // when the next attributes are read, in steps of 2 cycles
    uint32_t vram_free = 0u; // when the pixels of the sprite before are done
    for (uint32_t i = 0u; i < 128u && slot < end; ++i) {
        const uint32_t attr0 = oam_[i * 8u] | (static_cast<uint32_t>(oam_[i * 8u + 1u]) << 8u);
        const uint32_t attr1 = oam_[i * 8u + 3u];
        mark(plan.oam, slot);
        const bool affine = (attr0 & 0x100u) != 0u;
        const bool bit9 = (attr0 & 0x200u) != 0u;
        const auto& size = kSizes[((attr0 >> 14u) & 3u) * 4u + (attr1 >> 6u)];
        const uint32_t scale = affine && bit9 ? 2u : 1u;
        if ((!affine && bit9) || ((next_line - attr0) & 0xFFu) >= size[1] * scale) {
            ++slot;
            continue;
        }
        const uint32_t width = size[0] * scale;
        const uint32_t attributes = std::max(slot + 1u, vram_free == 0u ? 0u : vram_free - 1u); // attribute 2 waits for the sprite before
        mark(plan.oam, attributes);
        uint32_t pixels = attributes + 1u;
        if (affine) {
            for (uint32_t matrix = 0u; matrix < 4u; ++matrix) {
                mark(plan.oam, pixels + matrix);
            }
            pixels += 4u;
        }
        const uint32_t reads = affine ? width : width / 2u;
        const uint32_t first = pixels + (affine ? 1u : 0u);
        for (uint32_t read = 0u; read < reads; ++read) {
            mark(plan.vram, first + read);
        }
        slot = pixels; // the attributes of the next one come with the first pixels
        vram_free = first + reads;
    }
}


bool MemoryBus::ObjectsRead(uint32_t line_cycle, bool oam) const noexcept {
    const uint32_t dispcnt = Io16(kDispCntAddress);
    if ((dispcnt & 0x1000u) == 0u) {
        return false;
    }
    const uint32_t line = io_[kVCountAddress - kIoBase];
    uint32_t schedule_line = line;
    uint32_t cycle = line_cycle - kObjectStartCycle;
    if (line_cycle < kObjectStartCycle) { // still those of the line before
        cycle += kCyclesPerScanline;
        schedule_line = line == 0u ? kTotalScanlines - 1u : line - 1u;
    }
    if (schedule_line >= kVisibleScanlines - 1u && schedule_line != kTotalScanlines - 1u) {
        return false;
    }
    if ((dispcnt & 0x20u) != 0u && cycle + kObjectStartCycle >= kFetchEndCycle) {
        return false; // "H-Blank Interval Free"
    }
    if (object_schedule_.line != schedule_line) {
        ScheduleObjects(schedule_line);
    }
    const uint32_t slot = cycle / 2u;
    return (cycle & 1u) == 0u && (((oam ? object_schedule_.oam : object_schedule_.vram)[slot / 64u] >> (slot % 64u)) & 1u) != 0u;
}


void MemoryBus::Stall(uint32_t cycles) const {
    const_cast<MemoryBus*>(this)->Elapse(cycles);
}


void MemoryBus::WaitForVideo(uint32_t address, uint32_t width) const {
    CatchUp();
    if (!VideoMemoryBusy()) {
        return;
    }
    const uint32_t region = address >> 24u;
    const uint32_t offset = NormalizeVramOffset(address);
    const uint32_t mode = io_[kDispCntAddress - kIoBase] & kModeMask;
    const bool background_memory = region == 6u && offset < (mode >= 3u ? 0x14000u : 0x10000u);
    const uint32_t line = io_[kVCountAddress - kIoBase];
    const auto busy = [&](uint32_t cycle) {
        if (background_memory) {
            return line < kVisibleScanlines && BackgroundsRead(cycle);
        }
        if (region == 5u) {
            // shortcut: the second colour of a blended pixel is read 2 cycles later; which pixels blend is not known here.
            return line < kVisibleScanlines && cycle >= kDrawStartCycle && cycle < kFetchEndCycle && ((cycle - kDrawStartCycle) & 3u) == 0u &&
                (mode != 3u);
        }
        return ObjectsRead(cycle, region == 7u);
    };
    const uint32_t now = LineCycle();
    uint32_t cycle = now;
    // A word in 16-bit memory is two accesses, in the last two cycles.
    if (width == 4u && region != 7u && cycle != 0u) {
        --cycle;
        while (busy(cycle)) {
            ++cycle;
        }
        ++cycle;
    }
    while (busy(cycle)) {
        // Two affine backgrounds take every cycle there is. Madden NFL 06 and 07 count on it: they clear VRAM over the next
        // V-Blank, which stops a DMA that would undo what follows.
        cycle = background_memory && cycle >= kFetchStartCycle && (Io16(kDispCntAddress) & 0x0C07u) == 0x0C02u ? kFetchEndCycle : cycle + 1u;
    }
    if (cycle != now) {
        Stall(cycle - now);
    }
}

} // namespace emugbds::ingba
