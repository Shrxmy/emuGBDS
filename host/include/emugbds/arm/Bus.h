#pragma once

#include <cstdint>

namespace emugbds::arm {

// A bus's access costs as a lookup table, so the CPU can charge each access without a call:
// cost[address bits 24-27][code][sequential][32-bit], plus the ARM9's tightly coupled memory.
// The bus rebuilds it in place whenever its timing settings change.
struct AccessTimes {
    uint8_t cost[16][2][2][2] = {};
    uint32_t itcm_end = 0;   // [0, itcm_end): ITCM (code and data)
    uint32_t dtcm_base = 0;  // [dtcm_base, dtcm_base + dtcm_size): DTCM (data only)
    uint32_t dtcm_size = 0;
    uint8_t tcm_cost = 1;
};

// Direct 16 KiB page tables for [0, 0x10000000), so the CPU can read/write plain memory
// without a virtual bus call. Non-null pages are valid for naturally aligned accesses.
struct FastMemory {
    static constexpr uint32_t kPageShift = 14u;
    static constexpr uint32_t kPageSize = 1u << kPageShift;
    static constexpr uint32_t kPageMask = kPageSize - 1u;
    static constexpr uint32_t kPageCount = 1u << (28u - kPageShift);

    const uint8_t* const* read_pages = nullptr;
    uint8_t* const* write_pages = nullptr;
    uint32_t read_hole_start = 0u;
    uint32_t read_hole_size = 0u;
    uint32_t revision = 0u;
};

class IBus {
public:
    virtual ~IBus() = default;

    virtual uint8_t Read8(uint32_t address) const = 0;
    virtual uint16_t Read16(uint32_t address) const = 0;
    virtual uint32_t Read32(uint32_t address) const = 0;
    virtual void Write8(uint32_t address, uint8_t value) = 0;
    virtual void Write16(uint32_t address, uint16_t value) = 0;
    virtual void Write32(uint32_t address, uint32_t value) = 0;
    // Unaligned accesses preserve low address bits for 8-bit buses (GBA SRAM/FLASH); default aligns.
    virtual uint16_t Read16Unaligned(uint32_t address) const { return Read16(address & ~1u); }
    virtual uint32_t Read32Unaligned(uint32_t address) const { return Read32(address & ~3u); }
    virtual void Write16Unaligned(uint32_t address, uint16_t value) { Write16(address & ~1u, value); }
    virtual void Write32Unaligned(uint32_t address, uint32_t value) { Write32(address & ~3u, value); }
    // Opcode fetch: buses with BIOS read protection override these to update the BIOS latch.
    virtual uint16_t Fetch16(uint32_t address) const { return Read16(address); }
    virtual uint32_t Fetch32(uint32_t address) const { return Read32(address); }
    // CPU clock cycles one access takes (GBATEK "Instruction Cycle Times": 1N or 1S plus the region's
    // waitstates). `width` is 1, 2 or 4 bytes; `sequential` continues the previous access; `code` is an
    // opcode fetch. Buses without a timing model cost 1 cycle per access.
    virtual uint32_t AccessCycles(uint32_t address, uint32_t width, bool sequential, bool code) const {
        (void)address;
        (void)width;
        (void)sequential;
        (void)code;
        return 1u;
    }
    // The same costs as a table the CPU reads directly, or nullptr to call AccessCycles instead.
    virtual const AccessTimes* access_times() const { return nullptr; }
    // Direct backing pages for plain RAM/ROM/TCM regions, or nullptr to use virtual Read/Write.
    virtual const FastMemory* fast_memory() const { return nullptr; }
};

} // namespace emugbds::arm
