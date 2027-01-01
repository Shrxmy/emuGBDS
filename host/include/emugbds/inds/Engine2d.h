#pragma once

// One DS 2D graphics engine (A at 4000000h, B at 4001000h): its registers and
// a scanline renderer for text, affine, extended affine and bitmap BGs, OBJs,
// windows, blending, and master brightness (GBATEK "DS Video").
// Engine A also has the display capture unit (DISPCAPCNT, GBATEK "DS Video Capture").
// Engine A shows the 3D engine's picture as BG0 when DISPCNT selects it.

#include "emugbds/inds/Gpu3d.h"
#include "emugbds/inds/VideoMemory.h"

#include <array>
#include <deque>
#include <cstdint>

namespace emugbds::core {
class StateStream;
}

namespace emugbds::inds {

// 5-bit colour channel -> channel, for brightness effects.
using ChannelTable = std::array<uint8_t, 32>;

class Engine2d {
public:
    // Saves or loads this part of a save state (see core/StateStream.h).
    void SyncState(core::StateStream& s);
    static constexpr uint32_t kWidth = 256u;
    static constexpr uint32_t kHeight = 192u;
    static constexpr uint32_t kRegisterBytes = 0x70u;

    // `gpu3d` is the 3D engine whose picture engine A shows as BG0 (nullptr for engine B).
    Engine2d(VideoMemory& memory, int engine, Gpu3d* gpu3d) noexcept : memory_(memory), engine_(engine), gpu3d_(gpu3d) {}
    uint16_t disp3dcnt() const noexcept { return Reg16(0x60u); }
    void Reset() noexcept;
    // offset = address - engine base (word aligned); mask selects byte lanes.
    uint32_t ReadWord(uint32_t offset) const noexcept;
    void WriteWord(uint32_t offset, uint32_t value, uint32_t mask) noexcept;
    // The LCD starts line `vcount` (0-262): windows open and close.
    void StartLine(uint32_t vcount) noexcept;
    // Renders line y (0-191) into ABGR8888 pixels; `enabled` is the engine's POWCNT1 bit.
    void RenderLine(uint32_t y, bool enabled, uint32_t* out) noexcept;
    // Uses the just-rendered native layers, replacing only BG0's 3D samples at subpixel positions.
    void RenderLineHd(uint32_t y, bool enabled, const uint32_t* native, uint32_t* out, uint32_t scale) noexcept;
    // Debug: layers to leave out (bits 0-3 BG0-BG3, bit 4 OBJ); kept across Reset.
    void set_hidden_layers(uint8_t mask) noexcept { hidden_layers_ = mask; }
    // Nobody will look at the picture: do only what the console itself can notice (display capture, the
    // display FIFO, the affine counters) and leave `out` alone. Change it between frames.
    void set_unseen(bool unseen) noexcept { unseen_ = unseen; }

private:
    struct ObjPixel {
        int16_t color = -1; // 15-bit colour, or -1 when transparent
        uint8_t priority = 4;
        uint8_t blend_alpha = 0; // 0 = opaque, 1-16 = bitmap OBJ EVA, 0xFF = semi-transparent OBJ (BLDALPHA)
    };

    uint16_t Reg16(uint32_t offset) const noexcept {
        return static_cast<uint16_t>(regs_[offset] | (regs_[offset + 1u] << 8u));
    }
    uint32_t Reg32(uint32_t offset) const noexcept {
        return Reg16(offset) | (static_cast<uint32_t>(Reg16(offset + 2u)) << 16u);
    }
    uint32_t dispcnt() const noexcept { return Reg32(0x00u); }

    void DrawLine(uint32_t y, bool enabled, uint32_t* out) noexcept;
    // The line as the screen gets it: composed_, a VRAM bank, main memory pixels or white, with master brightness.
    void ShowLine(uint32_t y, bool enabled, uint32_t control, uint32_t display_mode, uint32_t* out) noexcept;
    void UpdateDisplayTable() noexcept;
    // Layers and effects of line y into composed_ (15-bit colours, before master brightness).
    void ComposeLine(uint32_t y, uint32_t control) noexcept;
    // Display capture of line y (engine A); `composed` says whether ComposeLine drew this line.
    void CaptureLine(uint32_t y, bool composed) noexcept;
    bool RenderTextBg(uint32_t bg, uint32_t y, std::array<int16_t, kWidth>& line) const noexcept;
    bool RenderAffineBg(uint32_t bg, uint32_t kind, uint32_t y, std::array<int16_t, kWidth>& line) const noexcept;
    void RenderObjs(uint32_t y, uint32_t control) noexcept;
    // Compositing settings that are fixed for a whole line, read once instead of per pixel.
    struct LineSetup {
        uint16_t backdrop = 0;
        uint16_t bldcnt = 0;
        uint32_t eva = 0;
        uint32_t evb = 0;
        uint32_t evy = 0;
        bool windows = false;
        ChannelTable effect{};                 // BLDCNT brightness up/down by EVY
        uint32_t bg_count = 0;
        std::array<uint8_t, 4> bgs{};         // active BGs, by priority then number
        std::array<uint8_t, 4> bg_priority{};
    };

    LineSetup SetupLine(bool omit_bg0 = false) noexcept;
    // Each pixel's visible layers (bits 0-3 BGs, 4 OBJ, 5 effects) on this line.
    void FillWindowMasks(std::array<uint8_t, kWidth>& masks) const noexcept;
    void FindTopLayers(const LineSetup& setup, uint32_t* top0, uint32_t* top1) const noexcept;
    uint16_t BlendLayers(const LineSetup& setup, uint8_t window, uint8_t alpha3d, uint8_t obj_alpha,
        uint32_t top, uint32_t below) const noexcept;
    void ComposeBlendLine(const LineSetup& setup) noexcept;

    VideoMemory& memory_;
    int engine_;
    Gpu3d* gpu3d_;
    uint8_t hidden_layers_ = 0;
    bool unseen_ = false;
    std::array<uint8_t, kRegisterBytes> regs_{};
    std::array<bool, 2> window_open_{}; // windows 0 and 1: between their first and last line
    std::array<int32_t, 2> ref_x_{}; // BG2/BG3 internal affine reference points
    std::array<int32_t, 2> ref_y_{};
    std::array<std::array<int16_t, kWidth>, 4> bg_line_{};
    std::array<bool, 4> bg_active_{};
    std::array<ObjPixel, kWidth> obj_line_{};
    std::array<bool, kWidth> obj_window_{};
    std::array<uint8_t, kWidth> window_mask_{};
    bool obj_any_ = false;
    uint8_t obj_pri_mask_ = 0; // bit p set if any OBJ on this line has priority p
    bool obj_blend_ = false; // a semi-transparent or bitmap OBJ was drawn on this line
    bool obj_window_any_ = false;
    std::array<uint8_t, kWidth> bg0_alpha_{}; // 3D BG0: per-pixel alpha (31 = opaque)
    bool bg0_translucent_ = false;            // a 3D pixel on this line is translucent
    std::array<uint16_t, kWidth> composed_{};
    uint32_t cached_master_bright_ = ~0u; // no 16-bit value: the first line always builds the table
    bool cached_bright_identity_ = false;
    ChannelTable cached_display_table_{};
    bool capturing_ = false; // a capture started at line 0 of this frame
    // Main memory display (engine A): DISP_MMEM_FIFO pixels, and the line taken from them.
    std::deque<uint16_t> mmem_fifo_;
    std::array<uint16_t, kWidth> mmem_line_{};
};

} // namespace emugbds::inds
