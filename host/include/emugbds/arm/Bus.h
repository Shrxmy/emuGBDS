#pragma once

#include <array>
#include <cstdint>

// Per-access CPU paths: MSVC's size heuristics leave these as calls, or drag a rare path into every caller.
#if defined(_MSC_VER)
#define EMUGBDS_ALWAYS_INLINE __forceinline
#define EMUGBDS_NEVER_INLINE __declspec(noinline)
#else
#define EMUGBDS_ALWAYS_INLINE inline __attribute__((always_inline))
#define EMUGBDS_NEVER_INLINE __attribute__((noinline))
#endif

namespace emugbds::arm {

// The tags of a 4-way cache with 32-byte lines: which lines it holds, not their contents.
template <uint32_t Sets>
struct CacheTags {
    static constexpr uint32_t kValid = 1u; // address bits 0-4 are free
    std::array<std::array<uint32_t, 4>, Sets> lines{};
    std::array<uint8_t, Sets> victim{}; // round robin
    uint32_t last = 0u; // the line touched last: it cannot have been replaced since (clear it when the memory map changes)

    // True on a hit; a miss loads the line.
    bool Touch(uint32_t address) noexcept {
        const uint32_t tag = (address & ~31u) | kValid;
        if (tag == last) {
            return true;
        }
        last = tag;
        const uint32_t set = (address >> 5u) & (Sets - 1u);
        std::array<uint32_t, 4>& ways = lines[set];
        if ((ways[0] == tag) | (ways[1] == tag) | (ways[2] == tag) | (ways[3] == tag)) {
            return true;
        }
        ways[victim[set]] = tag;
        victim[set] = static_cast<uint8_t>((victim[set] + 1u) & 3u);
        return false;
    }
    void Invalidate(uint32_t address) noexcept {
        last = 0u;
        for (uint32_t& way : lines[(address >> 5u) & (Sets - 1u)]) {
            way = way == ((address & ~31u) | kValid) ? 0u : way;
        }
    }
};

// The ARM946E-S caches as far as timing goes, for main RAM and BIOS code.
// shortcut: data always comes from memory, so a program that forgets to clean or invalidate a line sees
// fresh data here and stale data on hardware; line contents are needed only to reproduce such a bug.
struct CacheModel {
    static constexpr uint8_t kCacheData = 1u;
    static constexpr uint8_t kCacheCode = 2u;
    // GBATEK "DS Memory Timings": loading 8 words takes 23 bus cycles from main RAM and 11 from the BIOS.
    static constexpr uint32_t kMainRamMiss = 46u;
    static constexpr uint32_t kBiosMiss = 22u;

    CacheTags<64u> code{};                   // 8 KiB
    CacheTags<32u> data{};                   // 4 KiB
    std::array<uint8_t, 4096> cacheable{};   // per 4 KiB of 02000000h-02FFFFFFh, from the protection unit
    bool bios_cacheable = false;
};

// A bus's access costs as a lookup table, so the CPU can charge each access without a call:
// cost[address bits 24-27][code][sequential][32-bit], plus the ARM9's tightly coupled memory.
// The bus rebuilds it in place whenever its timing settings change.
struct AccessTimes {
    uint8_t cost[16][2][2][2] = {};
    uint32_t itcm_end = 0;   // [0, itcm_end): ITCM (code and data)
    uint32_t dtcm_base = 0;  // [dtcm_base, dtcm_base + dtcm_size): DTCM (data only)
    uint32_t dtcm_size = 0;
    uint8_t tcm_cost = 1;
    bool cartridge_prefetch = false; // GBA only: WAITCNT bit 14
    CacheModel* caches = nullptr; // ARM9 only
    bool* main_ram_accessed = nullptr; // optional shared-bus activity for the scheduler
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
    // ARM9 BIOS window at FFFF0000h. Its physical image may mirror within the
    // visible window; a map revision also invalidates cached instruction pages here.
    const uint8_t* high_bios = nullptr;
    uint32_t high_bios_mask = 0u;
    uint32_t high_bios_size = 0u;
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
