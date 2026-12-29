#pragma once

// DS video memory: the nine VRAM banks (A-I) mapped by VRAMCNT, the standard
// palettes (5000000h) and OAM (7000000h). Banks are mapped in 16 KiB pages into
// the ARM9 LCDC, engine A/B BG and OBJ areas, the ARM7 area, and the extended
// palette slots used by the 2D engines (GBATEK "DS Memory Control - VRAM").
// Banks mapped over each other answer together: reads are ORed and writes reach all of them.

#include <array>
#include <cstdint>
#include <vector>

namespace emugbds::core {
class StateStream;
}

namespace emugbds::inds {

class VideoMemory {
public:
    // Saves or loads this part of a save state (see core/StateStream.h).
    void SyncState(core::StateStream& s);
    static constexpr uint32_t kPageSize = 0x4000u;
    // Texture: the 3D engine's texture image slots 0-3 (512 KiB); TexturePalette: its palette slots (96 KiB).
    enum class Area : uint8_t { Lcdc, EngineABg, EngineAObj, EngineBBg, EngineBObj, Arm7, Texture, TexturePalette, Count };

    VideoMemory();
    void Reset();
    // VRAMCNT_A..I (bank 0..8).
    void SetBankControl(uint32_t bank, uint8_t value);
    uint8_t bank_control(uint32_t bank) const noexcept { return control_[bank]; }
    // VRAMSTAT bits 0-1: banks C and D allocated to the ARM7.
    uint8_t vramstat() const noexcept;

    // CPU view of 05xxxxxxh, 06xxxxxxh, or 07xxxxxxh; nullptr when unmapped.
    uint8_t* CpuPointer(bool arm9, uint32_t address) noexcept;

    // Display-side reads. Offsets are relative to the area base; unmapped reads are 0.
    uint8_t Read8(Area area, uint32_t offset) const noexcept;
    // `offset` in place, for reading a run of bytes inside one 16 KiB page (a tile row); nullptr when unmapped.
    const uint8_t* Row(Area area, uint32_t offset) const noexcept;
    // Copies a whole area as the CPUs see it now (unmapped pages read as zeros).
    bool CopyArea(Area area, std::vector<uint8_t>& out) const;
    uint16_t Read16(Area area, uint32_t offset) const noexcept {
        return static_cast<uint16_t>(Read8(area, offset) | (Read8(area, offset + 1u) << 8u));
    }
    // Extended palettes: engine 0/1, slot 0-3 for BGs (8 KiB each); OBJ uses slot 0.
    uint16_t BgExtPalette(int engine, uint32_t slot, uint32_t index) const noexcept;
    uint16_t ObjExtPalette(int engine, uint32_t index) const noexcept;
    // Standard palettes: engine 0/1, BG then OBJ (256 colours each).
    uint16_t Palette(int engine, bool obj, uint32_t index) const noexcept;
    // The same palettes and extended palette slots as little-endian colour arrays, for per-pixel
    // lookups in the renderer; an extended slot is nullptr when no bank provides it.
    const uint8_t* palette_data(int engine, bool obj) const noexcept { return &palette_[engine * 0x400u + (obj ? 0x200u : 0u)]; }
    const uint8_t* bg_ext_palette_data(int engine, uint32_t slot) const noexcept { return bg_ext_[engine][slot & 3u]; }
    const uint8_t* obj_ext_palette_data(int engine) const noexcept { return obj_ext_[engine]; }
    const uint8_t* oam(int engine) const noexcept { return &oam_[engine * 0x400u]; }
    // 16-bit pixel `pixel` of a bank in LCDC mode (VRAM display mode); 0 otherwise.
    uint16_t LcdcBank16(uint32_t bank, uint32_t pixel) const noexcept;
    // Display capture's write into a bank in LCDC mode; ignored for a bank mapped elsewhere.
    void WriteLcdcBank16(uint32_t bank, uint32_t pixel, uint16_t value) noexcept;

private:
    void Remap();
    void MapPages(Area area, uint32_t first_page, uint32_t bank);
    // Puts `data` (`size` bytes of a bank) into a page or slot, over what is already there.
    void Map(uint8_t*& slot, uint8_t* data, uint32_t size);
    // Writes to pages with several banks reach the banks here, before anything looks at one alone.
    void FlushOverlaps() noexcept;

    std::array<std::vector<uint8_t>, 9> banks_;
    std::array<uint8_t, 9> control_{};
    std::array<std::array<uint8_t*, 41>, static_cast<size_t>(Area::Count)> pages_{};
    std::array<std::array<uint8_t*, 4>, 2> bg_ext_{};  // 8 KiB slots
    std::array<uint8_t*, 2> obj_ext_{};                // 8 KiB
    // A page or slot with several banks: the CPUs and the display use `view`; `banks` get the bytes that differ from `mapped`.
    // shortcut: a write of just the value the banks gave together is not seen as one.
    struct Overlap {
        std::vector<uint8_t*> banks;
        std::vector<uint8_t> view;
        std::vector<uint8_t> mapped;
    };
    std::vector<Overlap> overlaps_;
    std::vector<uint8_t> palette_;
    std::vector<uint8_t> oam_;
};

} // namespace emugbds::inds
