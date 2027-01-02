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

// How long BIOS calls take was measured on a BIOS file, with timers 0 and 1 around an SWI in ROM. The way into the built-in
// BIOS and back takes this much of it.
inline constexpr uint32_t kCallCycles = 59u;

class Core final : public arm::ICpuHost {
public:
    // Saves or loads this part of a save state (see core/StateStream.h).
    void SyncState(core::StateStream& s);
    // Save states: the whole machine except cartridge save memory, which stays as it is on disk.
    // A failed load leaves the machine unchanged.
    bool SaveState(std::vector<uint8_t>& out, std::string& error);
    bool LoadState(const std::vector<uint8_t>& data, std::string& error);
    using UnsupportedArmStats = arm::ArmCpu::UnsupportedArmStats;

    Core() { bus_.Attach(*this, cpu_); }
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
    void DetachSave() noexcept { // from now on the save stays in memory, and what the game sets its clock to
        bus_.backup().DetachFile();
        bus_.rtc().DetachFile();
    }
    uint16_t keyinput_state() const noexcept { return bus_.keyinput_state(); }
    void set_sunlight(uint32_t percent) noexcept { bus_.set_sunlight(percent); } // for cartridges with a solar sensor
    void set_motion(int32_t x, int32_t y) noexcept { bus_.set_motion(x, y); } // for those with a gyro or tilt sensor
    void SetLink(MultiplayerLink* link) { bus_.SetMultiplayerLink(link); }
    void SetWirelessAdapter(bool selected) { bus_.SetWirelessAdapter(selected); }
    bool rumble_active() const noexcept { return bus_.rumble_latched() || bus_.rumble_active(); }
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

    // From the bus: the next step of the line is due (see kLcdSteps in Video.cpp).
    void OnLcdEvent();
    // A register the picture depends on is about to change: draws the current line up to here with what it was.
    void DrawSoFar();
    // DISPSTAT names another line to compare VCOUNT with.
    void CompareVCount();

private:
    bool HandleSoftwareInterrupt(uint8_t swi_imm, std::string& error);
    // Goes on in the built-in BIOS (HleBiosImage). At kHleCallAddress `what` is one of these, or how often to go round the
    // loop that waits there. RunTimed works that out from the cycles a call takes beyond kCallCycles.
    void RunInBios(uint32_t what, uint32_t next_pc, uint32_t address);
    static constexpr uint32_t kCpuSet = 0u;
    static constexpr uint32_t kCpuFastSet = 0x80000000u;
    void RunTimed(uint32_t cycles, uint32_t next_pc);
    void SoftReset() noexcept;
    void RegisterRamReset(uint32_t reset_flags);
    bool ExecuteBgAffineSet();
    void ExecuteObjAffineSet();
    void ExecuteBitUnPack();
    bool ExecuteHuffUnComp(std::string& error);
    void ExecuteDiffUnFilter(uint8_t swi_imm);
    bool ExecuteLz77UnComp(bool vram_mode, std::string& error);
    bool ExecuteRlUnComp(bool vram_mode, std::string& error);
    // The BIOS's sound driver, in SoundDriver.cpp.
    static constexpr uint32_t kMaxFrameSamples = 704u; // at its highest rate
    uint32_t SoundArea() const;
    void SoundDriverInit(uint32_t area);
    void SetSoundRate(uint32_t area, uint32_t index);
    void SoundDriverMode(uint32_t mode);
    void SoundDriverMain();
    void SoundDriverVSync();
    void SoundDriverVSyncOff();
    void SoundDriverVSyncOn();
    void SoundChannelClear();
    bool StepSoundEnvelope(uint32_t channel);
    void MixSoundChannel(uint32_t area, uint32_t channel, uint32_t samples, int32_t* right, int32_t* left);
    // Whether the CPU can run its next instruction; if not, the time until something else can happen has passed.
    bool PrepareCpu();
    void ServicePendingInterrupts() noexcept;
    bool InBiosCall() const noexcept;
    void ChooseBiosForOlderState(core::StateStream& s);
    void UpgradeVersion6State() noexcept;
    // Finds the next step of the LCD after now.
    void ScheduleLcd() noexcept;
    void RestoreLcd(uint32_t frame_cycle, bool from_older_state) noexcept;
    // Goes on with line `y` up to pixel `end`, from the registers in `io`, and the palette, OAM and VRAM as they are now.
    void DrawLine(uint32_t y, uint32_t end, const uint8_t* io);
    // The whole line `y` as those registers would draw it, with the affine BGs' positions at pixel 0.
    void ComposeLine(uint32_t y, const uint8_t* io, const std::array<int32_t, 2u>& line_x, const std::array<int32_t, 2u>& line_y,
        uint32_t* dst);
    // Bits 0-3 of `written`: reload BG2X, BG2Y, BG3X, BG3Y into the internal reference points.
    void ReloadAffineReferences(uint8_t written) noexcept;
    // For layers_lately_.
    uint32_t LayersOn() const noexcept {
        const uint32_t dispcnt = bus_.Io16(0x04000000u); // DISPCNT
        return ((dispcnt >> 8u) & 0x0Fu) | (~dispcnt & 0x80u);
    }
    void RefreshVideoCaches() noexcept;
    void DumpVideoFrame() const;
    bool IntrWaitFinished() noexcept;
    bool WakeRequested() const noexcept {
        return bus_.HasEnabledInterruptRequest(stopped_ ? kStopWakeInterrupts : uint16_t{0xFFFFu});
    }
    void FlushSaveWhenIdle();

    static constexpr uint16_t kStopWakeInterrupts = 0x3080u; // GBATEK SWI 03h: serial, keypad, cartridge
    static constexpr uint32_t kWakeCycles = 4u;   // from an interrupt request to the end of HALT
    static constexpr uint32_t kNoHaltCycles = 2u; // the request was there before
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
    // DISPCNT's backgrounds (bits 0-3) and "no forced blank" (bit 7) at the start of this line (lowest byte) and the ones before.
    uint32_t layers_lately_ = 0u;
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
    bool frame_ended_ = false;
    bool vcount_matched_ = false; // the current line began or became the one DISPSTAT names: its interrupt is due
    uint32_t line_ = 0u;
    uint32_t lcd_step_ = 0u; // the one that comes next
    uint64_t line_start_ = 0u;
    uint64_t frame_counter_ = 0;
    bool saves_fit_ = true; // the save chips belong to this moment of the game (see StateStream::HasSaves)
    // From states before version 14, whose IntrWait was not in the built-in BIOS: the interrupts it waits for (0 = not
    // waiting) and where it returns to.
    uint16_t intr_wait_mask_ = 0u;
    uint32_t intr_wait_pc_ = 0u;
    uint8_t last_unsupported_swi_ = 0;
    uint8_t hidden_layers_ = 0;
    uint64_t save_revision_ = 0;
    uint32_t save_idle_frames_ = 0;
    uint32_t swi_cycles_ = 0u; // what the call that was just emulated takes on a console
};

} // namespace emugbds::ingba
