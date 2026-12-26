#pragma once

#include "emugbds/arm/ArmCpu.h"
#include "emugbds/ingba/MemoryBus.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace emugbds::core {
class StateStream;
}

namespace emugbds::ingba {

class Core final : public arm::ICpuHost {
public:
    // Saves or loads this part of a save state (see core/StateStream.h).
    void SyncState(core::StateStream& s);
    // Save states: the whole machine except cartridge save memory, which stays as it is on disk.
    // A failed load leaves the machine unchanged.
    bool SaveState(std::vector<uint8_t>& out, std::string& error);
    bool LoadState(const std::vector<uint8_t>& data, std::string& error);
    using UnsupportedArmStats = arm::ArmCpu::UnsupportedArmStats;

    Core() { bus_.SetOpenBusCpu(&cpu_); }
    // cpu_ is bound to this object's bus_ and host; a copy or move would stay bound to the source.
    Core(const Core&) = delete;
    Core& operator=(const Core&) = delete;

    bool Initialize(std::string& error);
    bool LoadBios(const std::filesystem::path& bios_path, std::string& error);
    bool LoadRom(const std::filesystem::path& rom_path, std::string& error);
    bool RunFrame(std::string& error);
    bool Reset(std::string& error);
    // HALT stops the CPU, not the emulation core; timing and video continue.
    bool IsRunning() const noexcept { return initialized_ && rom_loaded_; }
    void ApplyInputMasks(uint32_t press_mask, uint32_t release_mask) noexcept;
    // Writes the cartridge save file now if it changed (also done after writes settle).
    bool FlushSave(std::string& error);
    void DetachSave() noexcept { bus_.backup().DetachFile(); } // from now on the save stays in memory
    uint16_t keyinput_state() const noexcept { return bus_.keyinput_state(); }
    const uint32_t* video_pixels() const noexcept { return video_buffer_.data(); }
    uint32_t video_width() const noexcept { return kVideoWidth; }
    uint32_t video_height() const noexcept { return kVideoHeight; }
    // Interleaved stereo samples at Apu::kSampleRate produced by the last RunFrame.
    const std::vector<int16_t>& audio_samples() const noexcept { return bus_.apu().samples(); }
    uint16_t dispcnt() const noexcept;
    uint16_t dispstat() const noexcept;
    uint16_t vcount() const noexcept;
    uint16_t bgcnt(uint32_t index) const noexcept;
    uint16_t iflags() const noexcept;
    uint16_t ie() const noexcept;
    uint16_t ime() const noexcept;
    uint64_t dispcnt_write_count() const noexcept;
    uint16_t last_dispcnt_written() const noexcept;

    const arm::CpuState& cpu() const noexcept { return cpu_.state(); }
    const MemoryBus& bus() const noexcept { return bus_; }
    // Debug: layers to leave out (bits 0-3 BG0-BG3, bit 4 OBJ).
    void set_hidden_layers(uint8_t mask) noexcept { hidden_layers_ = mask; }
    // The next frames' pictures will not be shown: video_pixels keeps the last one drawn. The console cannot tell.
    void set_unseen(bool unseen) noexcept { unseen_ = unseen; }
    uint64_t frame_counter() const noexcept { return frame_counter_; }
    uint64_t unknown_arm_instruction_count() const noexcept { return cpu_.unknown_arm_instruction_count(); }
    const UnsupportedArmStats& unsupported_arm_stats() const noexcept { return cpu_.unsupported_arm_stats(); }
    uint8_t last_unsupported_swi() const noexcept { return last_unsupported_swi_; }

    // arm::ICpuHost: enters the BIOS SWI vector, or emulates the call when no BIOS is loaded.
    bool OnSoftwareInterrupt(uint8_t swi_imm, uint32_t next_pc, bool from_thumb, std::string& error) override;

private:
    bool HandleSoftwareInterrupt(uint8_t swi_imm, std::string& error);
    bool ExecuteCpuSet(bool fast);
    void ExecuteIntrWait(bool force_vblank);
    void SoftReset() noexcept;
    void RegisterRamReset(uint32_t reset_flags);
    bool ExecuteBgAffineSet();
    void ExecuteObjAffineSet();
    void ExecuteBitUnPack();
    bool ExecuteHuffUnComp(std::string& error);
    void ExecuteDiffUnFilter(uint8_t swi_imm);
    bool ExecuteLz77UnComp(bool vram_mode, std::string& error);
    bool ExecuteRlUnComp(bool vram_mode, std::string& error);
    uint32_t StepCpu(bool has_bios);
    void ServicePendingInterrupts() noexcept;
    void UpgradeVersion6State() noexcept;
    void AdvanceLcdTiming(uint32_t elapsed_cycles) noexcept;
    // Goes on with line `y` up to pixel `end`, from the registers in `io`, and the palette, OAM and VRAM as they are now.
    // `written`: the affine reference points to reload, as in ReloadAffineReferences.
    void DrawLine(uint32_t y, uint32_t end, const uint8_t* io, uint8_t written);
    // The whole line `y` as those registers would draw it, with the affine BGs' positions at pixel 0.
    void ComposeLine(uint32_t y, const uint8_t* io, const std::array<int32_t, 2u>& line_x, const std::array<int32_t, 2u>& line_y,
        uint32_t* dst);
    // A video register was just written `line_cycle` cycles into line `y`: draws what came before with the old ones.
    void DrawBeforeWrite(uint32_t y, uint32_t line_cycle);
    // Bits 0-3 of `written`: reload BG2X, BG2Y, BG3X, BG3Y into the internal reference points.
    void ReloadAffineReferences(uint8_t written, const uint8_t* io) noexcept;
    void RefreshVideoCaches() noexcept;
    void DumpVideoFrame() const;
    bool IntrWaitFinished() noexcept;
    bool WakeRequested() const noexcept {
        return bus_.HasEnabledInterruptRequest(stopped_ ? kStopWakeInterrupts : uint16_t{0xFFFFu});
    }
    void FlushSaveWhenIdle();

    static constexpr uint16_t kStopWakeInterrupts = 0x3080u; // GBATEK SWI 03h: serial, keypad, cartridge
    static constexpr uint32_t kVideoWidth = 240u;
    static constexpr uint32_t kVideoHeight = 160u;
    static constexpr size_t kVideoPixelCount = static_cast<size_t>(kVideoWidth) * static_cast<size_t>(kVideoHeight);

    struct VideoObject {
        int16_t x = 0;
        uint16_t tile = 0;
        uint8_t y = 0;
        uint8_t width = 0;
        uint8_t height = 0;
        uint8_t draw_width = 0; // twice the size in double-size affine mode
        uint8_t draw_height = 0;
        uint8_t priority = 0;
        uint8_t palette = 0; // first colour
        uint8_t mode = 0;    // 0 normal, 1 semi-transparent, 2 window
        bool color_256 = false;
        bool mosaic = false;
        bool affine = false;
        bool hflip = false;
        bool vflip = false;
        std::array<int16_t, 4u> matrix{}; // PA-PD
    };

    std::array<uint32_t, kVideoPixelCount> video_buffer_{};
    // Pixels of the current line drawn so far (a register changed in it), and where BG2/BG3 are at that pixel.
    uint32_t drawn_x_ = 0u;
    std::array<int32_t, 2u> pixel_x_{};
    std::array<int32_t, 2u> pixel_y_{};
    // Internal BG2/BG3 reference points; they move after every line.
    std::array<int32_t, 2u> affine_x_{};
    std::array<int32_t, 2u> affine_y_{};
    // Decoded palette and OAM, refreshed when the bus reports writes.
    std::array<uint32_t, 512u> palette_rgb_{}; // 00BBGGRRh
    std::array<VideoObject, 128u> objects_{};  // the ones on screen horizontally, in OAM order
    uint32_t object_count_ = 0u;
    MemoryBus bus_{};
    arm::ArmCpu cpu_{bus_, *this, arm::ArmArchitecture::V4T, true}; // Declared after bus_, which it references.
    bool unseen_ = false;
    bool initialized_ = false;
    bool rom_loaded_ = false;
    bool halted_ = false;
    bool stopped_ = false; // halted by STOP
    bool in_vblank_ = false;
    bool in_hblank_ = false;
    bool in_vcounter_match_ = false;
    uint32_t lcd_cycle_in_frame_ = 0;
    uint32_t cycle_carry_ = 0; // cycles the previous frame's last instruction ran past its end
    uint64_t frame_counter_ = 0;
    // IntrWait without a BIOS: the interrupts it waits for (0 = not waiting) and where it returns to.
    uint16_t intr_wait_mask_ = 0u;
    uint32_t intr_wait_pc_ = 0u;
    uint8_t last_unsupported_swi_ = 0;
    uint8_t hidden_layers_ = 0;
    uint64_t save_revision_ = 0;
    uint32_t save_idle_frames_ = 0;
};

} // namespace emugbds::ingba
